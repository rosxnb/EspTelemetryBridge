# tb_protocol: wire format shared by Node A, Node B and the host tests.
# Pure C++17, no ESP-IDF headers, so it builds both as an IDF component and as a plain library.
set(TB_PROTOCOL_SRCS src/crc16.cpp src/protocol.cpp)

if(ESP_PLATFORM)
  idf_component_register(SRCS ${TB_PROTOCOL_SRCS} INCLUDE_DIRS include)
  target_compile_options(${COMPONENT_LIB} PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-std=gnu++17>)
else()
  add_library(tb_protocol STATIC ${TB_PROTOCOL_SRCS})
  target_include_directories(tb_protocol PUBLIC include)
  target_compile_features(tb_protocol PUBLIC cxx_std_17)
endif()
