// Node A (ESP32-C6) sensor node: entry point and task wiring.
#include "app.hpp"
#include "app_config.hpp"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "net/link_task.hpp"
#include "sensors/drivers.hpp"
#include "tb/boot_info.hpp"
#include "tb/crash_report.hpp"
#include "tb/nvs_store.hpp"
#include "tb/task_wdt.hpp"

namespace
{
constexpr const char* TAG = "node_a";
App g_app;
i2c_master_bus_handle_t g_i2c = nullptr;

esp_err_t initI2c()
{
    i2c_master_bus_config_t bus = {};
    bus.i2c_port = -1;  // auto-select
    bus.sda_io_num = static_cast<gpio_num_t>(cfg::kI2cSda);
    bus.scl_io_num = static_cast<gpio_num_t>(cfg::kI2cScl);
    bus.clk_source = I2C_CLK_SRC_DEFAULT;
    bus.glitch_ignore_cnt = 7;
    bus.flags.enable_internal_pullup = 1;
    return i2c_new_master_bus(&bus, &g_i2c);
}

void addSensors()
{
    SensorHub& hub = g_app.sensors;
    // Sensors live for the whole program; plain `new` once at boot, never freed.
#if CONFIG_SOC_TEMP_SENSOR_SUPPORTED
    hub.add(new ChipTempSensor());
#endif
    hub.add(new AdcVoltageSensor(cfg::kAdcGpio, cfg::kAdcOversample));
#if CONFIG_TB_LIGHT_LDR
    hub.add(new LdrLightSensor(CONFIG_TB_LDR_GPIO, CONFIG_TB_LDR_FIXED_OHM, cfg::kAdcOversample));
#elif CONFIG_TB_LIGHT_BH1750
    hub.add(new Bh1750Sensor(g_i2c, CONFIG_TB_BH1750_ADDR));
#else
    hub.add(new VirtualLightSensor(esp_random(), cfg::kVirtualDayMs));
#endif
#if CONFIG_TB_IR_GPIO_MODULE
    hub.add(new IrGpioSensor(CONFIG_TB_IR_GPIO, CONFIG_TB_IR_ACTIVE_LOW));
#else
    hub.add(new VirtualIrSensor(esp_random()));
#endif
    hub.onFault([](uint8_t id, bool faulted, void*) { linkPostSensorFault(id, faulted); }, nullptr);
    hub.initAll(nowMs());
}

void sensorTask(void*)
{
    tb::TaskWdt wdt;
    TickType_t last_wake = xTaskGetTickCount();
    while (true) {
        wdt.feed();
        g_app.sensors.sampleAll(nowMs());
        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(cfg::kSamplePeriodMs));
    }
}

}  // namespace

App& app()
{
    return g_app;
}

void refreshLed()
{
    const NodeSnapshot s = g_app.state.get();
    g_app.led.setPattern(tb::patternForMode(s.led_mode, s.state));
}

void publishTransition(const tb::LinkTransition& t, uint32_t now_ms)
{
    ESP_LOGI(TAG, "STATE %s -> %s (%s)", tb::linkStateName(t.from), tb::linkStateName(t.to),
             tb::linkEventName(t.cause));
    g_app.state.update([&](NodeSnapshot& s) {
        s.state = t.to;
        s.state_since_ms = now_ms;
        ++s.transitions;
    });
    refreshLed();
}

void startSensorTask()
{
    xTaskCreate(sensorTask, "sensor", 4096, nullptr, 5, nullptr);
}

extern "C" void app_main(void)
{
    ESP_LOGI(TAG, "EspTelemetryBridge Node A fw %u.%u, node id 0x%02X", cfg::kFwMajor, cfg::kFwMinor, cfg::kNodeId);
    ESP_ERROR_CHECK(tb::NvsStore::initFlash());
    tb::recordBoot();
    tb::checkCrash();  // logs the previous crash, if a core dump is stored

    if (g_app.led.init(cfg::kLedGpio, cfg::kLedActiveLow) != ESP_OK) ESP_LOGE(TAG, "LED init failed");
    refreshLed();

    if (initI2c() == ESP_OK) {
        g_app.oled.init(g_i2c, cfg::kOledAddr, cfg::kI2cHz, cfg::kOledRotate);
    } else {
        ESP_LOGE(TAG, "I2C bus init failed: display and I2C sensors unavailable");
    }
    g_app.button.init(cfg::kButtonGpio);
    addSensors();

    startSensorTask();
    startUiTask();
#if CONFIG_TB_DEMO_MODE
    startDemoTask();
#else
    startLinkTask();
#endif
    ESP_LOGI(TAG, "init done, free heap %lu", static_cast<unsigned long>(esp_get_free_heap_size()));
}
