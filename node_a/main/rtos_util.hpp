#pragma once
// Small FreeRTOS helpers: a statically-allocated mutex with RAII locking and a monotonic ms clock.

#include <cstdint>

#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

class Mutex {
public:
    Mutex() { h_ = xSemaphoreCreateMutexStatic(&buf_); }
    Mutex(const Mutex&) = delete;
    Mutex& operator=(const Mutex&) = delete;
    void lock() { xSemaphoreTake(h_, portMAX_DELAY); }  // only held for short copies, never across I/O
    void unlock() { xSemaphoreGive(h_); }

private:
    StaticSemaphore_t buf_;
    SemaphoreHandle_t h_;
};

class LockGuard {
public:
    explicit LockGuard(Mutex& m) : m_(m) { m_.lock(); }
    ~LockGuard() { m_.unlock(); }
    LockGuard(const LockGuard&) = delete;
    LockGuard& operator=(const LockGuard&) = delete;

private:
    Mutex& m_;
};

/// Milliseconds since boot. Wraps after ~49.7 days; all consumers use wrap-safe subtraction.
inline uint32_t nowMs() {
    return static_cast<uint32_t>(esp_timer_get_time() / 1000);
}
