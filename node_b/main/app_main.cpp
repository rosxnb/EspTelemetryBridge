// Node B (ESP32) gateway: Wi-Fi/UDP <-> USB-serial bridge with fault injection.
#include "app_config.hpp"
#include "esp_log.h"
#include "gateway.hpp"
#include "serial_link.hpp"
#include "tb/boot_info.hpp"
#include "tb/nvs_store.hpp"

extern "C" void app_main(void)
{
    // Serial first: from here on every log line is wrapped as JSON for the host.
    ESP_ERROR_CHECK(SerialLink::instance().init(cfg::kBaud));
    ESP_ERROR_CHECK(tb::NvsStore::initFlash());
    tb::recordBoot();
    startGateway();
    SerialLink::instance().startRx(gatewayPostLine, nullptr);
    ESP_LOGI("node_b", "gateway fw %u.%u ready on UDP :%u", cfg::kFwMajor, cfg::kFwMinor, cfg::kPort);
}
