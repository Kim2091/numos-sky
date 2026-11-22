# Copyright 2026 Kim2091 (Sparkles)
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20)
project(numos LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

option(NUMOS_BUILD_TESTS "Build NUMOS tests" ON)
option(NUMOS_BUILD_VULKAN "Build the reference Vulkan backend and the viewer" ON)

# Core library: CPU side only, no third-party dependencies.
add_library(numos STATIC
  src/layout.cpp
  src/log.cpp
  src/settings.cpp
  src/shaders.cpp
  src/celestial.cpp
  src/renderer.cpp
  src/renderer_api.cpp
  src/weather.cpp
  src/seed.cpp
  src/ground_field.cpp
)
target_include_directories(numos
  PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    # Shared C++/Slang headers (numos/lib/*.h, numos/util/*.h).
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
if(MSVC)
  target_compile_options(numos PRIVATE /W4 /permissive-)
  target_compile_definitions(numos PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
  target_compile_options(numos PRIVATE -Wall -Wextra)
endif()

if(NUMOS_BUILD_TESTS)
  enable_testing()
  add_executable(numos_tests tests/main.cpp)
  target_link_libraries(numos_tests PRIVATE numos)
  target_compile_definitions(numos_tests PRIVATE NUMOS_TEST_SPIRV_DIR="${CMAKE_CURRENT_SOURCE_DIR}/build/spirv")
  add_test(NAME numos_tests COMMAND numos_tests)

  # The shader library's math, run on the CPU: slangc compiles the LUT bakes and a test shader to C++.
  # Needs a slangc, found like tools/build_shaders.py finds it; without one the test is left out.
  set(NUMOS_SLANGC "$ENV{NUMOS_SLANGC}" CACHE FILEPATH "slangc for the shader math tests")
  if(NOT NUMOS_SLANGC)
    execute_process(COMMAND git -C ${CMAKE_CURRENT_SOURCE_DIR} config --get numos.slangc
                    OUTPUT_VARIABLE NUMOS_SLANGC_CONFIG OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    if(NUMOS_SLANGC_CONFIG)
      set(NUMOS_SLANGC "${NUMOS_SLANGC_CONFIG}")
    endif()
  endif()
  if(MSVC AND NUMOS_SLANGC AND EXISTS "${NUMOS_SLANGC}")
    add_executable(numos_shader_math tests/shader_math.cpp)
    target_link_libraries(numos_shader_math PRIVATE numos)
    target_include_directories(numos_shader_math PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    set(NUMOS_SHADER_MATH_DIR "${CMAKE_CURRENT_BINARY_DIR}/shader_math")
    target_compile_definitions(numos_shader_math PRIVATE NUMOS_SHADER_MATH_DIR="${NUMOS_SHADER_MATH_DIR}")
    file(GLOB_RECURSE NUMOS_SHADER_MATH_DEPENDS CONFIGURE_DEPENDS
         shaders/numos/*.slangh shaders/numos/*.h)
    file(MAKE_DIRECTORY "${NUMOS_SHADER_MATH_DIR}")
    function(numos_cpu_shader name source)
      set(generated "${NUMOS_SHADER_MATH_DIR}/${name}.cpp")
      add_custom_command(OUTPUT "${generated}"
        COMMAND "${NUMOS_SLANGC}" "${CMAKE_CURRENT_SOURCE_DIR}/${source}" -entry main -stage compute -target cpp
                -line-directive-mode none -matrix-layout-column-major -D__SLANG__ -Wno-30081
                -I "${CMAKE_CURRENT_SOURCE_DIR}/shaders" -o "${generated}"
        DEPENDS ${source} ${NUMOS_SHADER_MATH_DEPENDS}
        VERBATIM)
      add_library(numos_cpu_${name} MODULE "${generated}")
      target_compile_options(numos_cpu_${name} PRIVATE /w)
      set_target_properties(numos_cpu_${name} PROPERTIES LIBRARY_OUTPUT_DIRECTORY "${NUMOS_SHADER_MATH_DIR}")
      add_dependencies(numos_shader_math numos_cpu_${name})
    endfunction()
    numos_cpu_shader(transmittance shaders/numos/passes/transmittance_lut.comp.slang)
    numos_cpu_shader(multiscattering shaders/numos/passes/multiscattering_lut.comp.slang)
    numos_cpu_shader(sky_view shaders/numos/passes/sky_view_lut.comp.slang)
    numos_cpu_shader(shader_math tests/shaders/shader_math.comp.slang)
    add_test(NAME numos_shader_math COMMAND numos_shader_math)
  endif()
endif()

if(NUMOS_BUILD_VULKAN)
  find_package(Vulkan REQUIRED)
  add_library(numos_vulkan STATIC backends/vulkan/numos_vulkan.cpp)
  target_include_directories(numos_vulkan PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/backends/vulkan)
  target_link_libraries(numos_vulkan PUBLIC numos Vulkan::Vulkan)

  add_executable(numos_viewer viewer/main.cpp viewer/viewer_shared.cpp)
  target_include_directories(numos_viewer PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/viewer)
  target_link_libraries(numos_viewer PRIVATE numos_vulkan)

  # The interactive viewer (numos_viewer --interactive): a window through GLFW and a settings UI
  # through Dear ImGui, both git submodules under external/. Only the viewer links them.
  set(NUMOS_IMGUI_DIR ${CMAKE_CURRENT_SOURCE_DIR}/external/imgui)
  set(NUMOS_GLFW_DIR ${CMAKE_CURRENT_SOURCE_DIR}/external/glfw)
  if(EXISTS ${NUMOS_IMGUI_DIR}/imgui.cpp AND EXISTS ${NUMOS_GLFW_DIR}/CMakeLists.txt)
    set(NUMOS_VIEWER_UI_DEFAULT ON)
  else()
    set(NUMOS_VIEWER_UI_DEFAULT OFF)
  endif()
  option(NUMOS_BUILD_VIEWER_UI "Build the viewer's interactive window (needs the external/imgui and external/glfw submodules)"
         ${NUMOS_VIEWER_UI_DEFAULT})

  if(NUMOS_BUILD_VIEWER_UI)
    if(NOT EXISTS ${NUMOS_IMGUI_DIR}/imgui.cpp OR NOT EXISTS ${NUMOS_GLFW_DIR}/CMakeLists.txt)
      message(FATAL_ERROR "NUMOS_BUILD_VIEWER_UI needs the submodules: git submodule update --init external/imgui external/glfw")
    endif()
    set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
    set(GLFW_INSTALL OFF CACHE BOOL "" FORCE)
    add_subdirectory(${NUMOS_GLFW_DIR} ${CMAKE_CURRENT_BINARY_DIR}/external/glfw EXCLUDE_FROM_ALL)

    add_library(numos_imgui STATIC
      ${NUMOS_IMGUI_DIR}/imgui.cpp
      ${NUMOS_IMGUI_DIR}/imgui_draw.cpp
      ${NUMOS_IMGUI_DIR}/imgui_tables.cpp
      ${NUMOS_IMGUI_DIR}/imgui_widgets.cpp
      ${NUMOS_IMGUI_DIR}/backends/imgui_impl_glfw.cpp
      ${NUMOS_IMGUI_DIR}/backends/imgui_impl_vulkan.cpp
    )
    target_include_directories(numos_imgui PUBLIC ${NUMOS_IMGUI_DIR} ${NUMOS_IMGUI_DIR}/backends)
    target_link_libraries(numos_imgui PUBLIC glfw Vulkan::Vulkan)

    target_sources(numos_viewer PRIVATE
      viewer/app_main.cpp
      viewer/app_window.cpp
      viewer/app_camera.cpp
      viewer/app_ui.cpp
      viewer/app_settings_ui.cpp
    )
    target_compile_definitions(numos_viewer PRIVATE NUMOS_VIEWER_UI=1)
    target_link_libraries(numos_viewer PRIVATE numos_imgui)
  endif()
endif()
