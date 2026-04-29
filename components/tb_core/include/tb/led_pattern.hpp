#pragma once
// LED pattern generator: maps (pattern, time) -> brightness in permille. Pure function so the
// exact waveforms are unit-tested; the firmware only writes the result into a LEDC channel.

#include <cstdint>

#include "tb/protocol.hpp"

namespace tb
{

enum class LedPattern : uint8_t
{
    Off,
    Solid,
    DoubleBlink,  // two 80 ms flashes every 1.2 s
    FastBlink,    // 4 Hz, 50 % duty
    SlowBlink,    // 1 Hz, 50 % duty
    Breathe,      // 3 s triangle-wave fade with gamma correction
    TripleBurst,  // three 80 ms flashes every 1.5 s
    Sos,          // ... --- ...
};

/// Mode requested by the host via CMD LED (command id 4).
enum class LedMode : uint8_t
{
    Auto = 0,
    Off = 1,
    On = 2,
    Blink = 3,
    Breathe = 4
};

LedPattern patternForState(LinkState s);
LedPattern patternForMode(LedMode mode, LinkState s);
const char* ledPatternName(LedPattern p);

/// Brightness 0..1000 for `p` at time `t_ms`.
uint16_t ledBrightness(LedPattern p, uint32_t t_ms);

}  // namespace tb
