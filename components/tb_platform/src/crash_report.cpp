#include "tb/crash_report.hpp"

#include <cstdio>

#include "esp_log.h"
#include "sdkconfig.h"

#if CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH && CONFIG_ESP_COREDUMP_DATA_FORMAT_ELF
#include "esp_core_dump.h"
#define TB_HAVE_COREDUMP 1
#endif

namespace tb
{

namespace
{
constexpr const char* TAG = "crash";
CrashSummary g_crash;
bool g_checked = false;
}  // namespace

const CrashSummary& checkCrash()
{
    if (g_checked) return g_crash;
    g_checked = true;
#ifdef TB_HAVE_COREDUMP
    if (esp_core_dump_image_check() != ESP_OK) return g_crash;  // no (valid) image
    // ~1 KB struct: static rather than on the caller's stack.
    static esp_core_dump_summary_t s;
    if (esp_core_dump_get_summary(&s) != ESP_OK) return g_crash;
    g_crash.present = true;
    std::snprintf(g_crash.task, sizeof g_crash.task, "%s", s.exc_task);
    g_crash.pc = s.exc_pc;
    if (esp_core_dump_get_panic_reason(g_crash.reason, sizeof g_crash.reason) != ESP_OK) g_crash.reason[0] = '\0';
    ESP_LOGW(TAG, "core dump from previous run: task '%s' pc 0x%08lx %s", g_crash.task,
             static_cast<unsigned long>(g_crash.pc), g_crash.reason);
#endif
    return g_crash;
}

}  // namespace tb
