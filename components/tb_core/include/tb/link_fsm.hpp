#pragma once
// Node A link state machine. Pure logic: the firmware feeds it events
// and a monotonic millisecond clock; it returns transitions. No I/O, no RTOS, no allocation.

#include <cstdint>
#include <optional>

#include "tb/protocol.hpp"

namespace tb
{

enum class LinkEvent : uint8_t
{
    CredsMissing,       // boot: nothing in NVS
    CredsPresent,       // boot: credentials found
    CredsReceived,      // BLE provisioning delivered new credentials
    WifiConnected,      // got IP
    WifiDisconnected,   // lost association / IP
    WifiConnectFailed,  // one connect attempt failed
    PeerFound,          // DISCOVER_REPLY received
    FrameAcked,         // a telemetry frame was ACKed
    FrameLost,          // a telemetry frame exhausted its retries
    ForgetCreds,        // user/host asked to wipe credentials
    Fatal,              // unrecoverable driver error
};

const char* linkEventName(LinkEvent e);

struct LinkFsmConfig
{
    uint32_t degrade_after_lost = 3;       // consecutive lost frames: LINKED -> DEGRADED
    uint32_t recover_after_acks = 3;       // consecutive ACKs: DEGRADED -> LINKED
    uint32_t degraded_timeout_ms = 15000;  // no ACK for this long in DEGRADED -> DISCOVERING
    uint32_t wifi_fail_to_prov = 5;        // consecutive connect failures -> PROVISIONING
};

struct LinkTransition
{
    LinkState from;
    LinkState to;
    LinkEvent cause;
};

class LinkFsm
{
public:
    explicit LinkFsm(const LinkFsmConfig& cfg = {}) : cfg_(cfg) {}

    /// Feed an event. Returns the transition if the state changed.
    std::optional<LinkTransition> onEvent(LinkEvent ev, uint32_t now_ms);

    /// Time-based transitions (DEGRADED timeout). Call periodically.
    std::optional<LinkTransition> tick(uint32_t now_ms);

    LinkState state() const { return state_; }
    uint32_t enteredAtMs() const { return entered_ms_; }
    uint32_t consecutiveLost() const { return consecutive_lost_; }
    uint32_t consecutiveAcks() const { return consecutive_acks_; }
    uint32_t wifiFailures() const { return wifi_failures_; }
    uint32_t transitionCount() const { return transitions_; }

    /// True in states where telemetry should be transmitted.
    bool linkUsable() const { return state_ == LinkState::Linked || state_ == LinkState::Degraded; }
    /// True in states where Wi-Fi should be (re)trying to connect.
    bool wantsWifi() const
    {
        return state_ != LinkState::Boot && state_ != LinkState::Error &&
               !(state_ == LinkState::Provisioning && !has_creds_);
    }
    bool hasCreds() const { return has_creds_; }

private:
    std::optional<LinkTransition> go(LinkState to, LinkEvent cause, uint32_t now_ms);

    LinkFsmConfig cfg_;
    LinkState state_ = LinkState::Boot;
    uint32_t entered_ms_ = 0;
    uint32_t last_ack_ms_ = 0;
    uint32_t consecutive_lost_ = 0;
    uint32_t consecutive_acks_ = 0;
    uint32_t wifi_failures_ = 0;
    uint32_t transitions_ = 0;
    bool has_creds_ = false;
};

}  // namespace tb
