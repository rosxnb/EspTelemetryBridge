#pragma once
// RAII subscription of the calling task to the Task Watchdog Timer (TWDT).
// Construct at the top of a task function; call feed() once per loop iteration.

#include "esp_log.h"
#include "esp_task_wdt.h"

namespace tb
{

class TaskWdt
{
public:
    TaskWdt() { ok_ = esp_task_wdt_add(nullptr) == ESP_OK; }
    ~TaskWdt()
    {
        if (ok_) esp_task_wdt_delete(nullptr);
    }
    TaskWdt(const TaskWdt&) = delete;
    TaskWdt& operator=(const TaskWdt&) = delete;

    void feed() const
    {
        if (ok_) esp_task_wdt_reset();
    }
    bool subscribed() const { return ok_; }

private:
    bool ok_ = false;
};

}  // namespace tb
