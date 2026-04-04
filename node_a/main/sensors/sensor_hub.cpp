#include "sensor_hub.hpp"

#include "esp_log.h"

namespace {
constexpr const char* TAG = "hub";
}

bool SensorHub::add(Sensor* s) {
    LockGuard g(mu_);
    if (s == nullptr || count_ >= kMax) return false;
    entries_[count_++].sensor = s;
    return true;
}

void SensorHub::initAll(uint32_t now_ms) {
    for (size_t i = 0; i < count_; ++i) {
        Entry& e = entries_[i];
        const esp_err_t err = e.sensor->init();
        LockGuard g(mu_);
        e.present = err == ESP_OK;
        e.last_init_ms = now_ms;
        if (e.present) {
            ESP_LOGI(TAG, "%s via %s: ok", tb::sensorName(static_cast<uint8_t>(e.sensor->id())), e.sensor->driver());
        } else {
            ESP_LOGW(TAG, "%s via %s: init failed (%s), will retry every %lu ms",
                     tb::sensorName(static_cast<uint8_t>(e.sensor->id())), e.sensor->driver(), esp_err_to_name(err),
                     static_cast<unsigned long>(kRetryInitMs));
        }
    }
}

void SensorHub::sampleAll(uint32_t now_ms) {
    // Profile changes are requested from other tasks but applied here, in the only task that
    // calls Sensor::read(), so the models are never mutated concurrently with a read.
    tb::SensorProfile wanted;
    {
        LockGuard g(mu_);
        wanted = profile_;
    }
    if (wanted != applied_profile_) {
        for (size_t i = 0; i < count_; ++i) entries_[i].sensor->setProfile(wanted);
        applied_profile_ = wanted;
        ESP_LOGI(TAG, "virtual sensor profile -> %s", tb::sensorProfileName(wanted));
    }

    for (size_t i = 0; i < count_; ++i) {
        Entry& e = entries_[i];
        const uint8_t id = static_cast<uint8_t>(e.sensor->id());

        // Hot-plug: retry absent sensors at a slow rate.
        if (!e.present) {
            if (now_ms - e.last_init_ms < kRetryInitMs) continue;
            const bool ok = e.sensor->init() == ESP_OK;
            LockGuard g(mu_);
            e.last_init_ms = now_ms;
            e.present = ok;
            if (ok) ESP_LOGI(TAG, "%s appeared", tb::sensorName(id));
            if (!ok) continue;
        }

        const Reading r = e.sensor->read(now_ms);  // I/O outside the lock

        bool fault_changed = false;
        bool faulted_now = false;
        {
            LockGuard g(mu_);
            ++e.reads;
            if (r.valid) {
                e.last = r;
                e.consecutive_fail = 0;
                if (e.faulted) {
                    e.faulted = false;
                    fault_changed = true;
                }
            } else {
                ++e.failures;
                e.last.valid = false;
                if (++e.consecutive_fail == kFaultAfter && !e.faulted) {
                    e.faulted = true;
                    fault_changed = true;
                }
            }
            faulted_now = e.faulted;
            if (e.ovr_active && e.ovr_until_ms != 0 && static_cast<int32_t>(now_ms - e.ovr_until_ms) >= 0) {
                e.ovr_active = false;
                ESP_LOGI(TAG, "%s injection expired", tb::sensorName(id));
            }
        }
        if (fault_changed) {
            ESP_LOGW(TAG, "%s %s", tb::sensorName(id), faulted_now ? "FAULT (5 consecutive bad reads)" : "recovered");
            if (fault_cb_ != nullptr) fault_cb_(id, faulted_now, fault_ctx_);
        }
    }
}

size_t SensorHub::snapshot(tb::Sample* out, size_t cap) const {
    LockGuard g(mu_);
    size_t n = 0;
    for (size_t i = 0; i < count_ && n < cap; ++i) {
        const Entry& e = entries_[i];
        tb::Sample& s = out[n++];
        s.sensor_id = static_cast<uint8_t>(e.sensor->id());
        s.sflags = 0;
        if (e.sensor->simulated()) s.sflags |= tb::sample_flags::kSimulated;
        if (e.ovr_active) {
            s.sflags |= tb::sample_flags::kValid | tb::sample_flags::kOverridden;
            s.value_milli = e.ovr_value;
        } else {
            if (e.present && e.last.valid) s.sflags |= tb::sample_flags::kValid;
            s.value_milli = e.last.value_milli;
        }
    }
    return n;
}

size_t SensorHub::status(SensorStatus* out, size_t cap) const {
    LockGuard g(mu_);
    size_t n = 0;
    for (size_t i = 0; i < count_ && n < cap; ++i) {
        const Entry& e = entries_[i];
        SensorStatus& s = out[n++];
        s.id = static_cast<uint8_t>(e.sensor->id());
        s.driver = e.sensor->driver();
        s.present = e.present;
        s.simulated = e.sensor->simulated();
        s.overridden = e.ovr_active;
        s.faulted = e.faulted;
        s.last = e.ovr_active ? Reading{true, e.ovr_value} : e.last;
        s.reads = e.reads;
        s.failures = e.failures;
    }
    return n;
}

bool SensorHub::inject(uint8_t sensor_id, int32_t value_milli, uint16_t hold_s, uint32_t now_ms) {
    LockGuard g(mu_);
    for (size_t i = 0; i < count_; ++i) {
        Entry& e = entries_[i];
        if (static_cast<uint8_t>(e.sensor->id()) != sensor_id) continue;
        e.ovr_active = true;
        e.ovr_value = value_milli;
        e.ovr_until_ms = hold_s == 0 ? 0 : now_ms + hold_s * 1000u;
        if (e.ovr_until_ms == 0 && hold_s != 0) e.ovr_until_ms = 1;  // avoid the "forever" sentinel
        ESP_LOGI(TAG, "inject %s = %ld milli for %u s", tb::sensorName(sensor_id), static_cast<long>(value_milli),
                 static_cast<unsigned>(hold_s));
        return true;
    }
    return false;
}

void SensorHub::clearInject(uint8_t sensor_id) {
    LockGuard g(mu_);
    for (size_t i = 0; i < count_; ++i) {
        Entry& e = entries_[i];
        if (sensor_id == 0xFF || static_cast<uint8_t>(e.sensor->id()) == sensor_id) e.ovr_active = false;
    }
}

void SensorHub::setProfile(tb::SensorProfile p) {
    LockGuard g(mu_);
    profile_ = p;  // applied by the sensor task on its next cycle
}
