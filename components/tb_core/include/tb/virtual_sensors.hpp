#pragma once
// Simulated light and IR sensors. They stand in for real parts until hardware is available and,
// through profiles, reproduce the failure modes real sensors have (noise, stuck output, dropouts)
// so the telemetry pipeline and host tests can exercise them deterministically.

#include <cstdint>

#include "tb/util.hpp"

namespace tb
{

enum class SensorProfile : uint8_t
{
    Normal = 0,
    Noisy = 1,
    Stuck = 2,
    Failing = 3
};
const char* sensorProfileName(SensorProfile p);

struct ModelReading
{
    bool valid = false;
    int32_t value_milli = 0;
};

/// Ambient light: compressed "day" (default 2 min) sine from ~5 lux night to ~800 lux noon.
class VirtualLight
{
public:
    explicit VirtualLight(uint32_t seed = 1, uint32_t day_ms = 120000) : rng_(seed), day_ms_(day_ms) {}
    void setProfile(SensorProfile p) { profile_ = p; }
    SensorProfile profile() const { return profile_; }
    ModelReading sample(uint32_t now_ms);

private:
    Rng rng_;
    uint32_t day_ms_;
    SensorProfile profile_ = SensorProfile::Normal;
    ModelReading last_{};
};

/// IR proximity / presence (0 or 1000 milli = 0/1): random visits of 2–6 s.
class VirtualIr
{
public:
    explicit VirtualIr(uint32_t seed = 2) : rng_(seed) {}
    void setProfile(SensorProfile p) { profile_ = p; }
    SensorProfile profile() const { return profile_; }
    ModelReading sample(uint32_t now_ms);

private:
    Rng rng_;
    SensorProfile profile_ = SensorProfile::Normal;
    bool present_ = false;
    uint32_t until_ms_ = 0;
    uint32_t last_decision_ms_ = 0;
};

/// Integer sine approximation (Bhaskara I), input in permille of a full turn, output -1000..1000.
int32_t sinePermille(uint32_t phase_permille);

}  // namespace tb
