idf_component_register(
  SRCS
    "app_main.cpp"
    "demo.cpp"
    "hw/button.cpp"
    "hw/oled.cpp"
    "hw/status_led.cpp"
    "net/ble_prov.cpp"
    "net/link_task.cpp"
    "net/udp_link.cpp"
    "sensors/adc_unit.cpp"
    "sensors/drivers.cpp"
    "sensors/sensor_hub.cpp"
    "ui/ui_task.cpp"
  INCLUDE_DIRS "."
  PRIV_REQUIRES
    tb_protocol tb_core tb_platform
    esp_driver_i2c esp_driver_ledc esp_driver_gpio esp_driver_tsens esp_adc esp_lcd esp_timer esp_wifi lwip bt)
target_compile_options(${COMPONENT_LIB} PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-std=gnu++17>)
# Text rows are deliberately clipped to the 21-column display; truncation there is the intent.
set_source_files_properties(ui/ui_task.cpp PROPERTIES COMPILE_OPTIONS "-Wno-format-truncation")
