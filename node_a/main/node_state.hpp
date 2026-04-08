#pragma once
// Process-wide status snapshot shared between tasks. Writers update fields under the lock;
// readers (UI, telemetry builder) take a full copy, so nobody holds the lock while doing I/O.

#include <cstdint>

#include "rtos_util.hpp"
#include "tb/led_pattern.hpp"
#include "tb/protocol.hpp"

struct LinkStats {
    uint32_t seq = 0;       // last sequence number used
    uint32_t tx = 0;        // telemetry frames sent (first transmissions)
    uint32_t acked = 0;     // frames acknowledged
    uint32_t retx = 0;      // retransmissions
    uint32_t lost = 0;      // frames given up after max retries
    uint32_t rx_bad = 0;    // datagrams rejected by the decoder
    uint32_t cmds = 0;      // commands executed
    uint16_t rtt_ms = 0xFFFF;
};

struct NodeSnapshot {
    tb::LinkState state = tb::LinkState::Boot;
    uint32_t state_since_ms = 0;
    uint32_t transitions = 0;
    char ip[16] = {};
    char gw_ip[16] = {};
    char ssid[33] = {};
    int8_t rssi = 0;
    bool ble_advertising = false;
    LinkStats link{};
    uint32_t period_ms = 1000;
    tb::LedMode led_mode = tb::LedMode::Auto;
};

class NodeState {
public:
    NodeSnapshot get() const {
        LockGuard g(mu_);
        return s_;
    }
    template <typename F>
    void update(F&& f) {
        LockGuard g(mu_);
        f(s_);
    }

private:
    mutable Mutex mu_;
    NodeSnapshot s_;
};
