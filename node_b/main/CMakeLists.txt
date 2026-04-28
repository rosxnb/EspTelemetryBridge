idf_component_register(
  SRCS "app_main.cpp" "gateway.cpp" "serial_link.cpp"
  INCLUDE_DIRS "."
  PRIV_REQUIRES tb_protocol tb_core tb_platform esp_driver_uart esp_timer esp_wifi)
target_compile_options(${COMPONENT_LIB} PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-std=gnu++17>)
