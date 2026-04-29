#pragma once
// Button debouncer with short/long press classification. Feed it the raw level at a fixed period.

#include <cstdint>

namespace tb
{

enum class ButtonEvent : uint8_t
{
    None,
    ShortPress,
    LongPress
};

class Debouncer
{
public:
    Debouncer(uint32_t stable_ms = 30, uint32_t long_ms = 1500) : stable_ms_(stable_ms), long_ms_(long_ms) {}

    /// `pressed` is the raw (already polarity-corrected) level. Returns at most one event per press:
    /// LongPress fires while still held once `long_ms` elapses; ShortPress fires on release.
    ButtonEvent update(bool pressed, uint32_t now_ms)
    {
        if (pressed != raw_) {
            raw_ = pressed;
            raw_since_ = now_ms;
        }
        if (raw_ != stable_ && now_ms - raw_since_ >= stable_ms_) {
            stable_ = raw_;
            if (stable_) {
                press_start_ = now_ms;
                long_fired_ = false;
            } else if (!long_fired_) {
                return ButtonEvent::ShortPress;
            }
        }
        if (stable_ && !long_fired_ && now_ms - press_start_ >= long_ms_) {
            long_fired_ = true;
            return ButtonEvent::LongPress;
        }
        return ButtonEvent::None;
    }

    bool pressed() const { return stable_; }

private:
    uint32_t stable_ms_;
    uint32_t long_ms_;
    bool raw_ = false;
    bool stable_ = false;
    bool long_fired_ = false;
    uint32_t raw_since_ = 0;
    uint32_t press_start_ = 0;
};

}  // namespace tb
