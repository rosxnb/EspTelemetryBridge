#pragma once
// Owns the sensor list, samples it from the sensor task, and publishes a locked snapshot for the
// link and UI tasks. Also implements value injection (host INJECT command), simulated-sensor
// profiles, per-sensor health tracking and hot-plug retry of sensors whose init failed.

#include <array>
#include <cstddef>
#include <cstdint>

#include "rtos_util.hpp"
#include "sensor.hpp"
#include "tb/protocol.hpp"

struct SensorStatus
{
    uint8_t id = 0;
    const char* driver = "";
    bool present = false;  // init succeeded
    bool simulated = false;
    bool overridden = false;
    bool faulted = false;
    Reading last{};
    uint32_t reads = 0;
    uint32_t failures = 0;
};

class SensorHub
{
public:
    static constexpr size_t kMax = tb::kMaxSamples;
    static constexpr uint32_t kFaultAfter = 5;      // consecutive failed reads -> fault
    static constexpr uint32_t kRetryInitMs = 5000;  // re-init period for absent sensors

    /// Called (from the sensor task) when a sensor enters or leaves the faulted state.
    using FaultCallback = void (*)(uint8_t sensor_id, bool faulted, void* ctx);

    bool add(Sensor* s);
    void initAll(uint32_t now_ms);
    /// Sample every sensor once. Sensor I/O happens outside the lock.
    void sampleAll(uint32_t now_ms);

    /// Copy the latest samples into `out` (wire format). Returns the count.
    size_t snapshot(tb::Sample* out, size_t cap) const;
    size_t status(SensorStatus* out, size_t cap) const;

    bool inject(uint8_t sensor_id, int32_t value_milli, uint16_t hold_s, uint32_t now_ms);
    /// 0xFF clears every override.
    void clearInject(uint8_t sensor_id);
    void setProfile(tb::SensorProfile p);
    tb::SensorProfile profile() const
    {
        LockGuard g(mu_);
        return profile_;
    }

    void onFault(FaultCallback cb, void* ctx)
    {
        fault_cb_ = cb;
        fault_ctx_ = ctx;
    }

private:
    struct Entry
    {
        Sensor* sensor = nullptr;
        bool present = false;
        uint32_t last_init_ms = 0;
        Reading last{};
        uint32_t reads = 0;
        uint32_t failures = 0;
        uint32_t consecutive_fail = 0;
        bool faulted = false;
        bool ovr_active = false;
        int32_t ovr_value = 0;
        uint32_t ovr_until_ms = 0;  // 0 = until cleared
    };

    mutable Mutex mu_;
    std::array<Entry, kMax> entries_{};
    size_t count_ = 0;
    tb::SensorProfile profile_ = tb::SensorProfile::Normal;          // requested (any task, locked)
    tb::SensorProfile applied_profile_ = tb::SensorProfile::Normal;  // sensor task only
    FaultCallback fault_cb_ = nullptr;
    void* fault_ctx_ = nullptr;
};
