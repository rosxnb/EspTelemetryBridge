#include "tb/link_fsm.hpp"

namespace tb {

const char* linkEventName(LinkEvent e) {
    switch (e) {
        case LinkEvent::CredsMissing: return "creds_missing";
        case LinkEvent::CredsPresent: return "creds_present";
        case LinkEvent::CredsReceived: return "creds_received";
        case LinkEvent::WifiConnected: return "wifi_connected";
        case LinkEvent::WifiDisconnected: return "wifi_disconnected";
        case LinkEvent::WifiConnectFailed: return "wifi_connect_failed";
        case LinkEvent::PeerFound: return "peer_found";
        case LinkEvent::FrameAcked: return "frame_acked";
        case LinkEvent::FrameLost: return "frame_lost";
        case LinkEvent::ForgetCreds: return "forget_creds";
        case LinkEvent::Fatal: return "fatal";
    }
    return "unknown";
}

std::optional<LinkTransition> LinkFsm::go(LinkState to, LinkEvent cause, uint32_t now_ms) {
    if (to == state_) return std::nullopt;
    const LinkTransition t{state_, to, cause};
    state_ = to;
    entered_ms_ = now_ms;
    consecutive_lost_ = 0;
    consecutive_acks_ = 0;
    if (to == LinkState::Degraded) last_ack_ms_ = now_ms;  // timeout counts from entry
    if (to == LinkState::Discovering || to == LinkState::Linked) wifi_failures_ = 0;
    ++transitions_;
    return t;
}

std::optional<LinkTransition> LinkFsm::onEvent(LinkEvent ev, uint32_t now_ms) {
    // Global events, valid from any state.
    if (ev == LinkEvent::Fatal) return go(LinkState::Error, ev, now_ms);
    if (state_ == LinkState::Error) return std::nullopt;  // terminal until reboot
    if (ev == LinkEvent::ForgetCreds) {
        has_creds_ = false;
        wifi_failures_ = 0;
        return go(LinkState::Provisioning, ev, now_ms);
    }
    if (ev == LinkEvent::CredsReceived) {
        has_creds_ = true;
        wifi_failures_ = 0;
        return go(LinkState::WifiConnecting, ev, now_ms);
    }

    switch (state_) {
        case LinkState::Boot:
            if (ev == LinkEvent::CredsPresent) {
                has_creds_ = true;
                return go(LinkState::WifiConnecting, ev, now_ms);
            }
            if (ev == LinkEvent::CredsMissing) return go(LinkState::Provisioning, ev, now_ms);
            break;

        case LinkState::Provisioning:
            // With stored creds we keep retrying Wi-Fi in the background while BLE is advertising,
            // so a router that was only temporarily down still recovers without user action.
            if (ev == LinkEvent::WifiConnected && has_creds_) return go(LinkState::Discovering, ev, now_ms);
            break;

        case LinkState::WifiConnecting:
            if (ev == LinkEvent::WifiConnected) return go(LinkState::Discovering, ev, now_ms);
            if (ev == LinkEvent::WifiConnectFailed || ev == LinkEvent::WifiDisconnected) {
                if (++wifi_failures_ >= cfg_.wifi_fail_to_prov) {
                    // Keep the failure count: go() only clears it on reaching Discovering/Linked.
                    return go(LinkState::Provisioning, ev, now_ms);
                }
            }
            break;

        case LinkState::Discovering:
            if (ev == LinkEvent::PeerFound) {
                last_ack_ms_ = now_ms;
                return go(LinkState::Linked, ev, now_ms);
            }
            if (ev == LinkEvent::WifiDisconnected) return go(LinkState::WifiConnecting, ev, now_ms);
            break;

        case LinkState::Linked:
            if (ev == LinkEvent::WifiDisconnected) return go(LinkState::WifiConnecting, ev, now_ms);
            if (ev == LinkEvent::FrameAcked) {
                consecutive_lost_ = 0;
                last_ack_ms_ = now_ms;
            } else if (ev == LinkEvent::FrameLost) {
                if (++consecutive_lost_ >= cfg_.degrade_after_lost) return go(LinkState::Degraded, ev, now_ms);
            }
            break;

        case LinkState::Degraded:
            if (ev == LinkEvent::WifiDisconnected) return go(LinkState::WifiConnecting, ev, now_ms);
            if (ev == LinkEvent::FrameAcked) {
                last_ack_ms_ = now_ms;
                if (++consecutive_acks_ >= cfg_.recover_after_acks) return go(LinkState::Linked, ev, now_ms);
            } else if (ev == LinkEvent::FrameLost) {
                consecutive_acks_ = 0;  // hysteresis: recovery needs an unbroken run of ACKs
            }
            break;

        case LinkState::Error:
            break;
    }
    return std::nullopt;
}

std::optional<LinkTransition> LinkFsm::tick(uint32_t now_ms) {
    if (state_ == LinkState::Degraded && now_ms - last_ack_ms_ >= cfg_.degraded_timeout_ms) {
        // Gateway silent for too long: its IP may have changed, rediscover.
        return go(LinkState::Discovering, LinkEvent::FrameLost, now_ms);
    }
    return std::nullopt;
}

}  // namespace tb
