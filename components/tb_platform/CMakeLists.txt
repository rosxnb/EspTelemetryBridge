# tb_platform: thin ESP-IDF glue shared by Node A and Node B.
idf_component_register(
  SRCS src/nvs_store.cpp src/boot_info.cpp src/wifi_sta.cpp src/udp_link.cpp src/crash_report.cpp
  INCLUDE_DIRS include
  REQUIRES nvs_flash esp_system esp_wifi esp_netif esp_event esp_timer
  PRIV_REQUIRES log freertos lwip espcoredump)
target_compile_options(${COMPONENT_LIB} PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-std=gnu++17>)
