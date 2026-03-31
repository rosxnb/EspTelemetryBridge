#include "tb/virtual_sensors.hpp"

namespace tb {

const char* sensorProfileName(SensorProfile p) {
    switch (p) {
        case SensorProfile::Normal: return "normal";
        case SensorProfile::Noisy: return "noisy";
        case SensorProfile::Stuck: return "stuck";
        case SensorProfile::Failing: return "failing";
    }
    return "?";
}

int32_t sinePermille(uint32_t phase_permille) {
    // Bhaskara I: sin(x) ~= 16x(pi-x) / (5pi^2 - 4x(pi-x)) for x in [0, pi]; max error ~0.2 %.
    const int32_t p = static_cast<int32_t>(phase_permille % 1000);
    const bool neg = p >= 500;
    const int64_t x = neg ? p - 500 : p;  // 0..499 maps to 0..pi
    const int64_t num = 16 * x * (500 - x);
    const int64_t den = 5 * 500 * 500 - 4 * x * (500 - x);
    const int32_t v = static_cast<int32_t>(num * 1000 / den);
    return neg ? -v : v;
}

ModelReading VirtualLight::sample(uint32_t now_ms) {
    if (profile_ == SensorProfile::Stuck && last_.valid) return last_;
    if (profile_ == SensorProfile::Failing && rng_.chance(40)) return ModelReading{false, 0};

    const uint32_t phase = static_cast<uint32_t>((static_cast<uint64_t>(now_ms % day_ms_) * 1000) / day_ms_);
    const int32_t s = sinePermille(phase);              // -1000..1000
    const int32_t daylight = s > 0 ? s : 0;              // night clamps to 0
    int32_t lux_milli = 5000 + daylight * 795;           // 5 lux .. 800 lux
    const int32_t noise_pct = profile_ == SensorProfile::Noisy ? 25 : 2;
    lux_milli += rng_.jitter(lux_milli / 100 * noise_pct);
    if (lux_milli < 0) lux_milli = 0;
    last_ = ModelReading{true, lux_milli};
    return last_;
}

ModelReading VirtualIr::sample(uint32_t now_ms) {
    if (profile_ == SensorProfile::Failing && rng_.chance(40)) return ModelReading{false, 0};
    if (profile_ == SensorProfile::Stuck) return ModelReading{true, 1000};
    if (profile_ == SensorProfile::Noisy) {
        return ModelReading{true, rng_.chance(50) ? 1000 : 0};  // chattering output
    }
    if (present_ && now_ms >= until_ms_) present_ = false;
    // Decide at most once per second whether someone walks by (~6 % chance each second).
    if (!present_ && now_ms - last_decision_ms_ >= 1000) {
        last_decision_ms_ = now_ms;
        if (rng_.chance(6)) {
            present_ = true;
            until_ms_ = now_ms + 2000 + rng_.below(4000);
        }
    }
    return ModelReading{true, present_ ? 1000 : 0};
}

}  // namespace tb
