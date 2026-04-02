# tb_platform: thin ESP-IDF glue shared by Node A and Node B.
idf_component_register(
  SRCS src/nvs_store.cpp src/boot_info.cpp
  INCLUDE_DIRS include
  REQUIRES nvs_flash esp_system
  PRIV_REQUIRES log freertos)
target_compile_options(${COMPONENT_LIB} PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-std=gnu++17>)
