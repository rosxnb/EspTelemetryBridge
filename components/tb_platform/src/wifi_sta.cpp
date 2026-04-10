#include "tb/wifi_sta.hpp"

#include <cstdio>
#include <cstring>

#include "esp_log.h"
#include "esp_wifi.h"

namespace tb {
namespace {
constexpr const char* TAG = "wifi";
constexpr uint32_t kBackoffMinMs = 1000;
constexpr uint32_t kBackoffMaxMs = 30000;
}  // namespace

const char* wifiEventName(WifiEvent e) {
    switch (e) {
        case WifiEvent::GotIp: return "got_ip";
        case WifiEvent::Disconnected: return "disconnected";
        case WifiEvent::ConnectFailed: return "connect_failed";
    }
    return "?";
}

WifiSta& WifiSta::instance() {
    static WifiSta w;
    return w;
}

void WifiSta::formatIp(uint32_t ip, char* out, size_t cap) {
    // ip is in network byte order as stored by lwIP: first octet in the lowest byte.
    std::snprintf(out, cap, "%u.%u.%u.%u", static_cast<unsigned>(ip & 0xFF), static_cast<unsigned>((ip >> 8) & 0xFF),
                  static_cast<unsigned>((ip >> 16) & 0xFF), static_cast<unsigned>((ip >> 24) & 0xFF));
}

esp_err_t WifiSta::init(Callback cb, void* ctx) {
    cb_ = cb;
    ctx_ = ctx;
    esp_err_t err = esp_netif_init();
    if (err != ESP_OK) return err;
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;  // already created is fine
    netif_ = esp_netif_create_default_wifi_sta();
    if (netif_ == nullptr) return ESP_FAIL;

    wifi_init_config_t wcfg = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&wcfg);
    if (err != ESP_OK) return err;
    err = esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &WifiSta::onEvent, this, nullptr);
    if (err == ESP_OK)
        err = esp_event_handler_instance_register(IP_EVENT, ESP_EVENT_ANY_ID, &WifiSta::onEvent, this, nullptr);
    if (err != ESP_OK) return err;

    esp_timer_create_args_t targs = {};
    targs.callback = &WifiSta::onRetryTimer;
    targs.arg = this;
    targs.dispatch_method = ESP_TIMER_TASK;
    targs.name = "wifi_retry";
    err = esp_timer_create(&targs, &retry_timer_);
    if (err != ESP_OK) return err;

    err = esp_wifi_set_storage(WIFI_STORAGE_RAM);  // credentials are owned by our own NVS namespace
    if (err == ESP_OK) err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err == ESP_OK) err = esp_wifi_start();
    ESP_LOGI(TAG, "station started (%s)", esp_err_to_name(err));
    return err;
}

esp_err_t WifiSta::connect(const char* ssid, const char* password) {
    if (ssid == nullptr || ssid[0] == '\0') return ESP_ERR_INVALID_ARG;
    wifi_config_t wc = {};
    std::strncpy(reinterpret_cast<char*>(wc.sta.ssid), ssid, sizeof(wc.sta.ssid));
    if (password != nullptr) std::strncpy(reinterpret_cast<char*>(wc.sta.password), password, sizeof(wc.sta.password));
    const bool open = password == nullptr || password[0] == '\0';
    wc.sta.threshold.authmode = open ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA2_PSK;  // accepts WPA2 and WPA3
    wc.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    wc.sta.pmf_cfg.capable = true;
    wc.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    wc.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;

    want_connected_ = true;
    backoff_ms_ = kBackoffMinMs;
    esp_timer_stop(retry_timer_);  // ignore "not running"
    esp_wifi_disconnect();         // drop any previous association; harmless if none
    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &wc);
    if (err == ESP_OK) err = esp_wifi_connect();
    ESP_LOGI(TAG, "connecting to \"%s\" (%s): %s", ssid, open ? "open" : "WPA2/WPA3", esp_err_to_name(err));
    return err;
}

void WifiSta::disconnect() {
    want_connected_ = false;
    esp_timer_stop(retry_timer_);
    esp_wifi_disconnect();
}

esp_err_t WifiSta::setLowLatency(bool on) {
    const esp_err_t err = esp_wifi_set_ps(on ? WIFI_PS_NONE : WIFI_PS_MIN_MODEM);
    ESP_LOGI(TAG, "power save %s: %s", on ? "NONE (low latency)" : "MIN_MODEM", esp_err_to_name(err));
    return err;
}

int8_t WifiSta::rssi() const {
    if (!has_ip_) return 0;
    wifi_ap_record_t ap = {};
    return esp_wifi_sta_get_ap_info(&ap) == ESP_OK ? ap.rssi : 0;
}

void WifiSta::mac(uint8_t out[6]) const {
    if (esp_wifi_get_mac(WIFI_IF_STA, out) != ESP_OK) std::memset(out, 0, 6);
}

void WifiSta::scheduleRetry() {
    if (!want_connected_) return;
    ESP_LOGI(TAG, "retry in %lu ms", static_cast<unsigned long>(backoff_ms_));
    esp_timer_stop(retry_timer_);
    esp_timer_start_once(retry_timer_, static_cast<uint64_t>(backoff_ms_) * 1000);
    backoff_ms_ = backoff_ms_ * 2 > kBackoffMaxMs ? kBackoffMaxMs : backoff_ms_ * 2;
}

void WifiSta::onRetryTimer(void* arg) {
    auto* self = static_cast<WifiSta*>(arg);
    if (!self->want_connected_) return;
    ++self->reconnects_;
    esp_wifi_connect();
}

void WifiSta::onEvent(void* arg, esp_event_base_t base, int32_t id, void* data) {
    auto* self = static_cast<WifiSta*>(arg);
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const auto* d = static_cast<const wifi_event_sta_disconnected_t*>(data);
        const bool was_up = self->has_ip_.exchange(false);
        self->ip_ = 0;
        ESP_LOGW(TAG, "disconnected, reason %u, rssi %d", d->reason, d->rssi);
        if (self->cb_ != nullptr)
            self->cb_(was_up ? WifiEvent::Disconnected : WifiEvent::ConnectFailed, d->reason, self->ctx_);
        self->scheduleRetry();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const auto* e = static_cast<const ip_event_got_ip_t*>(data);
        self->ip_ = e->ip_info.ip.addr;
        self->gw_ = e->ip_info.gw.addr;
        self->has_ip_ = true;
        self->backoff_ms_ = kBackoffMinMs;
        char ip[16];
        formatIp(e->ip_info.ip.addr, ip, sizeof ip);
        ESP_LOGI(TAG, "got IP %s", ip);
        if (self->cb_ != nullptr) self->cb_(WifiEvent::GotIp, 0, self->ctx_);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_LOST_IP) {
        if (self->has_ip_.exchange(false) && self->cb_ != nullptr) self->cb_(WifiEvent::Disconnected, 0, self->ctx_);
    }
}

}  // namespace tb
