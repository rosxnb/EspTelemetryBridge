#include "net/link_task.hpp"

#include <cstdio>
#include <cstring>

#include "app.hpp"
#include "app_config.hpp"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "net/ble_prov.hpp"
#include "tb/nvs_store.hpp"
#include "tb/task_wdt.hpp"
#include "tb/wifi_sta.hpp"

namespace {

constexpr const char* TAG = "link";
constexpr const char* kNvsNs = "wifi";

enum class EvType : uint8_t { Wifi, Creds, Forget, SensorFault };

struct Ev {
    EvType type;
    uint8_t a;  // Wifi: tb::WifiEvent, SensorFault: sensor id
    uint8_t b;  // Wifi: reason, SensorFault: faulted
    char ssid[33];
    char pass[65];
};

QueueHandle_t g_q = nullptr;

void scheduleReboot(uint32_t delay_ms) {
    ESP_LOGW(TAG, "rebooting in %lu ms", static_cast<unsigned long>(delay_ms));
    static esp_timer_handle_t timer = nullptr;
    if (timer == nullptr) {
        esp_timer_create_args_t a = {};
        a.callback = [](void*) { esp_restart(); };
        a.name = "reboot";
        if (esp_timer_create(&a, &timer) != ESP_OK) esp_restart();
    }
    esp_timer_stop(timer);
    esp_timer_start_once(timer, static_cast<uint64_t>(delay_ms) * 1000);
}

struct Creds {
    char ssid[33] = {};
    char pass[65] = {};
    bool valid() const { return ssid[0] != '\0'; }
};

class Link {
public:
    void run();

private:
    void handle(const Ev& ev, uint32_t now);
    bool feed(tb::LinkEvent ev, uint32_t now);
    void enter(const tb::LinkTransition& t, uint32_t now);
    void refreshShared();
    void startProvisioning();
    void bleStatus(ProvState st, uint8_t reason = 0);

    tb::LinkFsm fsm_;
    Creds creds_;
    bool provisioned_this_boot_ = false;
    uint32_t last_refresh_ms_ = 0;
};

void postEv(const Ev& ev) {
    if (g_q == nullptr || xQueueSend(g_q, &ev, 0) != pdTRUE) ESP_LOGW(TAG, "event queue full, dropped");
}

void onWifi(tb::WifiEvent e, uint8_t reason, void*) {
    Ev ev{};
    ev.type = EvType::Wifi;
    ev.a = static_cast<uint8_t>(e);
    ev.b = reason;
    postEv(ev);
}

void onBleCreds(const char* ssid, const char* pass, void*) {
    Ev ev{};
    ev.type = EvType::Creds;
    std::snprintf(ev.ssid, sizeof ev.ssid, "%s", ssid);
    std::snprintf(ev.pass, sizeof ev.pass, "%s", pass);
    postEv(ev);
}

void onBleForget(void*) {
    linkPostForget();
}

void Link::bleStatus(ProvState st, uint8_t reason) {
    BleProv& ble = BleProv::instance();
    if (!ble.initialised()) return;
    tb::WifiSta& w = tb::WifiSta::instance();
    ble.setStatus(st, static_cast<uint8_t>(fsm_.state()), reason, w.rssi(), w.ipv4());
}

void Link::startProvisioning() {
    BleProv& ble = BleProv::instance();
    if (!ble.initialised()) {
        // Wi-Fi/BLE coexistence on the single 2.4 GHz radio requires modem sleep.
        tb::WifiSta::instance().setLowLatency(false);
    }
    uint8_t mac[6];
    tb::WifiSta::instance().mac(mac);
    char name[24];
    std::snprintf(name, sizeof name, "TB-NodeA-%02X%02X", mac[4], mac[5]);
    if (ble.start(name, onBleCreds, onBleForget, nullptr) != ESP_OK) {
        ESP_LOGE(TAG, "BLE provisioning unavailable");
        return;
    }
    bleStatus(ProvState::WaitingCreds);
}

void Link::enter(const tb::LinkTransition& t, uint32_t now) {
    publishTransition(t, now);
    tb::WifiSta& wifi = tb::WifiSta::instance();
    switch (t.to) {
        case tb::LinkState::Provisioning:
            if (!fsm_.hasCreds()) wifi.disconnect();
            startProvisioning();
            break;
        case tb::LinkState::WifiConnecting:
            if (t.cause == tb::LinkEvent::CredsPresent || t.cause == tb::LinkEvent::CredsReceived) {
                wifi.connect(creds_.ssid, creds_.pass);
            }
            // After WifiDisconnected the station's own backoff timer is already retrying.
            bleStatus(ProvState::Connecting);
            break;
        case tb::LinkState::Discovering:
            if (BleProv::instance().advertising() || provisioned_this_boot_) {
                bleStatus(ProvState::Connected);
                BleProv::instance().stop();
#if CONFIG_TB_PROV_REBOOT_AFTER
                if (provisioned_this_boot_) scheduleReboot(3000);  // let the client read the final status
#endif
            }
            break;
        default:
            break;
    }
    refreshShared();
}

bool Link::feed(tb::LinkEvent ev, uint32_t now) {
    if (auto t = fsm_.onEvent(ev, now)) {
        enter(*t, now);
        return true;
    }
    return false;
}

void Link::handle(const Ev& ev, uint32_t now) {
    switch (ev.type) {
        case EvType::Wifi: {
            const auto we = static_cast<tb::WifiEvent>(ev.a);
            ESP_LOGI(TAG, "wifi %s (reason %u)", tb::wifiEventName(we), ev.b);
            if (we == tb::WifiEvent::GotIp) {
                if (!BleProv::instance().initialised() && CONFIG_TB_WIFI_LOW_LATENCY) {
                    tb::WifiSta::instance().setLowLatency(true);
                }
                feed(tb::LinkEvent::WifiConnected, now);
            } else if (we == tb::WifiEvent::Disconnected) {
                feed(tb::LinkEvent::WifiDisconnected, now);
            } else {
                bleStatus(ProvState::Failed, ev.b);
                feed(tb::LinkEvent::WifiConnectFailed, now);
            }
            break;
        }
        case EvType::Creds: {
            std::snprintf(creds_.ssid, sizeof creds_.ssid, "%s", ev.ssid);
            std::snprintf(creds_.pass, sizeof creds_.pass, "%s", ev.pass);
            tb::NvsStore nvs(kNvsNs);
            const esp_err_t e1 = nvs.setStr("ssid", creds_.ssid);
            const esp_err_t e2 = nvs.setStr("pass", creds_.pass);
            ESP_LOGI(TAG, "credentials for \"%s\" stored (%s)", creds_.ssid,
                     (e1 == ESP_OK && e2 == ESP_OK) ? "ok" : "NVS error");
            provisioned_this_boot_ = true;
            bleStatus(ProvState::Applying);
            // Already in WifiConnecting (with old creds) means no transition: reconnect explicitly.
            if (!feed(tb::LinkEvent::CredsReceived, now)) tb::WifiSta::instance().connect(creds_.ssid, creds_.pass);
            break;
        }
        case EvType::Forget: {
            ESP_LOGW(TAG, "forgetting Wi-Fi credentials");
            tb::NvsStore(kNvsNs).eraseAll();
            creds_ = Creds{};
            feed(tb::LinkEvent::ForgetCreds, now);
            break;
        }
        case EvType::SensorFault:
            ESP_LOGW(TAG, "sensor %u %s", ev.a, ev.b ? "faulted" : "recovered");
            break;
    }
}

void Link::refreshShared() {
    tb::WifiSta& w = tb::WifiSta::instance();
    const int8_t rssi = w.rssi();
    const bool ble = BleProv::instance().advertising();
    char ip[16] = "";
    if (w.hasIp()) tb::WifiSta::formatIp(w.ipv4(), ip, sizeof ip);
    app().state.update([&](NodeSnapshot& s) {
        std::memcpy(s.ip, ip, sizeof s.ip);
        std::memcpy(s.ssid, creds_.ssid, sizeof s.ssid);
        s.rssi = rssi;
        s.ble_advertising = ble;
    });
}

void Link::run() {
    tb::TaskWdt wdt;

    tb::NvsStore nvs(kNvsNs);
    nvs.getStr("ssid", creds_.ssid, sizeof creds_.ssid);
    nvs.getStr("pass", creds_.pass, sizeof creds_.pass);
    if (!creds_.valid() && CONFIG_TB_DEFAULT_SSID[0] != '\0') {
        std::snprintf(creds_.ssid, sizeof creds_.ssid, "%s", CONFIG_TB_DEFAULT_SSID);
        std::snprintf(creds_.pass, sizeof creds_.pass, "%s", CONFIG_TB_DEFAULT_PASSWORD);
        ESP_LOGI(TAG, "using Kconfig fallback credentials");
    }

    if (tb::WifiSta::instance().init(onWifi, nullptr) != ESP_OK) {
        ESP_LOGE(TAG, "Wi-Fi init failed");
        feed(tb::LinkEvent::Fatal, nowMs());
    } else {
        feed(creds_.valid() ? tb::LinkEvent::CredsPresent : tb::LinkEvent::CredsMissing, nowMs());
    }

    Ev ev;
    while (true) {
        wdt.feed();
        if (xQueueReceive(g_q, &ev, pdMS_TO_TICKS(50)) == pdTRUE) handle(ev, nowMs());
        const uint32_t now = nowMs();
        if (auto t = fsm_.tick(now)) enter(*t, now);
        if (now - last_refresh_ms_ >= 1000) {
            last_refresh_ms_ = now;
            refreshShared();
        }
    }
}

Link g_link;

void linkTask(void*) {
    g_link.run();
}

}  // namespace

void linkPostForget() {
    Ev ev{};
    ev.type = EvType::Forget;
    postEv(ev);
}

void linkPostSensorFault(uint8_t sensor_id, bool faulted) {
    Ev ev{};
    ev.type = EvType::SensorFault;
    ev.a = sensor_id;
    ev.b = faulted ? 1 : 0;
    postEv(ev);
}

void startLinkTask() {
    g_q = xQueueCreate(8, sizeof(Ev));
    xTaskCreate(linkTask, "link", 6144, nullptr, 6, nullptr);
}
