#include "tb/fault_injector.hpp"

#include <cstring>
#include <strings.h>

#include "tb/seq_window.hpp"

namespace tb {

const char* seqVerdictName(SeqVerdict v) {
    switch (v) {
        case SeqVerdict::New: return "new";
        case SeqVerdict::Duplicate: return "duplicate";
        case SeqVerdict::Stale: return "stale";
    }
    return "?";
}

const char* faultModeName(FaultMode m) {
    switch (m) {
        case FaultMode::None: return "NONE";
        case FaultMode::DropAck: return "DROP_ACK";
        case FaultMode::DropPacket: return "DROP_PKT";
        case FaultMode::Corrupt: return "CORRUPT";
        case FaultMode::Blackout: return "BLACKOUT";
    }
    return "?";
}

bool parseFaultMode(const char* s, FaultMode& out) {
    if (s == nullptr) return false;
    for (uint8_t i = 0; i <= static_cast<uint8_t>(FaultMode::Blackout); ++i) {
        const auto m = static_cast<FaultMode>(i);
        if (strcasecmp(s, faultModeName(m)) == 0) {
            out = m;
            return true;
        }
    }
    return false;
}

void FaultInjector::set(FaultMode mode, uint8_t pct, uint32_t now_ms, uint32_t duration_ms) {
    mode_ = mode;
    pct_ = pct > 100 ? 100 : pct;
    blackout_until_ms_ = mode == FaultMode::Blackout ? now_ms + duration_ms : 0;
    if (mode == FaultMode::Blackout && blackout_until_ms_ == 0) blackout_until_ms_ = 1;
}

void FaultInjector::expire(uint32_t now_ms) {
    if (mode_ == FaultMode::Blackout && static_cast<int32_t>(now_ms - blackout_until_ms_) >= 0) {
        mode_ = FaultMode::None;  // blackout ends by itself
        blackout_until_ms_ = 0;
    }
}

bool FaultInjector::blackoutActive(uint32_t now_ms) const {
    return mode_ == FaultMode::Blackout && static_cast<int32_t>(now_ms - blackout_until_ms_) < 0;
}

uint32_t FaultInjector::blackoutRemainingMs(uint32_t now_ms) const {
    return blackoutActive(now_ms) ? blackout_until_ms_ - now_ms : 0;
}

bool FaultInjector::onRx(uint8_t* buf, size_t len, uint32_t now_ms) {
    expire(now_ms);
    switch (mode_) {
        case FaultMode::Blackout:
            ++stats_.blackout_drops;
            return false;
        case FaultMode::DropPacket:
            if (rng_.chance(pct_)) {
                ++stats_.dropped_packets;
                return false;
            }
            return true;
        case FaultMode::Corrupt:
            if (len > 0 && rng_.chance(pct_)) {
                const uint32_t bit = rng_.below(static_cast<uint32_t>(len * 8));
                buf[bit / 8] = static_cast<uint8_t>(buf[bit / 8] ^ (1u << (bit % 8)));
                ++stats_.corrupted;
            }
            return true;
        default:
            return true;
    }
}

bool FaultInjector::allowAck(uint32_t now_ms) {
    expire(now_ms);
    if (mode_ == FaultMode::Blackout) {
        ++stats_.blackout_drops;
        return false;
    }
    if (mode_ == FaultMode::DropAck && rng_.chance(pct_)) {
        ++stats_.dropped_acks;
        return false;
    }
    return true;
}

bool FaultInjector::allowTx(uint32_t now_ms) {
    expire(now_ms);
    if (mode_ == FaultMode::Blackout) {
        ++stats_.blackout_drops;
        return false;
    }
    return true;
}

}  // namespace tb
