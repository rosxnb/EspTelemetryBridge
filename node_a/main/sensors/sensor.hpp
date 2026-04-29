#pragma once
// Sensor abstraction. Every physical or simulated source implements this interface, so the hub,
// telemetry and UI never know whether a value came from silicon or from a model. Adding a real
// light/IR part later is a new subclass plus one Kconfig choice; nothing upstream changes.

#include <cstdint>

#include "esp_err.h"
#include "tb/protocol.hpp"
#include "tb/virtual_sensors.hpp"

struct Reading
{
    bool valid = false;
    int32_t value_milli = 0;
};

class Sensor
{
public:
    virtual ~Sensor() = default;
    virtual tb::SensorId id() const = 0;
    /// Short driver tag for logs/UI: "tsens", "adc1", "ldr", "bh1750", "gpio", "virtual".
    virtual const char* driver() const = 0;
    virtual bool simulated() const { return false; }
    /// May be called again after failure (hot-plug retry). Must not block more than a few ms.
    virtual esp_err_t init() = 0;
    virtual Reading read(uint32_t now_ms) = 0;
    /// Only meaningful for simulated sensors.
    virtual void setProfile(tb::SensorProfile) {}
};
