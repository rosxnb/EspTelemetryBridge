#pragma once
// Wi-Fi station manager shared by both nodes. Event-driven: callbacks report connectivity, and
// reconnects are scheduled on an esp_timer with exponential backoff (1 s .. 30 s), so no task ever
// sleeps or polls waiting for the network.

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "esp_err.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_timer.h"

namespace tb {

enum class WifiEvent : uint8_t {
    GotIp,          // associated and DHCP done
    Disconnected,   // lost a working connection
    ConnectFailed,  // an attempt failed before getting an IP (reason = 802.11 reason code)
};

const char* wifiEventName(WifiEvent e);

class WifiSta {
public:
    /// Called from the ESP event task: keep it short (post to a queue).
    using Callback = void (*)(WifiEvent ev, uint8_t reason, void* ctx);

    static WifiSta& instance();

    /// Init netif, default event loop (tolerates an existing one), Wi-Fi driver; start in STA mode.
    esp_err_t init(Callback cb, void* ctx);
    /// Apply credentials and start connecting. Safe to call again with new credentials.
    esp_err_t connect(const char* ssid, const char* password);
    /// Stop connecting/reconnecting (credentials forgotten).
    void disconnect();
    /// true: WIFI_PS_NONE (lowest latency). false: WIFI_PS_MIN_MODEM (required while BLE is active).
    esp_err_t setLowLatency(bool on);

    bool hasIp() const { return has_ip_.load(); }
    uint32_t ipv4() const { return ip_.load(); }      // network byte order
    uint32_t gateway() const { return gw_.load(); }   // network byte order
    /// RSSI of the current AP, 0 if not associated.
    int8_t rssi() const;
    void mac(uint8_t out[6]) const;
    uint32_t reconnects() const { return reconnects_.load(); }

    static void formatIp(uint32_t ip_nbo, char* out, size_t cap);

private:
    WifiSta() = default;
    static void onEvent(void* arg, esp_event_base_t base, int32_t id, void* data);
    static void onRetryTimer(void* arg);
    void scheduleRetry();

    Callback cb_ = nullptr;
    void* ctx_ = nullptr;
    esp_netif_t* netif_ = nullptr;
    esp_timer_handle_t retry_timer_ = nullptr;
    std::atomic<bool> has_ip_{false};
    std::atomic<bool> want_connected_{false};
    std::atomic<uint32_t> ip_{0};
    std::atomic<uint32_t> gw_{0};
    std::atomic<uint32_t> reconnects_{0};
    uint32_t backoff_ms_ = 1000;
};

}  // namespace tb
