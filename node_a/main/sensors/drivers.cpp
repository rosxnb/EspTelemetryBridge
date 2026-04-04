#include "drivers.hpp"

#include <cmath>

#include "driver/gpio.h"
#include "esp_log.h"

namespace {
constexpr const char* TAG = "sensors";
constexpr int kI2cTimeoutMs = 20;  // bounded: a missing/hung device can never stall the sensor task
}  // namespace

// ------------------------------------------------------------------------------------------------
#if CONFIG_SOC_TEMP_SENSOR_SUPPORTED
esp_err_t ChipTempSensor::init() {
    if (h_ != nullptr) return ESP_OK;
    temperature_sensor_config_t cfg = TEMPERATURE_SENSOR_CONFIG_DEFAULT(-10, 80);
    esp_err_t err = temperature_sensor_install(&cfg, &h_);
    if (err == ESP_OK) err = temperature_sensor_enable(h_);
    return err;
}

Reading ChipTempSensor::read(uint32_t) {
    float c = 0;
    if (temperature_sensor_get_celsius(h_, &c) != ESP_OK) return {};
    return Reading{true, static_cast<int32_t>(std::lround(c * 1000.0f))};
}
#endif

// ------------------------------------------------------------------------------------------------
Reading AdcVoltageSensor::read(uint32_t) {
    int mv = 0;
    if (AdcUnit::instance().readMv(ch_, oversample_, mv) != ESP_OK) return {};
    return Reading{true, mv * 1000};
}

// ------------------------------------------------------------------------------------------------
Reading LdrLightSensor::read(uint32_t) {
    // Divider: 3V3 -- LDR -- ADC -- R_fixed -- GND  =>  R_ldr = R_fixed * (Vcc - V) / V.
    // Typical GL5528: R ~= 15 kOhm at 10 lx, gamma ~= 0.7  =>  lux = 10 * (R10 / R)^(1/gamma).
    constexpr float kVccMv = 3300.0f;
    constexpr float kR10 = 15000.0f;
    constexpr float kInvGamma = 1.0f / 0.7f;
    int mv = 0;
    if (AdcUnit::instance().readMv(ch_, oversample_, mv) != ESP_OK) return {};
    if (mv <= 5) return Reading{true, 0};                       // dark / open circuit
    if (mv >= static_cast<int>(kVccMv) - 5) return {};          // shorted LDR: implausible, flag invalid
    const float r_ldr = static_cast<float>(fixed_ohm_) * (kVccMv - static_cast<float>(mv)) / static_cast<float>(mv);
    const float lux = 10.0f * std::pow(kR10 / r_ldr, kInvGamma);
    return Reading{true, static_cast<int32_t>(std::lround(std::fmin(lux, 100000.0f) * 1000.0f))};
}

// ------------------------------------------------------------------------------------------------
esp_err_t Bh1750Sensor::init() {
    if (dev_ == nullptr) {
        esp_err_t err = i2c_master_probe(bus_, addr_, kI2cTimeoutMs);
        if (err != ESP_OK) return err;
        i2c_device_config_t dc = {};
        dc.dev_addr_length = I2C_ADDR_BIT_LEN_7;
        dc.device_address = addr_;
        dc.scl_speed_hz = 100000;  // BH1750 supports 400 kHz; 100 kHz is more tolerant of long wires
        err = i2c_master_bus_add_device(bus_, &dc, &dev_);
        if (err != ESP_OK) return err;
    }
    const uint8_t power_on = 0x01;
    const uint8_t cont_hres = 0x10;  // continuous H-resolution mode, 120 ms per conversion
    esp_err_t err = i2c_master_transmit(dev_, &power_on, 1, kI2cTimeoutMs);
    if (err == ESP_OK) err = i2c_master_transmit(dev_, &cont_hres, 1, kI2cTimeoutMs);
    return err;
}

Reading Bh1750Sensor::read(uint32_t) {
    uint8_t b[2] = {};
    if (i2c_master_receive(dev_, b, sizeof b, kI2cTimeoutMs) != ESP_OK) return {};
    const uint32_t raw = (static_cast<uint32_t>(b[0]) << 8) | b[1];
    return Reading{true, static_cast<int32_t>(raw * 10000u / 12u)};  // lux = raw / 1.2
}

// ------------------------------------------------------------------------------------------------
esp_err_t IrGpioSensor::init() {
    gpio_config_t io = {};
    io.pin_bit_mask = 1ULL << gpio_;
    io.mode = GPIO_MODE_INPUT;
    io.pull_up_en = active_low_ ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE;
    io.pull_down_en = active_low_ ? GPIO_PULLDOWN_DISABLE : GPIO_PULLDOWN_ENABLE;
    io.intr_type = GPIO_INTR_DISABLE;
    const esp_err_t err = gpio_config(&io);
    if (err == ESP_OK) ESP_LOGI(TAG, "IR module on GPIO%d (%s)", gpio_, active_low_ ? "active-low" : "active-high");
    return err;
}

Reading IrGpioSensor::read(uint32_t) {
    const bool level = gpio_get_level(static_cast<gpio_num_t>(gpio_)) != 0;
    return Reading{true, (level != active_low_) ? 1000 : 0};
}
