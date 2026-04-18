#include "tb/ack_tracker.hpp"

#include <cstring>

namespace tb {

AckTracker::AckTracker(const AckTrackerConfig& cfg) : cfg_(cfg) {
    if (cfg_.max_in_flight > kMaxSlots) cfg_.max_in_flight = kMaxSlots;
    if (cfg_.max_in_flight == 0) cfg_.max_in_flight = 1;
}

size_t AckTracker::inFlight() const {
    size_t n = 0;
    for (const Slot& s : slots_) n += s.used ? 1 : 0;
    return n;
}

uint32_t AckTracker::rtoFor(uint8_t retries) const {
    uint32_t rto = srtt_.primed() ? 2 * srtt_.value() : cfg_.base_rto_ms;
    if (rto < cfg_.base_rto_ms) rto = cfg_.base_rto_ms;
    for (uint8_t i = 0; i < retries && rto < cfg_.max_rto_ms; ++i) rto *= 2;
    return rto > cfg_.max_rto_ms ? cfg_.max_rto_ms : rto;
}

bool AckTracker::track(uint32_t seq, const uint8_t* frame, size_t len, uint32_t now_ms) {
    if (frame == nullptr || len < kMinFrame || len > kMaxFrame || !canSend()) return false;
    for (Slot& s : slots_) {
        if (s.used) continue;
        s.used = true;
        s.seq = seq;
        s.first_tx_ms = now_ms;
        s.deadline_ms = now_ms + rtoFor(0);
        s.retries = 0;
        s.len = static_cast<uint16_t>(len);
        std::memcpy(s.frame.data(), frame, len);
        ++stats_.tracked;
        return true;
    }
    return false;
}

std::optional<uint32_t> AckTracker::onAck(uint32_t seq, uint32_t now_ms) {
    for (Slot& s : slots_) {
        if (!s.used || s.seq != seq) continue;
        s.used = false;
        ++stats_.acked;
        if (s.retries == 0) {
            const uint32_t rtt = now_ms - s.first_tx_ms;
            srtt_.add(rtt);
            return rtt;
        }
        return 0u;  // Karn: ambiguous sample discarded
    }
    ++stats_.unknown_acks;
    return std::nullopt;
}

void AckTracker::clear() {
    for (Slot& s : slots_) s.used = false;
}

std::optional<uint32_t> AckTracker::nextDeadlineIn(uint32_t now_ms) const {
    std::optional<uint32_t> best;
    for (const Slot& s : slots_) {
        if (!s.used) continue;
        const int32_t d = static_cast<int32_t>(s.deadline_ms - now_ms);
        const uint32_t in = d > 0 ? static_cast<uint32_t>(d) : 0u;
        if (!best || in < *best) best = in;
    }
    return best;
}

}  // namespace tb
