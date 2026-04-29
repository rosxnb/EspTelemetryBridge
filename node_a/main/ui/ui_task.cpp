// OLED user interface: three pages cycled with a short button press.
//   1 STATUS  - link state, addresses, link quality and counters
//   2 SENSORS - every sensor with source flags (V virtual, I injected, ! invalid/fault)
//   3 SYSTEM  - firmware, reset reason, boot counters, heap, Wi-Fi/BLE
#include <cstdio>

#include "app.hpp"
#include "app_config.hpp"
#include "esp_log.h"
#include "net/link_task.hpp"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "tb/boot_info.hpp"
#include "tb/mono_framebuffer.hpp"
#include "tb/task_wdt.hpp"
#include "tb/virtual_sensors.hpp"

namespace
{

constexpr const char* TAG = "ui";
constexpr int kPages = 3;
constexpr TickType_t kRefresh = pdMS_TO_TICKS(200);

using Line = char[tb::MonoFramebuffer::kCols + 2];

void fmtUptime(char* out, size_t cap, uint32_t ms)
{
    const uint32_t s = ms / 1000;
    std::snprintf(out, cap, "%02lu:%02lu:%02lu", static_cast<unsigned long>(s / 3600),
                  static_cast<unsigned long>((s / 60) % 60), static_cast<unsigned long>(s % 60));
}

// value_milli -> "123.4" with one decimal (handles negatives).
void fmtMilli(char* out, size_t cap, int32_t v)
{
    const bool neg = v < 0;
    const uint32_t a = neg ? static_cast<uint32_t>(-static_cast<int64_t>(v)) : static_cast<uint32_t>(v);
    std::snprintf(out, cap, "%s%lu.%lu", neg ? "-" : "", static_cast<unsigned long>(a / 1000),
                  static_cast<unsigned long>((a % 1000) / 100));
}

void header(tb::MonoFramebuffer& fb, const char* title, int page)
{
    Line l;
    std::snprintf(l, sizeof l, "%-16s %d/%d", title, page + 1, kPages);
    fb.textRow(0, l, true);
}

void drawStatus(tb::MonoFramebuffer& fb, const NodeSnapshot& s, uint32_t now)
{
    Line l;
    char up[12];
    std::snprintf(l, sizeof l, "A:%s", tb::linkStateName(s.state));
    header(fb, l, 0);
    std::snprintf(l, sizeof l, "IP %s", s.ip[0] ? s.ip : "-");
    fb.textRow(1, l);
    std::snprintf(l, sizeof l, "GW %s", s.gw_ip[0] ? s.gw_ip : "-");
    fb.textRow(2, l);
    if (s.link.rtt_ms == 0xFFFF) {
        std::snprintf(l, sizeof l, "RSSI %d RTT -", s.rssi);
    } else {
        std::snprintf(l, sizeof l, "RSSI %d RTT %ums", s.rssi, s.link.rtt_ms);
    }
    fb.textRow(3, l);
    std::snprintf(l, sizeof l, "TX %lu ACK %lu", static_cast<unsigned long>(s.link.tx),
                  static_cast<unsigned long>(s.link.acked));
    fb.textRow(4, l);
    std::snprintf(l, sizeof l, "RETX %lu LOST %lu", static_cast<unsigned long>(s.link.retx),
                  static_cast<unsigned long>(s.link.lost));
    fb.textRow(5, l);
    // ACK ratio bar: quick visual link-quality indicator.
    const uint32_t sent = s.link.tx;
    const uint16_t ratio = sent ? static_cast<uint16_t>(s.link.acked * 1000ull / sent) : 0;
    fb.drawText(1, 48, "Q");
    fb.bar(10, 49, 116, 6, ratio);
    fmtUptime(up, sizeof up, now - s.state_since_ms);
    std::snprintf(l, sizeof l, "in state %s", up);
    fb.textRow(7, l);
}

const char* unitFor(uint8_t id)
{
    switch (static_cast<tb::SensorId>(id)) {
        case tb::SensorId::TempChip: return "C";
        case tb::SensorId::AdcMv: return "mV";
        case tb::SensorId::LightLux: return "lx";
        case tb::SensorId::IrProx: return "";
    }
    return "";
}

char flagFor(const SensorStatus& st)
{
    if (!st.present) return '-';
    if (st.faulted || !st.last.valid) return '!';
    if (st.overridden) return 'I';
    if (st.simulated) return 'V';
    return ' ';
}

void drawSensors(tb::MonoFramebuffer& fb)
{
    header(fb, "SENSORS", 1);
    SensorStatus st[SensorHub::kMax];
    const size_t n = app().sensors.status(st, SensorHub::kMax);
    int row = 1;
    for (size_t i = 0; i < n && row < 6; ++i, ++row) {
        Line l;
        char v[16];
        if (!st[i].present) {
            std::snprintf(v, sizeof v, "absent");
        } else if (st[i].id == static_cast<uint8_t>(tb::SensorId::IrProx)) {
            std::snprintf(v, sizeof v, "%s", st[i].last.value_milli ? "PRESENT" : "clear");
        } else {
            fmtMilli(v, sizeof v, st[i].last.value_milli);
        }
        std::snprintf(l, sizeof l, "%c%-9s %s%s", flagFor(st[i]), tb::sensorName(st[i].id), v,
                      st[i].present ? unitFor(st[i].id) : "");
        fb.textRow(row, l);
    }
    Line l;
    std::snprintf(l, sizeof l, "profile: %s", tb::sensorProfileName(app().sensors.profile()));
    fb.textRow(6, l);
    fb.textRow(7, "V=sim I=inj !=fault");
}

void drawSystem(tb::MonoFramebuffer& fb, const NodeSnapshot& s, uint32_t now)
{
    header(fb, "SYSTEM", 2);
    const tb::BootInfo& b = tb::bootInfo();
    Line l;
    char up[12];
    std::snprintf(l, sizeof l, "fw %u.%u node %02X", cfg::kFwMajor, cfg::kFwMinor, cfg::kNodeId);
    fb.textRow(1, l);
    std::snprintf(l, sizeof l, "rst %s", tb::resetReasonName(b.reason));
    fb.textRow(2, l);
    std::snprintf(l, sizeof l, "boots %lu abn %lu", static_cast<unsigned long>(b.boot_count),
                  static_cast<unsigned long>(b.abnormal_count));
    fb.textRow(3, l);
    std::snprintf(l, sizeof l, "heap %luk min %luk", static_cast<unsigned long>(esp_get_free_heap_size() / 1024),
                  static_cast<unsigned long>(esp_get_minimum_free_heap_size() / 1024));
    fb.textRow(4, l);
    std::snprintf(l, sizeof l, "ssid %s", s.ssid[0] ? s.ssid : "-");
    fb.textRow(5, l);
    std::snprintf(l, sizeof l, "ble %s led %s", s.ble_advertising ? "ADV" : "off",
                  tb::ledPatternName(app().led.pattern()));
    fb.textRow(6, l);
    fmtUptime(up, sizeof up, now);
    std::snprintf(l, sizeof l, "up %s", up);
    fb.textRow(7, l);
}

void uiTask(void*)
{
    tb::TaskWdt wdt;
    tb::MonoFramebuffer fb;
    int page = 0;
    ESP_LOGI(TAG, "started (display %s)", app().oled.ready() ? "present" : "absent");
    while (true) {
        wdt.feed();
        // Waiting on the button queue doubles as the frame-rate limiter: a press redraws immediately.
        const tb::ButtonEvent ev = app().button.wait(kRefresh);
        if (ev == tb::ButtonEvent::ShortPress) page = (page + 1) % kPages;
        if (ev == tb::ButtonEvent::LongPress) {
#if CONFIG_TB_DEMO_MODE
            ESP_LOGI(TAG, "long press ignored in demo mode");
#else
            ESP_LOGW(TAG, "long press: forget Wi-Fi and re-provision");
            linkPostForget();
#endif
        }

        if (!app().oled.ready()) continue;
        const NodeSnapshot s = app().state.get();
        const uint32_t now = nowMs();
        fb.clear();
        switch (page) {
            case 0: drawStatus(fb, s, now); break;
            case 1: drawSensors(fb); break;
            default: drawSystem(fb, s, now); break;
        }
        app().oled.flush(fb);
    }
}

}  // namespace

void startUiTask()
{
    xTaskCreate(uiTask, "ui", 4096, nullptr, 3, nullptr);
}
