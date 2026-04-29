#pragma once
// Receiver-side duplicate suppression (Node B, and Node A for commands).
//
// SeqWindow is a 64-entry sliding bitmap anchored at the highest sequence number seen, the same
// scheme IPsec uses for anti-replay. PeerRx adds sender-reboot detection: a restarted sender begins
// again at seq 0, which a plain window would wrongly reject, so the window is reset when the
// sender's uptime goes backwards or after an explicit reset (BOOT event).

#include <cstdint>

#include "tb/protocol.hpp"

namespace tb
{

enum class SeqVerdict : uint8_t
{
    New,        // first time seen: process and forward
    Duplicate,  // seen before (a retransmit whose ACK was lost): re-ACK, do not forward
    Stale,      // older than the window: re-ACK, do not forward
};

const char* seqVerdictName(SeqVerdict v);

class SeqWindow
{
public:
    static constexpr uint32_t kSize = 64;

    SeqVerdict check(uint32_t seq)
    {
        if (!primed_) {
            primed_ = true;
            top_ = seq;
            bits_ = 1;
            in_order_ = 1;
            return SeqVerdict::New;
        }
        if (seqNewer(seq, top_)) {
            const uint32_t shift = seq - top_;
            bits_ = shift >= kSize ? 0 : bits_ << shift;
            bits_ |= 1;
            in_order_ = shift == 1 ? in_order_ + 1 : 1;  // a jump means frames were lost
            top_ = seq;
            return SeqVerdict::New;
        }
        const uint32_t back = top_ - seq;
        if (back >= kSize) return SeqVerdict::Stale;
        const uint64_t mask = uint64_t{1} << back;
        if (bits_ & mask) return SeqVerdict::Duplicate;
        bits_ |= mask;  // late but new (reordered or recovered by retransmit)
        return SeqVerdict::New;
    }

    void reset()
    {
        primed_ = false;
        bits_ = 0;
        top_ = 0;
        in_order_ = 0;
    }
    uint32_t top() const { return top_; }
    /// Consecutive in-order frames since the last gap (diagnostic, carried in ACK.rx_window).
    uint16_t inOrderRun() const { return in_order_ > 0xFFFF ? 0xFFFF : static_cast<uint16_t>(in_order_); }

private:
    bool primed_ = false;
    uint32_t top_ = 0;
    uint64_t bits_ = 0;
    uint32_t in_order_ = 0;
};

class PeerRx
{
public:
    /// Classify a frame from this peer. Resets the window if the peer's uptime went backwards.
    SeqVerdict onFrame(uint32_t seq, uint32_t uptime_ms)
    {
        if (have_uptime_ && static_cast<int32_t>(max_uptime_ms_ - uptime_ms) > static_cast<int32_t>(kUptimeSlackMs)) {
            ++reboots_detected_;
            window_.reset();
            max_uptime_ms_ = uptime_ms;
        }
        if (!have_uptime_ || static_cast<int32_t>(uptime_ms - max_uptime_ms_) > 0) max_uptime_ms_ = uptime_ms;
        have_uptime_ = true;
        return window_.check(seq);
    }
    void reset()
    {
        window_.reset();
        have_uptime_ = false;
    }
    const SeqWindow& window() const { return window_; }
    uint32_t rebootsDetected() const { return reboots_detected_; }

private:
    // A retransmission is a byte-identical copy, so it carries the *original* uptime and can be a
    // few seconds older than frames already received. Only a regression larger than the longest
    // possible retransmit age (retries x max RTO, < 10 s) is treated as a reboot; quick reboots are
    // caught by the explicit BOOT event instead.
    static constexpr uint32_t kUptimeSlackMs = 10000;
    SeqWindow window_;
    bool have_uptime_ = false;
    uint32_t max_uptime_ms_ = 0;
    uint32_t reboots_detected_ = 0;
};

}  // namespace tb
