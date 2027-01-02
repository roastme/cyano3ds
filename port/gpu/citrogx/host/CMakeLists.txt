# Build the engine for a computer. The software PICA200 takes the place of the console.
#   cmake -S host -B build/host -G Ninja && cmake --build build/host
#   build/host/cube 3 cube.png 3
#   build/host/effects 6 room.png 2 R     Press R in the first step.
cmake_minimum_required(VERSION 3.21)
project(CitroGXHost LANGUAGES C CXX)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif()

# picasso assembles the vertex programs. It comes with the devkitPro tools.
find_program(CITROGX_PICASSO picasso
    HINTS "$ENV{DEVKITPRO}/tools/bin" "$ENV{HOME}/devkitpro/tools/bin" /opt/devkitpro/tools/bin
    REQUIRED)
find_package(Python3 3.9 REQUIRED COMPONENTS Interpreter)
find_package(Threads REQUIRED)

get_filename_component(root "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
set(shader_dir "${CMAKE_CURRENT_BINARY_DIR}/shaders")
file(MAKE_DIRECTORY "${shader_dir}")
add_custom_command(
    OUTPUT "${shader_dir}/programs.cpp" "${shader_dir}/scene_paths.inc"
    BYPRODUCTS "${shader_dir}/programs.shbin"
    COMMAND "${CITROGX_PICASSO}" -o "${shader_dir}/programs.shbin"
            src/shaders/scene.v.pica src/shaders/hand.v.pica
    COMMAND "${Python3_EXECUTABLE}" -IB tools/scene_paths.py "${shader_dir}"
    WORKING_DIRECTORY "${root}"
    DEPENDS "${root}/src/shaders/scene.v.pica" "${root}/src/shaders/hand.v.pica"
            "${root}/tools/scene_paths.py" "${root}/tools/pica_shader_paths.py"
    COMMENT "Check and pack the PICA200 vertex programs"
    VERBATIM
)

# Use every engine source except the console device. New files in src/ join the build.
file(GLOB engine CONFIGURE_DEPENDS "${root}/src/*.cpp" "${root}/src/*.c")
list(REMOVE_ITEM engine "${root}/src/device.cpp")
file(GLOB pica CONFIGURE_DEPENDS pica*.cpp)
add_library(citrogx_host STATIC
    ${engine}
    ${pica}
    3ds.cpp
    device.cpp
    picture.cpp
    shader.cpp
    "${shader_dir}/programs.cpp"
    "${shader_dir}/scene_paths.inc"
)
target_compile_features(citrogx_host PUBLIC cxx_std_20)
target_include_directories(citrogx_host
    PUBLIC . "${root}/include" PRIVATE "${root}/src" "${shader_dir}")
target_compile_options(citrogx_host PRIVATE -Wall -Wextra
    "$<$<COMPILE_LANGUAGE:CXX>:-fno-strict-aliasing>")
target_link_libraries(citrogx_host PUBLIC Threads::Threads)

# The larger examples share shapes, textures and scenes.
file(GLOB scenes CONFIGURE_DEPENDS "${root}/examples/scenes/*.cpp")
add_library(citrogx_scenes STATIC ${scenes})
target_link_libraries(citrogx_scenes PUBLIC citrogx_host)
target_compile_options(citrogx_scenes PRIVATE -Wall -Wextra)

# Each example keeps its own main(). run.cpp calls it and saves the last picture.
foreach(example IN ITEMS triangle cube materials effects)
    set(source "${root}/examples/${example}/main.cpp")
    set_source_files_properties("${source}" PROPERTIES COMPILE_DEFINITIONS main=example)
    add_executable(${example} run.cpp "${source}")
    target_link_libraries(${example} PRIVATE citrogx_scenes)
endforeach()
