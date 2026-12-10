cmake_minimum_required(VERSION 3.24)
include(${CMAKE_CURRENT_SOURCE_DIR}/branding.cmake) # the product's name: change it there
# The Mac: macOS 13 and newer (Qt 6.10's floor; Qt says not to go lower),
# Apple Silicon unless the preset says Intel (mac-intel-release: x86_64, #79).
# Before project() so every target, and vcpkg's, agrees.
if(CMAKE_HOST_APPLE)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "13.0" CACHE STRING "Oldest macOS the app runs on")
    set(CMAKE_OSX_ARCHITECTURES "arm64" CACHE STRING "arm64 (Apple Silicon) or x86_64 (Intel)")
endif()
project(GigChain VERSION ${PRODUCT_VERSION} LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(CompilerHardening)
include(PlatformSources)

find_package(Qt6 6.8 REQUIRED COMPONENTS Core Gui Network Qml Quick QuickControls2 Multimedia Test LinguistTools)
find_package(tl-expected CONFIG REQUIRED)
find_package(RtAudio CONFIG REQUIRED)
find_package(RtMidi CONFIG REQUIRED)
find_package(FluidSynth CONFIG REQUIRED)
# MSVC refuses to link ASan-instrumented objects with uninstrumented ones
# that use the same STL containers, so third-party code built here (the VST3
# SDK) is instrumented too.
if(GIGCHAIN_ASAN AND MSVC)
    add_compile_options(/fsanitize=address)
    add_link_options(/INCREMENTAL:NO)
endif()
include(Vst3Sdk)
qt_standard_project_setup(REQUIRES 6.8)
# Every program in the build folder itself, on every system (Qt does this on
# Windows): the app finds its plugin scanner next to it, as when installed.
if(NOT CMAKE_RUNTIME_OUTPUT_DIRECTORY)
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
endif()

include(PianoSamples)
enable_testing()

# The live test control (docs/testing/live-test-control.md): drives the running
# app from a terminal. Only the dev presets switch it on; a release, an
# installer or CI's packages never contain it (tools/package.ps1 checks).
option(GIGCHAIN_DEV_CONTROL "Build the live test control (developer builds only, never a release)" OFF)
if(GIGCHAIN_DEV_CONTROL)
    message(STATUS "Live test control: ON (a developer build, never to be released)")
    add_compile_definitions(GIGCHAIN_DEV_CONTROL=1)
endif()

add_subdirectory(src/core)
add_subdirectory(src/platform)
add_subdirectory(src/engine)
add_subdirectory(src/scanner)
add_subdirectory(src/mcp)
add_subdirectory(src/ui)
if(GIGCHAIN_DEV_CONTROL)
    add_subdirectory(src/devcontrol)
endif()
add_subdirectory(src/app)
add_subdirectory(tests)
if(GIGCHAIN_FUZZ)
    add_subdirectory(tests/fuzz)
endif()

# Throwaway experiments (engine spike). Off by default; use the "spike" preset.
option(GIGCHAIN_BUILD_SPIKES "Build throwaway spike programs" OFF)
if(GIGCHAIN_BUILD_SPIKES)
    add_subdirectory(spikes/engine_spike)
endif()
