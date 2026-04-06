#include "oled.hpp"

#include "esp_lcd_panel_ssd1306.h"
#include "esp_lcd_io_i2c.h"
#include "esp_log.h"

namespace {
constexpr const char* TAG = "oled";
}

esp_err_t Oled::init(i2c_master_bus_handle_t bus, uint8_t addr, uint32_t scl_hz, bool rotate180) {
    esp_err_t err = i2c_master_probe(bus, addr, 50);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "no SSD1306 at 0x%02X (%s) - continuing headless", addr, esp_err_to_name(err));
        return err;
    }

    esp_lcd_panel_io_i2c_config_t io_cfg = {};
    io_cfg.dev_addr = addr;
    io_cfg.scl_speed_hz = scl_hz;
    io_cfg.control_phase_bytes = 1;  // SSD1306 datasheet: control byte precedes each transfer
    io_cfg.dc_bit_offset = 6;        // D/C# is bit 6 of the control byte
    io_cfg.lcd_cmd_bits = 8;
    io_cfg.lcd_param_bits = 8;
    io_cfg.transaction_timeout_ms = 100;
    err = esp_lcd_new_panel_io_i2c(bus, &io_cfg, &io_);
    if (err != ESP_OK) return err;

    esp_lcd_panel_ssd1306_config_t ssd_cfg = {};
    ssd_cfg.height = tb::MonoFramebuffer::kHeight;
    ssd_cfg.contrast = 128;
    esp_lcd_panel_dev_config_t panel_cfg = {};
    panel_cfg.bits_per_pixel = 1;
    panel_cfg.reset_gpio_num = GPIO_NUM_NC;
    panel_cfg.vendor_config = &ssd_cfg;
    err = esp_lcd_new_panel_ssd1306(io_, &panel_cfg, &panel_);
    if (err == ESP_OK) err = esp_lcd_panel_reset(panel_);
    if (err == ESP_OK) err = esp_lcd_panel_init(panel_);
    if (err == ESP_OK && rotate180) err = esp_lcd_panel_mirror(panel_, true, true);
    if (err == ESP_OK) err = esp_lcd_panel_disp_on_off(panel_, true);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "panel init failed: %s", esp_err_to_name(err));
        if (panel_ != nullptr) esp_lcd_panel_del(panel_);
        panel_ = nullptr;
        return err;
    }
    ESP_LOGI(TAG, "SSD1306 128x64 at 0x%02X", addr);
    return ESP_OK;
}

esp_err_t Oled::flush(const tb::MonoFramebuffer& fb) {
    if (panel_ == nullptr) return ESP_ERR_INVALID_STATE;
    const esp_err_t err = esp_lcd_panel_draw_bitmap(panel_, 0, 0, tb::MonoFramebuffer::kWidth,
                                                    tb::MonoFramebuffer::kHeight, fb.data());
    if (err != ESP_OK) ++flush_errors_;
    return err;
}
