#pragma once
// Small numeric helpers shared by firmware and tests.

#include <cstdint>

namespace tb
{

/// xorshift32 PRNG: deterministic, 4 bytes of state, good enough for simulation and fault injection.
class Rng
{
public:
    explicit Rng(uint32_t seed = 0x9E3779B9u) : s_(seed ? seed : 1u) {}
    uint32_t next()
    {
        s_ ^= s_ << 13;
        s_ ^= s_ >> 17;
        s_ ^= s_ << 5;
        return s_;
    }
    /// Uniform in [0, n).
    uint32_t below(uint32_t n) { return n ? next() % n : 0; }
    /// True with probability pct/100.
    bool chance(uint8_t pct) { return pct >= 100 || below(100) < pct; }
    /// Uniform in [-amp, +amp].
    int32_t jitter(int32_t amp) { return amp <= 0 ? 0 : static_cast<int32_t>(below(2u * amp + 1)) - amp; }

private:
    uint32_t s_;
};

/// Integer EWMA with alpha = 1/2^shift (RFC 6298 style RTT smoothing).
class Ewma
{
public:
    explicit Ewma(uint8_t shift = 3) : shift_(shift) {}
    void add(uint32_t sample)
    {
        if (!primed_) {
            value_ = sample << shift_;
            primed_ = true;
        } else {
            value_ = value_ - (value_ >> shift_) + sample;
        }
    }
    bool primed() const { return primed_; }
    uint32_t value() const { return value_ >> shift_; }
    void reset()
    {
        primed_ = false;
        value_ = 0;
    }

private:
    uint8_t shift_;
    uint32_t value_ = 0;
    bool primed_ = false;
};

}  // namespace tb
