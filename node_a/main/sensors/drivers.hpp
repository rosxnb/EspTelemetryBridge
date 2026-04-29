#pragma once
// Concrete sensor drivers. Which ones are instantiated is decided by Kconfig in app_main.

#include "adc_unit.hpp"
#include "driver/i2c_master.h"
#include "sensor.hpp"

#if CONFIG_SOC_TEMP_SENSOR_SUPPORTED
#include "driver/temperature_sensor.h"

/// On-die temperature sensor (reads die temperature, typically 5–15 °C above ambient).
class ChipTempSensor final : public Sensor
{
public:
    tb::SensorId id() const override { return tb::SensorId::TempChip; }
    const char* driver() const override { return "tsens"; }
    esp_err_t init() override;
    Reading read(uint32_t now_ms) override;

private:
    temperature_sensor_handle_t h_ = nullptr;
};
#endif

/// Calibrated ADC1 voltage in mV (a pot, a battery divider, any analog signal).
class AdcVoltageSensor final : public Sensor
{
public:
    AdcVoltageSensor(int gpio, int oversample) : gpio_(gpio), oversample_(oversample) {}
    tb::SensorId id() const override { return tb::SensorId::AdcMv; }
    const char* driver() const override { return "adc1"; }
    esp_err_t init() override { return AdcUnit::instance().addPin(gpio_, ch_); }
    Reading read(uint32_t now_ms) override;

private:
    int gpio_;
    int oversample_;
    adc_channel_t ch_{};
};

/// Light via an LDR (to 3V3) + fixed resistor (to GND) divider; lux from the LDR power law.
class LdrLightSensor final : public Sensor
{
public:
    LdrLightSensor(int gpio, int fixed_ohm, int oversample)
        : gpio_(gpio), fixed_ohm_(fixed_ohm), oversample_(oversample)
    {}
    tb::SensorId id() const override { return tb::SensorId::LightLux; }
    const char* driver() const override { return "ldr"; }
    esp_err_t init() override { return AdcUnit::instance().addPin(gpio_, ch_); }
    Reading read(uint32_t now_ms) override;

private:
    int gpio_;
    int fixed_ohm_;
    int oversample_;
    adc_channel_t ch_{};
};

/// BH1750 ambient light sensor (I2C, continuous high-resolution mode, 1 lx resolution).
class Bh1750Sensor final : public Sensor
{
public:
    Bh1750Sensor(i2c_master_bus_handle_t bus, uint8_t addr) : bus_(bus), addr_(addr) {}
    tb::SensorId id() const override { return tb::SensorId::LightLux; }
    const char* driver() const override { return "bh1750"; }
    esp_err_t init() override;
    Reading read(uint32_t now_ms) override;

private:
    i2c_master_bus_handle_t bus_;
    uint8_t addr_;
    i2c_master_dev_handle_t dev_ = nullptr;
};

/// Digital IR obstacle/presence module (comparator output on a GPIO).
class IrGpioSensor final : public Sensor
{
public:
    IrGpioSensor(int gpio, bool active_low) : gpio_(gpio), active_low_(active_low) {}
    tb::SensorId id() const override { return tb::SensorId::IrProx; }
    const char* driver() const override { return "gpio"; }
    esp_err_t init() override;
    Reading read(uint32_t now_ms) override;

private:
    int gpio_;
    bool active_low_;
};

/// Simulated light sensor backed by tb::VirtualLight.
class VirtualLightSensor final : public Sensor
{
public:
    VirtualLightSensor(uint32_t seed, uint32_t day_ms) : model_(seed, day_ms) {}
    tb::SensorId id() const override { return tb::SensorId::LightLux; }
    const char* driver() const override { return "virtual"; }
    bool simulated() const override { return true; }
    esp_err_t init() override { return ESP_OK; }
    Reading read(uint32_t now_ms) override
    {
        const auto r = model_.sample(now_ms);
        return Reading{r.valid, r.value_milli};
    }
    void setProfile(tb::SensorProfile p) override { model_.setProfile(p); }

private:
    tb::VirtualLight model_;
};

/// Simulated IR presence sensor backed by tb::VirtualIr.
class VirtualIrSensor final : public Sensor
{
public:
    explicit VirtualIrSensor(uint32_t seed) : model_(seed) {}
    tb::SensorId id() const override { return tb::SensorId::IrProx; }
    const char* driver() const override { return "virtual"; }
    bool simulated() const override { return true; }
    esp_err_t init() override { return ESP_OK; }
    Reading read(uint32_t now_ms) override
    {
        const auto r = model_.sample(now_ms);
        return Reading{r.valid, r.value_milli};
    }
    void setProfile(tb::SensorProfile p) override { model_.setProfile(p); }

private:
    tb::VirtualIr model_;
};
