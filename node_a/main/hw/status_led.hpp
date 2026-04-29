#pragma once
// Status LED on a LEDC PWM channel. A 20 ms esp_timer callback evaluates tb::ledBrightness() for the
// current pattern, so patterns are glitch-free and no task ever sleeps to make a blink.

#include <atomic>
#include <cstdint>

#include "esp_err.h"
#include "esp_timer.h"
#include "tb/led_pattern.hpp"

class StatusLed
{
public:
    esp_err_t init(int gpio, bool active_low);
    void setPattern(tb::LedPattern p) { pattern_.store(static_cast<uint8_t>(p)); }
    tb::LedPattern pattern() const { return static_cast<tb::LedPattern>(pattern_.load()); }

private:
    static void onTick(void* arg);

    std::atomic<uint8_t> pattern_{static_cast<uint8_t>(tb::LedPattern::Solid)};
    esp_timer_handle_t timer_ = nullptr;
    uint32_t last_duty_ = UINT32_MAX;
    bool ready_ = false;
};
