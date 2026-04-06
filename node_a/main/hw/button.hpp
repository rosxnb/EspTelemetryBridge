#pragma once
// Polled, debounced push button. A 10 ms esp_timer samples the pin; classified presses are posted
// to a FreeRTOS queue (never blocking) for the UI task to consume.

#include "esp_err.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "tb/debouncer.hpp"

class Button {
public:
    /// Active-low input with pull-up (DevKit BOOT button). gpio < 0 disables the button.
    esp_err_t init(int gpio);
    /// Wait up to `ticks` for a press event.
    tb::ButtonEvent wait(TickType_t ticks);

private:
    static void onTick(void* arg);

    int gpio_ = -1;
    tb::Debouncer deb_;
    QueueHandle_t q_ = nullptr;
    esp_timer_handle_t timer_ = nullptr;
};
