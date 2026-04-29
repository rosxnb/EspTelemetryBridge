// M1 demo driver: runs the real tb::LinkFsm with a scripted event sequence so the OLED, LED patterns
// and transition plumbing can be verified on a bare board before any radio code exists.
#include "app.hpp"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "tb/task_wdt.hpp"

#if CONFIG_TB_DEMO_MODE
namespace
{

constexpr const char* TAG = "demo";

struct Step
{
    tb::LinkEvent ev;
    uint16_t delay_ms;
};

// Boot -> provisioning -> connecting (2 failures) -> discovering -> linked -> degraded -> linked
// -> wifi drop -> reconnect -> ... loops forever.
constexpr Step kScript[] = {
    {tb::LinkEvent::CredsMissing, 1500},      {tb::LinkEvent::CredsReceived, 4000},
    {tb::LinkEvent::WifiConnectFailed, 1500}, {tb::LinkEvent::WifiConnectFailed, 1500},
    {tb::LinkEvent::WifiConnected, 2500},     {tb::LinkEvent::PeerFound, 3000},
    {tb::LinkEvent::FrameAcked, 1000},        {tb::LinkEvent::FrameAcked, 1000},
    {tb::LinkEvent::FrameLost, 1000},         {tb::LinkEvent::FrameLost, 1000},
    {tb::LinkEvent::FrameLost, 1000},         {tb::LinkEvent::FrameAcked, 1500},
    {tb::LinkEvent::FrameAcked, 1500},        {tb::LinkEvent::FrameAcked, 1500},
    {tb::LinkEvent::FrameAcked, 4000},        {tb::LinkEvent::WifiDisconnected, 3000},
    {tb::LinkEvent::WifiConnected, 2000},     {tb::LinkEvent::PeerFound, 5000},
};

void demoTask(void*)
{
    tb::TaskWdt wdt;
    tb::LinkFsm fsm;
    uint32_t seq = 0;
    ESP_LOGW(TAG, "DEMO MODE: link state machine driven by a script, no radio");
    while (true) {
        for (const Step& st : kScript) {
            const uint32_t now = nowMs();
            if (auto t = fsm.onEvent(st.ev, now)) publishTransition(*t, now);
            // Fake link counters so the status page has something to show.
            app().state.update([&](NodeSnapshot& s) {
                if (st.ev == tb::LinkEvent::FrameAcked || st.ev == tb::LinkEvent::FrameLost) {
                    ++s.link.tx;
                    s.link.seq = ++seq;
                    if (st.ev == tb::LinkEvent::FrameAcked) ++s.link.acked, s.link.rtt_ms = 12;
                    if (st.ev == tb::LinkEvent::FrameLost) ++s.link.lost, s.link.retx += 3;
                }
            });
            // Sleep in short slices so the watchdog keeps being fed.
            for (uint32_t waited = 0; waited < st.delay_ms; waited += 500) {
                wdt.feed();
                vTaskDelay(pdMS_TO_TICKS(500));
            }
        }
        if (fsm.state() == tb::LinkState::Linked) {
            // Restart the script from Boot by forgetting creds (exercises the global transition).
            const uint32_t now = nowMs();
            if (auto t = fsm.onEvent(tb::LinkEvent::ForgetCreds, now)) publishTransition(*t, now);
            fsm = tb::LinkFsm();
        }
    }
}

}  // namespace

void startDemoTask()
{
    xTaskCreate(demoTask, "demo", 3072, nullptr, 4, nullptr);
}
#else
void startDemoTask() {}
#endif
