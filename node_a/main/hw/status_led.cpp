#include "status_led.hpp"

#include "driver/ledc.h"
#include "esp_log.h"

namespace
{
constexpr const char* TAG = "led";
constexpr ledc_mode_t kMode = LEDC_LOW_SPEED_MODE;
constexpr ledc_channel_t kChannel = LEDC_CHANNEL_0;
constexpr ledc_timer_t kTimer = LEDC_TIMER_0;
constexpr ledc_timer_bit_t kRes = LEDC_TIMER_13_BIT;
constexpr uint32_t kMaxDuty = (1u << 13) - 1;
constexpr uint64_t kTickUs = 20 * 1000;
}  // namespace

esp_err_t StatusLed::init(int gpio, bool active_low)
{
    ledc_timer_config_t t = {};
    t.speed_mode = kMode;
    t.duty_resolution = kRes;
    t.timer_num = kTimer;
    t.freq_hz = 5000;
    t.clk_cfg = LEDC_AUTO_CLK;
    esp_err_t err = ledc_timer_config(&t);
    if (err != ESP_OK) return err;

    ledc_channel_config_t c = {};
    c.gpio_num = gpio;
    c.speed_mode = kMode;
    c.channel = kChannel;
    c.timer_sel = kTimer;
    c.duty = 0;
    c.hpoint = 0;
    c.flags.output_invert = active_low ? 1 : 0;
    err = ledc_channel_config(&c);
    if (err != ESP_OK) return err;

    esp_timer_create_args_t args = {};
    args.callback = &StatusLed::onTick;
    args.arg = this;
    args.dispatch_method = ESP_TIMER_TASK;
    args.name = "led";
    err = esp_timer_create(&args, &timer_);
    if (err == ESP_OK) err = esp_timer_start_periodic(timer_, kTickUs);
    ready_ = err == ESP_OK;
    ESP_LOGI(TAG, "GPIO%d PWM %s", gpio, ready_ ? "ready" : esp_err_to_name(err));
    return err;
}

void StatusLed::onTick(void* arg)
{
    auto* self = static_cast<StatusLed*>(arg);
    const uint32_t t_ms = static_cast<uint32_t>(esp_timer_get_time() / 1000);
    const uint16_t permille = tb::ledBrightness(self->pattern(), t_ms);
    const uint32_t duty = permille * kMaxDuty / 1000;
    if (duty == self->last_duty_) return;  // skip redundant register writes
    self->last_duty_ = duty;
    ledc_set_duty_and_update(kMode, kChannel, duty, 0);
}
