# port/gpu/CMakeLists.txt - CitroGX PICA200 host stack + GLES1.1 frontend.
#
#   cmake -S port/gpu -B port/gpu/build-host -G Ninja \
#       -DPICASSO_EXECUTABLE=/path/to/picasso
#   cmake --build port/gpu/build-host
#   ctest --test-dir port/gpu/build-host --output-on-failure
#
# Builds:
#   citrogx_host    software PICA200 model (port/gpu/citrogx/host)
#   gles1_pica      GLES1.1 frontend (port/gpu/gles1 + codecs/pvrtc.c)
#   gles1_host_test host_backend (GpuBackend over pica::Gpu) + GLTest cells
#
# picasso (pinned in port/pins.sh) assembles both the CitroGX shaders and
# the gles1 .inc blobs. Pass -DPICASSO_EXECUTABLE=<path>, set DEVKITPRO, or
# -DPICASSO_SRC_DIR=<picasso checkout> to build picasso from source here.
cmake_minimum_required(VERSION 3.21)
project(Cyano3DSGpu LANGUAGES C CXX)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

enable_testing()
find_package(Python3 3.9 REQUIRED COMPONENTS Interpreter)
find_package(Threads REQUIRED)

# ---- picasso -------------------------------------------------------------
set(PICASSO_EXECUTABLE "" CACHE FILEPATH "Path to the picasso shader assembler")
set(PICASSO_SRC_DIR "" CACHE PATH "picasso checkout to build picasso from")
if(NOT PICASSO_EXECUTABLE)
    find_program(PICASSO_EXECUTABLE picasso
        HINTS "$ENV{DEVKITPRO}/tools/bin" "$ENV{HOME}/devkitpro/tools/bin"
              /opt/devkitpro/tools/bin)
endif()
if(PICASSO_SRC_DIR AND NOT PICASSO_EXECUTABLE)
    add_executable(picasso-src
        "${PICASSO_SRC_DIR}/source/picasso_assembler.cpp"
        "${PICASSO_SRC_DIR}/source/picasso_frontend.cpp")
    target_compile_definitions(picasso-src PRIVATE
        PACKAGE_STRING="picasso (Cyano3DS pinned build)")
    set(PICASSO_EXECUTABLE "${CMAKE_BINARY_DIR}/picasso-src")
endif()
set(CITROGX_PICASSO "${PICASSO_EXECUTABLE}" CACHE FILEPATH
    "picasso for citrogx/host (preset so its find_program agrees)")

# ---- gles1 shader blobs (.inc regenerated in place by picasso) ------------
# gles1_emit.cpp does #include "shaders/gles1_fast.inc" (quote form), which
# resolves next to the source file first, so the generated blob must live in
# port/gpu/gles1/shaders/. Regenerate it there at build time (same bytes the
# checked-in copy was made from: picasso .shbin -> C array).
set(GLES1_SHADER_INCS
    "${CMAKE_CURRENT_SOURCE_DIR}/gles1/shaders/gles1_fast.inc"
    "${CMAKE_CURRENT_SOURCE_DIR}/gles1/shaders/gles1_lit.inc")
if(PICASSO_EXECUTABLE)
    file(WRITE "${CMAKE_BINARY_DIR}/shbin_to_inc.py" [=[
import sys
src, dst, sym = sys.argv[1], sys.argv[2], sys.argv[3]
data = open(src, "rb").read()
lines = ["static const unsigned char %s[%d] = {" % (sym, len(data))]
for i in range(0, len(data), 16):
    lines.append(",".join(str(b) for b in data[i:i+16]) + ",")
lines.append("};")
open(dst, "w").write("\n".join(lines) + "\n")
]=])
    foreach(name fast lit)
        add_custom_command(
            OUTPUT "${CMAKE_CURRENT_SOURCE_DIR}/gles1/shaders/gles1_${name}.inc"
            BYPRODUCTS "${CMAKE_BINARY_DIR}/gles1_${name}.shbin"
            COMMAND "${PICASSO_EXECUTABLE}"
                    -o "${CMAKE_BINARY_DIR}/gles1_${name}.shbin"
                    "${CMAKE_CURRENT_SOURCE_DIR}/gles1/shaders/gles1_${name}.v.pica"
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_BINARY_DIR}/shbin_to_inc.py"
                    "${CMAKE_BINARY_DIR}/gles1_${name}.shbin"
                    "${CMAKE_CURRENT_SOURCE_DIR}/gles1/shaders/gles1_${name}.inc"
                    "gles1_${name}_shbin"
            DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/gles1/shaders/gles1_${name}.v.pica"
            COMMENT "picasso gles1_${name}.v.pica -> shaders/gles1_${name}.inc"
            VERBATIM)
    endforeach()
    add_custom_target(gles1_shaders DEPENDS ${GLES1_SHADER_INCS})
endif()

# ---- CitroGX software model (needs picasso; see its CMakeLists) -----------
add_subdirectory(citrogx/host)

# ---- GLES1.1 frontend -----------------------------------------------------
add_library(gles1_pica STATIC
    gles1/gles1_api.cpp
    gles1/gles1_context.cpp
    gles1/gles1_emit.cpp
    gles1/gles1_tex.cpp
    gles1/gles1_tev.cpp
    codecs/pvrtc.c)
target_compile_features(gles1_pica PUBLIC cxx_std_20)
target_include_directories(gles1_pica PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/gles1"
    "${CMAKE_CURRENT_SOURCE_DIR}/citrogx/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/citrogx/include")
target_compile_options(gles1_pica PRIVATE
    -fno-rtti -fno-exceptions -Wall -Wextra -Wno-unused-parameter
    "$<$<COMPILE_LANGUAGE:CXX>:-fno-strict-aliasing>")
if(TARGET gles1_shaders)
    add_dependencies(gles1_pica gles1_shaders)
endif()

# ---- Host test ------------------------------------------------------------
add_executable(gles1_host_test
    tests/gles1_host_test.cpp
    tests/host_backend.cpp)
target_compile_options(gles1_host_test PRIVATE
    -fno-rtti -fno-exceptions -Wall -Wextra -Wno-unused-parameter)
target_link_libraries(gles1_host_test PRIVATE gles1_pica citrogx_host Threads::Threads)
add_test(NAME gles1_host_test COMMAND gles1_host_test)
