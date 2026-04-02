#pragma once
// Reset-reason and boot-counter bookkeeping. Call recordBoot() once, early in app_main, after NVS init.

#include <cstdint>

#include "esp_system.h"

namespace tb {

struct BootInfo {
    esp_reset_reason_t reason = ESP_RST_UNKNOWN;
    uint32_t boot_count = 0;       // persisted, incremented every boot
    uint32_t abnormal_count = 0;   // persisted: panics, watchdogs, brownouts
};

/// Reads esp_reset_reason(), bumps the counters in NVS namespace "boot", logs a summary.
BootInfo recordBoot();
const BootInfo& bootInfo();

const char* resetReasonName(esp_reset_reason_t r);
/// Panic, any watchdog, brownout, CPU lockup: worth flagging to the host.
bool isAbnormalReset(esp_reset_reason_t r);

}  // namespace tb
