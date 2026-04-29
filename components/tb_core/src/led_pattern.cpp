#include "tb/led_pattern.hpp"

namespace tb
{
namespace
{

constexpr uint16_t kFull = 1000;

// On for `on_ms` at each of `count` pulses spaced `spacing_ms` apart, then dark for the rest of `period_ms`.
uint16_t pulses(uint32_t t, uint32_t count, uint32_t on_ms, uint32_t spacing_ms, uint32_t period_ms)
{
    const uint32_t phase = t % period_ms;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t start = i * spacing_ms;
        if (phase >= start && phase < start + on_ms) return kFull;
    }
    return 0;
}

// Morse SOS as on/off timeline in 150 ms units: dot = 1 on, dash = 3 on, gaps 1 / 3 / 7.
constexpr uint8_t kSos[] = {1, 1, 1, 1, 1, 3,   // S: on,off,on,off,on,(letter gap)
                            3, 1, 3, 1, 3, 3,   // O
                            1, 1, 1, 1, 1, 7};  // S + word gap
uint16_t sos(uint32_t t)
{
    constexpr uint32_t kUnit = 150;
    uint32_t total = 0;
    for (uint8_t u : kSos) total += u;
    uint32_t phase = (t / kUnit) % total;
    for (size_t i = 0; i < sizeof kSos; ++i) {
        if (phase < kSos[i]) return (i % 2 == 0) ? kFull : 0;
        phase -= kSos[i];
    }
    return 0;
}

}  // namespace

LedPattern patternForState(LinkState s)
{
    switch (s) {
        case LinkState::Boot: return LedPattern::Solid;
        case LinkState::Provisioning: return LedPattern::DoubleBlink;
        case LinkState::WifiConnecting: return LedPattern::FastBlink;
        case LinkState::Discovering: return LedPattern::SlowBlink;
        case LinkState::Linked: return LedPattern::Breathe;
        case LinkState::Degraded: return LedPattern::TripleBurst;
        case LinkState::Error: return LedPattern::Sos;
    }
    return LedPattern::Off;
}

LedPattern patternForMode(LedMode mode, LinkState s)
{
    switch (mode) {
        case LedMode::Auto: return patternForState(s);
        case LedMode::Off: return LedPattern::Off;
        case LedMode::On: return LedPattern::Solid;
        case LedMode::Blink: return LedPattern::SlowBlink;
        case LedMode::Breathe: return LedPattern::Breathe;
    }
    return patternForState(s);
}

const char* ledPatternName(LedPattern p)
{
    switch (p) {
        case LedPattern::Off: return "off";
        case LedPattern::Solid: return "solid";
        case LedPattern::DoubleBlink: return "double";
        case LedPattern::FastBlink: return "fast";
        case LedPattern::SlowBlink: return "slow";
        case LedPattern::Breathe: return "breathe";
        case LedPattern::TripleBurst: return "triple";
        case LedPattern::Sos: return "sos";
    }
    return "?";
}

uint16_t ledBrightness(LedPattern p, uint32_t t)
{
    switch (p) {
        case LedPattern::Off: return 0;
        case LedPattern::Solid: return kFull;
        case LedPattern::DoubleBlink: return pulses(t, 2, 80, 240, 1200);
        case LedPattern::FastBlink: return (t % 250) < 125 ? kFull : 0;
        case LedPattern::SlowBlink: return (t % 1000) < 500 ? kFull : 0;
        case LedPattern::TripleBurst: return pulses(t, 3, 80, 200, 1500);
        case LedPattern::Sos: return sos(t);
        case LedPattern::Breathe: {
            constexpr uint32_t kPeriod = 3000;
            const uint32_t phase = t % kPeriod;
            const uint32_t half = kPeriod / 2;
            const uint32_t lin = phase < half ? phase * kFull / half : (kPeriod - phase) * kFull / half;
            // Perceptual (gamma ~2) correction so the fade looks linear to the eye; floor at 2 %.
            const uint32_t g = lin * lin / kFull;
            return static_cast<uint16_t>(20 + g * (kFull - 20) / kFull);
        }
    }
    return 0;
}

}  // namespace tb
