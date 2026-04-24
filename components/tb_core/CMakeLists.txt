# tb_core: hardware-independent firmware logic (state machines, reliability, models).
# No ESP-IDF includes allowed here: everything is unit-tested on the host (tests/host).
set(TB_CORE_SRCS
  src/link_fsm.cpp
  src/led_pattern.cpp
  src/mono_framebuffer.cpp
  src/virtual_sensors.cpp
  src/ack_tracker.cpp
  src/fault_injector.cpp
  src/host_command.cpp)

if(ESP_PLATFORM)
  idf_component_register(SRCS ${TB_CORE_SRCS} INCLUDE_DIRS include REQUIRES tb_protocol)
  target_compile_options(${COMPONENT_LIB} PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-std=gnu++17>)
else()
  add_library(tb_core STATIC ${TB_CORE_SRCS})
  target_include_directories(tb_core PUBLIC include)
  target_link_libraries(tb_core PUBLIC tb_protocol)
  target_compile_features(tb_core PUBLIC cxx_std_17)
endif()
