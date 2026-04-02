#include "tb/boot_info.hpp"

#include "esp_log.h"
#include "tb/nvs_store.hpp"

namespace tb {
namespace {
constexpr const char* TAG = "boot";
BootInfo g_info;
}  // namespace

const char* resetReasonName(esp_reset_reason_t r) {
    switch (r) {
        case ESP_RST_UNKNOWN: return "unknown";
        case ESP_RST_POWERON: return "power_on";
        case ESP_RST_EXT: return "external";
        case ESP_RST_SW: return "software";
        case ESP_RST_PANIC: return "panic";
        case ESP_RST_INT_WDT: return "int_wdt";
        case ESP_RST_TASK_WDT: return "task_wdt";
        case ESP_RST_WDT: return "other_wdt";
        case ESP_RST_DEEPSLEEP: return "deep_sleep";
        case ESP_RST_BROWNOUT: return "brownout";
        case ESP_RST_SDIO: return "sdio";
        case ESP_RST_USB: return "usb";
        case ESP_RST_JTAG: return "jtag";
        case ESP_RST_EFUSE: return "efuse";
        case ESP_RST_PWR_GLITCH: return "power_glitch";
        case ESP_RST_CPU_LOCKUP: return "cpu_lockup";
    }
    return "unknown";
}

bool isAbnormalReset(esp_reset_reason_t r) {
    switch (r) {
        case ESP_RST_PANIC:
        case ESP_RST_INT_WDT:
        case ESP_RST_TASK_WDT:
        case ESP_RST_WDT:
        case ESP_RST_BROWNOUT:
        case ESP_RST_PWR_GLITCH:
        case ESP_RST_CPU_LOCKUP:
            return true;
        default:
            return false;
    }
}

BootInfo recordBoot() {
    NvsStore nvs("boot");
    g_info.reason = esp_reset_reason();
    nvs.getU32("count", g_info.boot_count);
    nvs.getU32("abnormal", g_info.abnormal_count);
    ++g_info.boot_count;
    if (isAbnormalReset(g_info.reason)) ++g_info.abnormal_count;
    nvs.setU32("count", g_info.boot_count);
    nvs.setU32("abnormal", g_info.abnormal_count);

    if (isAbnormalReset(g_info.reason)) {
        ESP_LOGW(TAG, "boot #%lu after ABNORMAL reset: %s (abnormal total %lu)",
                 static_cast<unsigned long>(g_info.boot_count), resetReasonName(g_info.reason),
                 static_cast<unsigned long>(g_info.abnormal_count));
    } else {
        ESP_LOGI(TAG, "boot #%lu, reset reason: %s", static_cast<unsigned long>(g_info.boot_count),
                 resetReasonName(g_info.reason));
    }
    return g_info;
}

const BootInfo& bootInfo() {
    return g_info;
}

}  // namespace tb
