# Host (macOS/Linux) unit tests for the hardware-independent firmware components.
#   cmake -S tests/host -B build-host && cmake --build build-host && ctest --test-dir build-host
cmake_minimum_required(VERSION 3.16)
project(tb_host_tests CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
add_compile_options(-Wall -Wextra -Wpedantic -Werror -Wconversion -Wno-sign-conversion)

# UBSan always; ASan defaults off on macOS because the Apple ASan runtime crashes at startup on
# some Intel/macOS 26 machines. CI on Linux runs with both.
if(APPLE)
  set(_tb_asan_default OFF)
else()
  set(_tb_asan_default ON)
endif()
option(TB_ASAN "Build with AddressSanitizer" ${_tb_asan_default})
option(TB_UBSAN "Build with UndefinedBehaviorSanitizer" ON)
set(_tb_san "")
if(TB_ASAN)
  list(APPEND _tb_san address)
endif()
if(TB_UBSAN)
  list(APPEND _tb_san undefined)
endif()
if(_tb_san)
  list(JOIN _tb_san "," _tb_san_csv)
  add_compile_options(-fsanitize=${_tb_san_csv} -fno-sanitize-recover=all -fno-omit-frame-pointer)
  add_link_options(-fsanitize=${_tb_san_csv})
endif()

set(TB_ROOT ${CMAKE_CURRENT_LIST_DIR}/../..)
add_subdirectory(${TB_ROOT}/components/tb_protocol ${CMAKE_BINARY_DIR}/tb_protocol)

enable_testing()

add_executable(tb_vectors gen_vectors.cpp)
target_link_libraries(tb_vectors PRIVATE tb_protocol)

add_executable(test_protocol test_protocol.cpp)
target_link_libraries(test_protocol PRIVATE tb_protocol)
target_compile_definitions(test_protocol PRIVATE
  TB_VECTORS_FILE="${TB_ROOT}/components/tb_protocol/test/vectors.txt")
add_test(NAME protocol COMMAND test_protocol)

add_subdirectory(${TB_ROOT}/components/tb_core ${CMAKE_BINARY_DIR}/tb_core)

add_executable(test_link_fsm test_link_fsm.cpp)
target_link_libraries(test_link_fsm PRIVATE tb_core)
add_test(NAME link_fsm COMMAND test_link_fsm)

add_executable(test_core_misc test_core_misc.cpp)
target_link_libraries(test_core_misc PRIVATE tb_core)
add_test(NAME core_misc COMMAND test_core_misc)

add_executable(test_reliability test_reliability.cpp)
target_link_libraries(test_reliability PRIVATE tb_core)
add_test(NAME reliability COMMAND test_reliability)

add_executable(test_gateway_logic test_gateway_logic.cpp)
target_link_libraries(test_gateway_logic PRIVATE tb_core)
add_test(NAME gateway_logic COMMAND test_gateway_logic)
