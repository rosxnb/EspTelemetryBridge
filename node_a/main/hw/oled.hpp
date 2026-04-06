#pragma once
// SSD1306 128x64 over I2C using the ESP-IDF esp_lcd driver. If the panel is absent the object stays
// "not ready" and flush() is a no-op: a missing display must never stop the node.

#include "driver/i2c_master.h"
#include "esp_err.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "tb/mono_framebuffer.hpp"

class Oled {
public:
    esp_err_t init(i2c_master_bus_handle_t bus, uint8_t addr, uint32_t scl_hz, bool rotate180);
    bool ready() const { return panel_ != nullptr; }
    esp_err_t flush(const tb::MonoFramebuffer& fb);
    uint32_t flushErrors() const { return flush_errors_; }

private:
    esp_lcd_panel_io_handle_t io_ = nullptr;
    esp_lcd_panel_handle_t panel_ = nullptr;
    uint32_t flush_errors_ = 0;
};
