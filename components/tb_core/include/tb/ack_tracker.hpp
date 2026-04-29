#pragma once
// Sender-side reliability for Node A: keeps copies of unacknowledged frames, retransmits them on
// an adaptive timeout, measures RTT, and reports frames that exhaust their retries.
//
//  * RTO = clamp(2 * SRTT, base_rto, max_rto), doubled per retry (exponential backoff).
//  * Karn's rule: RTT is only sampled from frames that were never retransmitted, so an ACK for a
//    retransmission can't be mistaken for a fast round trip.
//  * Fixed slot array, no heap: worst case kMaxInFlight * kMaxFrame bytes.

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "tb/protocol.hpp"
#include "tb/util.hpp"

namespace tb
{

struct AckTrackerConfig
{
    uint8_t max_in_flight = 4;
    uint8_t max_retries = 3;
    uint32_t base_rto_ms = 300;
    uint32_t max_rto_ms = 3000;
};

class AckTracker
{
public:
    static constexpr size_t kMaxSlots = 8;

    struct Slot
    {
        bool used = false;
        uint32_t seq = 0;
        uint32_t first_tx_ms = 0;
        uint32_t deadline_ms = 0;
        uint8_t retries = 0;
        uint16_t len = 0;
        std::array<uint8_t, kMaxFrame> frame{};
    };

    struct Stats
    {
        uint32_t tracked = 0;
        uint32_t acked = 0;
        uint32_t retransmits = 0;
        uint32_t lost = 0;
        uint32_t unknown_acks = 0;  // ACK for a seq not in flight (late duplicate, or stale)
    };

    explicit AckTracker(const AckTrackerConfig& cfg = {});

    bool canSend() const { return inFlight() < cfg_.max_in_flight; }
    size_t inFlight() const;

    /// Remember a frame that was just transmitted. Returns false if the window is full or len invalid.
    bool track(uint32_t seq, const uint8_t* frame, size_t len, uint32_t now_ms);

    /// Process an ACK. Returns the RTT sample (ms) when the frame was acked on its first
    /// transmission, 0 when acked after a retransmit, nullopt when the seq was not in flight.
    std::optional<uint32_t> onAck(uint32_t seq, uint32_t now_ms);

    /// Handle expired timers. `retransmit(const uint8_t*, size_t)` is called for each frame due for a
    /// resend (already flagged RETRANSMIT with a fresh CRC); `lost(uint32_t seq)` for each frame
    /// that ran out of retries.
    template <typename Retx, typename Lost>
    void poll(uint32_t now_ms, Retx&& retransmit, Lost&& lost)
    {
        for (Slot& s : slots_) {
            if (!s.used || static_cast<int32_t>(now_ms - s.deadline_ms) < 0) continue;
            if (s.retries >= cfg_.max_retries) {
                s.used = false;
                ++stats_.lost;
                lost(s.seq);
                continue;
            }
            ++s.retries;
            ++stats_.retransmits;
            if (s.retries == 1) markRetransmit(s.frame.data(), s.len);  // flag once; CRC updated
            s.deadline_ms = now_ms + rtoFor(s.retries);
            retransmit(static_cast<const uint8_t*>(s.frame.data()), static_cast<size_t>(s.len));
        }
    }

    /// Drop everything in flight (link lost); not counted as lost frames.
    void clear();

    /// Milliseconds until the earliest deadline (for sizing the select() timeout); nullopt if idle.
    std::optional<uint32_t> nextDeadlineIn(uint32_t now_ms) const;

    uint32_t currentRto() const { return rtoFor(0); }
    uint16_t srttMs() const { return srtt_.primed() ? static_cast<uint16_t>(srtt_.value()) : 0xFFFF; }
    const Stats& stats() const { return stats_; }

private:
    uint32_t rtoFor(uint8_t retries) const;

    AckTrackerConfig cfg_;
    std::array<Slot, kMaxSlots> slots_{};
    Ewma srtt_{3};
    Stats stats_;
};

}  // namespace tb
