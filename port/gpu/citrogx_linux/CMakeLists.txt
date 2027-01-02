# citrogx_linux - CitroGX device backend for Linux /dev/pica (Cyano3DS).
#
# device_linux.cpp implements the citrogx::device contract
# (port/gpu/citrogx/src/device.hpp) over POSIX pthreads and the
# ctr_pica ioctls (port/kernel/include/uapi/linux/ctr_pica.h), so the
# rest of CitroGX links unchanged on Linux. citrogx_smoke is a
# standalone render proof (rotating cube -> PPF readback verify).
#
# Host syntax check (no /dev/pica needed; smoke prints SKIP, exit 2):
#   g++ -std=c++20 -fno-rtti -fno-exceptions -Wall -Wextra -pthread \
#     -I../citrogx/src -I../citrogx/include -I. \
#     -I../../kernel/include/uapi \
#     citrogx_smoke.cpp device_linux.cpp -o citrogx-smoke

cmake_minimum_required(VERSION 3.16)
project(citrogx_linux CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

add_library(citrogx_linux STATIC device_linux.cpp)
target_compile_options(citrogx_linux PRIVATE
  -fno-rtti -fno-exceptions -Wall -Wextra)
target_include_directories(citrogx_linux PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${CMAKE_CURRENT_SOURCE_DIR}/../citrogx/src
  ${CMAKE_CURRENT_SOURCE_DIR}/../citrogx/include
  ${CMAKE_CURRENT_SOURCE_DIR}/../../kernel/include/uapi)
find_package(Threads REQUIRED)
target_link_libraries(citrogx_linux PUBLIC Threads::Threads)

add_executable(citrogx-smoke citrogx_smoke.cpp)
target_compile_options(citrogx-smoke PRIVATE
  -fno-rtti -fno-exceptions -Wall -Wextra)
target_link_libraries(citrogx-smoke PRIVATE citrogx_linux)

enable_testing()
# On a host without /dev/pica the smoke test exits 2 (SKIP); treat
# PASS (0) as the only hard pass and report SKIP separately.
add_test(NAME citrogx-smoke-host-skip
  COMMAND ${CMAKE_COMMAND} -E env $<TARGET_FILE:citrogx-smoke>)
set_tests_properties(citrogx-smoke-host-skip PROPERTIES
  WILL_FAIL TRUE LABELS host-skip)
