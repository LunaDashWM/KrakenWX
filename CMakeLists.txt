cmake_minimum_required(VERSION 3.22)
project(KrakenWX VERSION 0.1.0 LANGUAGES CXX)

option(KRAKENWX_WAYLAND "Build the Wayland session library" ON)
option(KRAKENWX_X11 "Build the X11 session library" ON)
option(KRAKENWX_TESTS "Build the tests" ${PROJECT_IS_TOP_LEVEL})
if(NOT KRAKENWX_WAYLAND AND NOT KRAKENWX_X11)
    message(FATAL_ERROR "Enable KRAKENWX_WAYLAND, KRAKENWX_X11 or both.")
endif()

find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)
pkg_check_modules(KRAKENWX_DRM REQUIRED IMPORTED_TARGET libdrm gbm)

add_library(krakenwx-warnings INTERFACE)
target_compile_options(krakenwx-warnings INTERFACE -Wall -Wextra -Wpedantic)

add_library(krakenwx-common
    src/anim/Spring.cpp
    src/core/EventLoop.cpp
    src/core/Log.cpp
    src/core/LoopTask.cpp
    src/core/StallTrace.cpp
    src/core/UniqueFd.cpp
    src/gfx/Buffer.cpp
    src/gfx/Device.cpp
    src/gfx/Format.cpp
    src/gfx/Swapchain.cpp
    src/gfx/SyncTimeline.cpp)
add_library(KrakenWX::common ALIAS krakenwx-common)
target_include_directories(krakenwx-common PUBLIC
    $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>)
target_compile_features(krakenwx-common PUBLIC cxx_std_20)
target_link_libraries(krakenwx-common
    PUBLIC Threads::Threads
    PRIVATE PkgConfig::KRAKENWX_DRM krakenwx-warnings)

if(KRAKENWX_WAYLAND)
    pkg_check_modules(KRAKENWX_WAYLAND_SERVER REQUIRED IMPORTED_TARGET wayland-server)
    add_library(krakenwx-wayland
        src/wayland/server/Display.cpp)
    add_library(KrakenWX::wayland ALIAS krakenwx-wayland)
    target_link_libraries(krakenwx-wayland
        PUBLIC krakenwx-common PkgConfig::KRAKENWX_WAYLAND_SERVER
        PRIVATE krakenwx-warnings)
endif()

if(KRAKENWX_X11)
    pkg_check_modules(KRAKENWX_XCB REQUIRED IMPORTED_TARGET
        xcb xcb-composite xcb-damage xcb-dri3 xcb-present xcb-randr xcb-shape
        xcb-sync xcb-xfixes xcb-xinput xcb-xkb)
    add_library(krakenwx-x11
        src/x11/connection/Connection.cpp)
    add_library(KrakenWX::x11 ALIAS krakenwx-x11)
    target_link_libraries(krakenwx-x11
        PUBLIC krakenwx-common PkgConfig::KRAKENWX_XCB
        PRIVATE krakenwx-warnings)
endif()

if(KRAKENWX_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
