#pragma once
// Deterministic fault injection for Node B (HIL testing of Node A's reliability logic).
// Modes are mutually exclusive; percentages use a seeded PRNG so a test run is reproducible.

#include <cstddef>
#include <cstdint>

#include "tb/util.hpp"

namespace tb
{

enum class FaultMode : uint8_t
{
    None = 0,
    DropAck,     // receive and forward normally, but suppress the ACK
    DropPacket,  // discard the incoming datagram before validation
    Corrupt,     // flip one random bit of the incoming datagram before validation
    Blackout,    // drop everything (both directions) until the deadline
};

const char* faultModeName(FaultMode m);
bool parseFaultMode(const char* s, FaultMode& out);

class FaultInjector
{
public:
    struct Stats
    {
        uint32_t dropped_acks = 0;
        uint32_t dropped_packets = 0;
        uint32_t corrupted = 0;
        uint32_t blackout_drops = 0;
    };

    explicit FaultInjector(uint32_t seed = 0xC0FFEE) : rng_(seed) {}

    /// pct 0..100 for DropAck/DropPacket/Corrupt; for Blackout, `duration_ms` from `now_ms`.
    void set(FaultMode mode, uint8_t pct, uint32_t now_ms = 0, uint32_t duration_ms = 0);
    void clear() { set(FaultMode::None, 0); }
    void reseed(uint32_t seed) { rng_ = Rng(seed); }

    /// Called for every received datagram. Returns false if it must be discarded; may corrupt it.
    bool onRx(uint8_t* buf, size_t len, uint32_t now_ms);
    /// Called before sending an ACK. Returns false to suppress it.
    bool allowAck(uint32_t now_ms);
    /// Called before sending any other outgoing frame (commands, discovery replies).
    bool allowTx(uint32_t now_ms);

    FaultMode mode() const { return mode_; }
    uint8_t pct() const { return pct_; }
    bool blackoutActive(uint32_t now_ms) const;
    uint32_t blackoutRemainingMs(uint32_t now_ms) const;
    const Stats& stats() const { return stats_; }
    void resetStats() { stats_ = Stats{}; }

private:
    void expire(uint32_t now_ms);

    Rng rng_;
    FaultMode mode_ = FaultMode::None;
    uint8_t pct_ = 0;
    uint32_t blackout_until_ms_ = 0;
    Stats stats_;
};

/// Exponential backoff helper: 1 s, 2 s, 4 s, ... capped.
class Backoff
{
public:
    Backoff(uint32_t min_ms, uint32_t max_ms) : min_(min_ms), max_(max_ms), cur_(min_ms) {}
    uint32_t next()
    {
        const uint32_t v = cur_;
        cur_ = cur_ >= max_ / 2 ? max_ : cur_ * 2;
        return v;
    }
    void reset() { cur_ = min_; }
    uint32_t peek() const { return cur_; }

private:
    uint32_t min_;
    uint32_t max_;
    uint32_t cur_;
};

}  // namespace tb
