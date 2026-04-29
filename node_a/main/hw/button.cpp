#include "button.hpp"

#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/task.h"

namespace
{
constexpr const char* TAG = "button";
}

esp_err_t Button::init(int gpio)
{
    q_ = xQueueCreate(4, sizeof(tb::ButtonEvent));
    if (q_ == nullptr) return ESP_ERR_NO_MEM;
    if (gpio < 0) {
        ESP_LOGI(TAG, "disabled");
        return ESP_OK;
    }
    gpio_ = gpio;
    gpio_config_t io = {};
    io.pin_bit_mask = 1ULL << gpio;
    io.mode = GPIO_MODE_INPUT;
    io.pull_up_en = GPIO_PULLUP_ENABLE;
    io.pull_down_en = GPIO_PULLDOWN_DISABLE;
    io.intr_type = GPIO_INTR_DISABLE;
    esp_err_t err = gpio_config(&io);
    if (err != ESP_OK) return err;

    esp_timer_create_args_t args = {};
    args.callback = &Button::onTick;
    args.arg = this;
    args.dispatch_method = ESP_TIMER_TASK;
    args.name = "button";
    err = esp_timer_create(&args, &timer_);
    if (err == ESP_OK) err = esp_timer_start_periodic(timer_, 10 * 1000);
    ESP_LOGI(TAG, "GPIO%d: short press = next page, long press (1.5 s) = action", gpio);
    return err;
}

void Button::onTick(void* arg)
{
    auto* self = static_cast<Button*>(arg);
    const bool pressed = gpio_get_level(static_cast<gpio_num_t>(self->gpio_)) == 0;
    const uint32_t now = static_cast<uint32_t>(esp_timer_get_time() / 1000);
    const tb::ButtonEvent ev = self->deb_.update(pressed, now);
    if (ev != tb::ButtonEvent::None) xQueueSend(self->q_, &ev, 0);  // drop if UI is behind
}

tb::ButtonEvent Button::wait(TickType_t ticks)
{
    tb::ButtonEvent ev = tb::ButtonEvent::None;
    if (q_ == nullptr || xQueueReceive(q_, &ev, ticks) != pdTRUE) {
        if (q_ == nullptr) vTaskDelay(ticks);
        return tb::ButtonEvent::None;
    }
    return ev;
}
