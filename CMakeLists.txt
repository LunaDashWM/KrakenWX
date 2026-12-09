cmake_minimum_required(VERSION 3.22)
project(KrakenWX VERSION 0.1.0 LANGUAGES C CXX)

option(KRAKENWX_WAYLAND "Build the Wayland session library" ON)
option(KRAKENWX_X11 "Build the X11 session library" ON)
option(KRAKENWX_TESTS "Build the tests" ${PROJECT_IS_TOP_LEVEL})
if(NOT KRAKENWX_WAYLAND AND NOT KRAKENWX_X11)
    message(FATAL_ERROR "Enable KRAKENWX_WAYLAND, KRAKENWX_X11 or both.")
endif()

find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)
pkg_check_modules(KRAKENWX_DRM REQUIRED IMPORTED_TARGET libdrm gbm)
pkg_check_modules(KRAKENWX_PIXMAN REQUIRED IMPORTED_TARGET pixman-1)
pkg_check_modules(KRAKENWX_GLES REQUIRED IMPORTED_TARGET egl glesv2)
pkg_check_modules(KRAKENWX_VULKAN REQUIRED IMPORTED_TARGET vulkan)
pkg_check_modules(KRAKENWX_SHADERC REQUIRED IMPORTED_TARGET shaderc)

set(KRAKENWX_SHADERS
    ${PROJECT_SOURCE_DIR}/src/render/shaders/Prelude.glsl
    ${PROJECT_SOURCE_DIR}/src/render/shaders/QuadParams.glsl
    ${PROJECT_SOURCE_DIR}/src/render/shaders/Coverage.glsl
    ${PROJECT_SOURCE_DIR}/src/render/shaders/Quad.vert
    ${PROJECT_SOURCE_DIR}/src/render/shaders/Texture.frag
    ${PROJECT_SOURCE_DIR}/src/render/shaders/Rect.frag
    ${PROJECT_SOURCE_DIR}/src/render/shaders/Fullscreen.vert
    ${PROJECT_SOURCE_DIR}/src/render/shaders/Encode.frag
    ${PROJECT_SOURCE_DIR}/src/render/shaders/Effect.glsl
    ${PROJECT_SOURCE_DIR}/src/render/shaders/EffectMain.glsl
    ${PROJECT_SOURCE_DIR}/src/render/shaders/effects/Backdrop.glsl
    ${PROJECT_SOURCE_DIR}/src/render/shaders/effects/Border.glsl
    ${PROJECT_SOURCE_DIR}/src/render/shaders/effects/ColorMatrix.glsl
    ${PROJECT_SOURCE_DIR}/src/render/shaders/effects/Dissolve.glsl
    ${PROJECT_SOURCE_DIR}/src/render/shaders/effects/KawaseDown.glsl
    ${PROJECT_SOURCE_DIR}/src/render/shaders/effects/KawaseUp.glsl
    ${PROJECT_SOURCE_DIR}/src/render/shaders/effects/Shadow.glsl)
set(KRAKENWX_GENERATED ${PROJECT_BINARY_DIR}/generated)

# SPIR-V for the Vulkan renderer: name, stage, sources.
find_program(KRAKENWX_GLSLC glslc REQUIRED)
set(KRAKENWX_SHADER_DIR ${PROJECT_SOURCE_DIR}/src/render/shaders)
set(KRAKENWX_SPIRV)
function(krakenwx_spirv name stage)
    list(TRANSFORM ARGN PREPEND ${KRAKENWX_SHADER_DIR}/)
    set(output ${KRAKENWX_GENERATED}/spirv/${name}.inc)
    add_custom_command(
        OUTPUT ${output}
        COMMAND ${CMAKE_COMMAND} -DGLSLC=${KRAKENWX_GLSLC} -DSTAGE=${stage}
                -DOUTPUT=${output} "-DSOURCES=${KRAKENWX_SHADER_DIR}/Prelude.glsl;${ARGN}"
                -P ${PROJECT_SOURCE_DIR}/cmake/CompileShader.cmake
        DEPENDS ${KRAKENWX_SHADER_DIR}/Prelude.glsl ${ARGN}
                ${PROJECT_SOURCE_DIR}/cmake/CompileShader.cmake
        COMMENT "Compiling ${name} to SPIR-V"
        VERBATIM)
    set(KRAKENWX_SPIRV ${KRAKENWX_SPIRV} ${output} PARENT_SCOPE)
endfunction()
krakenwx_spirv(QuadVert vert QuadParams.glsl Quad.vert)
krakenwx_spirv(TextureFrag frag QuadParams.glsl Coverage.glsl Texture.frag)
krakenwx_spirv(RectFrag frag QuadParams.glsl Coverage.glsl Rect.frag)
krakenwx_spirv(FullscreenVert vert Fullscreen.vert)
krakenwx_spirv(EncodeFrag frag Encode.frag)
add_custom_command(
    OUTPUT ${KRAKENWX_GENERATED}/ShaderSources.hpp
    COMMAND ${CMAKE_COMMAND} -DOUTPUT=${KRAKENWX_GENERATED}/ShaderSources.hpp
            "-DSOURCES=${KRAKENWX_SHADERS}"
            -P ${PROJECT_SOURCE_DIR}/cmake/EmbedShaders.cmake
    DEPENDS ${KRAKENWX_SHADERS} ${PROJECT_SOURCE_DIR}/cmake/EmbedShaders.cmake
    COMMENT "Embedding shader sources"
    VERBATIM)

add_library(krakenwx-warnings INTERFACE)
target_compile_options(krakenwx-warnings INTERFACE -Wall -Wextra -Wpedantic)

add_library(krakenwx-common
    src/anim/Animator.cpp
    src/anim/Config.cpp
    src/anim/Curve.cpp
    src/anim/Spring.cpp
    src/core/EventLoop.cpp
    src/core/Log.cpp
    src/core/LoopTask.cpp
    src/core/Region.cpp
    src/core/StallTrace.cpp
    src/core/UniqueFd.cpp
    src/gfx/Buffer.cpp
    src/gfx/Device.cpp
    src/gfx/CursorTheme.cpp
    src/gfx/Format.cpp
    src/gfx/Swapchain.cpp
    src/gfx/SyncTimeline.cpp
    src/render/Color.cpp
    src/render/gles/Egl.cpp
    src/render/gles/Renderer.cpp
    src/render/vulkan/Renderer.cpp
    src/scene/Effects.cpp
    src/scene/Graphics.cpp
    src/scene/Node.cpp
    src/scene/Painter.cpp
    src/scene/Scene.cpp
    ${KRAKENWX_GENERATED}/ShaderSources.hpp
    ${KRAKENWX_SPIRV})
add_library(KrakenWX::common ALIAS krakenwx-common)
# Vulkan structures are initialized as {sType}, leaving the rest zero.
set_source_files_properties(src/render/vulkan/Renderer.cpp PROPERTIES
    COMPILE_OPTIONS -Wno-missing-field-initializers)
target_include_directories(krakenwx-common
    PUBLIC $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
    PRIVATE ${KRAKENWX_GENERATED} ${PROJECT_SOURCE_DIR}/src)
target_compile_features(krakenwx-common PUBLIC cxx_std_20)
target_link_libraries(krakenwx-common
    PUBLIC Threads::Threads PkgConfig::KRAKENWX_PIXMAN PkgConfig::KRAKENWX_GLES
           PkgConfig::KRAKENWX_VULKAN
    PRIVATE PkgConfig::KRAKENWX_DRM PkgConfig::KRAKENWX_SHADERC krakenwx-warnings)

# The X window-management protocol, shared by XWayland and the X11 session.
if(KRAKENWX_WAYLAND OR KRAKENWX_X11)
    pkg_check_modules(KRAKENWX_XPROTO REQUIRED IMPORTED_TARGET xcb xcb-dri3 xcb-present
        xcb-xfixes libdrm)
    add_library(krakenwx-xproto
        src/xproto/Atoms.cpp
        src/xproto/Present.cpp
        src/xproto/Properties.cpp
        src/xproto/Window.cpp
        src/xproto/WindowManager.cpp)
    add_library(KrakenWX::xproto ALIAS krakenwx-xproto)
    target_link_libraries(krakenwx-xproto
        PUBLIC krakenwx-common PkgConfig::KRAKENWX_XPROTO
        PRIVATE krakenwx-warnings)
endif()

if(KRAKENWX_WAYLAND)
    pkg_check_modules(KRAKENWX_WAYLAND_SERVER REQUIRED IMPORTED_TARGET wayland-server)
    # The nested platforms and XWayland's window manager are clients of X or
    # Wayland servers.
    pkg_check_modules(KRAKENWX_CLIENTS REQUIRED IMPORTED_TARGET wayland-client
        xcb xcb-composite xcb-dri3 xcb-present xcb-render xcb-xfixes xcb-xinput
        xcb-xkb xkbcommon-x11)
    pkg_check_modules(KRAKENWX_SESSION REQUIRED IMPORTED_TARGET
            libseat libudev libdisplay-info libxcvt libinput)
    pkg_check_modules(KRAKENWX_XKB REQUIRED IMPORTED_TARGET xkbcommon)
    pkg_get_variable(KRAKENWX_PROTOCOLS_DIR wayland-protocols pkgdatadir)
    find_program(KRAKENWX_WAYLAND_SCANNER wayland-scanner REQUIRED)
    set(KRAKENWX_PROTOCOLS_OUT "${CMAKE_CURRENT_BINARY_DIR}/protocols")
    file(MAKE_DIRECTORY "${KRAKENWX_PROTOCOLS_OUT}")
    # Server and client headers and the interface code of each protocol XML.
    function(krakenwx_protocols target)
        foreach(xml ${ARGN})
            if(NOT IS_ABSOLUTE "${xml}")
                set(xml "${KRAKENWX_PROTOCOLS_DIR}/${xml}")
            endif()
            get_filename_component(name "${xml}" NAME_WE)
            set(out "${KRAKENWX_PROTOCOLS_OUT}/${name}")
            add_custom_command(
                OUTPUT "${out}-protocol.h" "${out}-client-protocol.h" "${out}-protocol.c"
                COMMAND ${KRAKENWX_WAYLAND_SCANNER} server-header "${xml}" "${out}-protocol.h"
                COMMAND ${KRAKENWX_WAYLAND_SCANNER} client-header "${xml}" "${out}-client-protocol.h"
                COMMAND ${KRAKENWX_WAYLAND_SCANNER} private-code "${xml}" "${out}-protocol.c"
                DEPENDS "${xml}" VERBATIM)
            target_sources(${target} PRIVATE "${out}-protocol.c" "${out}-protocol.h"
                "${out}-client-protocol.h")
        endforeach()
        target_include_directories(${target} PUBLIC "${KRAKENWX_PROTOCOLS_OUT}")
    endfunction()
    add_library(krakenwx-wayland
        src/wayland/platform/drm/Drm.cpp
        src/wayland/platform/drm/Kms.cpp
        src/wayland/platform/headless/Headless.cpp
        src/wayland/platform/wayland/WaylandPlatform.cpp
        src/wayland/platform/x11/X11Platform.cpp
        src/wayland/output/Output.cpp
        src/wayland/output/Cursor.cpp
        src/wayland/output/SceneOutput.cpp
        src/wayland/input/Input.cpp
        src/wayland/seat/CursorShape.cpp
        src/wayland/seat/DataDevice.cpp
        src/wayland/seat/PointerProtocols.cpp
        src/wayland/seat/SelectionProtocols.cpp
        src/wayland/seat/Seat.cpp
        src/wayland/seat/TextInput.cpp
        src/wayland/server/ClientBuffer.cpp
        src/wayland/server/Display.cpp
        src/wayland/server/Surface.cpp
        src/wayland/server/ShellSurfaceTree.cpp
        src/wayland/server/SurfaceTree.cpp
        src/wayland/server/XdgShell.cpp
        src/wayland/server/OutputGlobal.cpp
        src/wayland/server/protocols/BackgroundEffect.cpp
        src/wayland/server/protocols/DrmLease.cpp
        src/wayland/server/protocols/ForeignToplevel.cpp
        src/wayland/server/protocols/FractionalScale.cpp
        src/wayland/server/protocols/Idle.cpp
        src/wayland/server/protocols/ImageCapture.cpp
        src/wayland/server/protocols/LayerShell.cpp
        src/wayland/server/protocols/LinuxDmabuf.cpp
        src/wayland/server/protocols/PresentationTime.cpp
        src/wayland/server/protocols/SessionLock.cpp
        src/wayland/server/protocols/SecurityContext.cpp
        src/wayland/server/protocols/SinglePixelBuffer.cpp
        src/wayland/server/protocols/SurfaceHints.cpp
        src/wayland/server/protocols/SurfaceSync.cpp
        src/wayland/server/protocols/Viewporter.cpp
        src/wayland/server/protocols/Workspace.cpp
        src/wayland/server/protocols/XdgActivation.cpp
        src/wayland/server/protocols/XdgDecoration.cpp
        src/wayland/server/protocols/XdgOutput.cpp
        src/wayland/session/Session.cpp
        src/wayland/xwayland/XWayland.cpp
        src/wayland/xwayland/Xwm.cpp
        src/wayland/xwayland/XwmSelection.cpp)
    add_library(KrakenWX::wayland ALIAS krakenwx-wayland)
    krakenwx_protocols(krakenwx-wayland
        stable/linux-dmabuf/linux-dmabuf-v1.xml
        stable/presentation-time/presentation-time.xml
        stable/viewporter/viewporter.xml
        stable/xdg-shell/xdg-shell.xml
        staging/drm-lease/drm-lease-v1.xml
        staging/ext-background-effect/ext-background-effect-v1.xml
        staging/ext-data-control/ext-data-control-v1.xml
        staging/ext-foreign-toplevel-list/ext-foreign-toplevel-list-v1.xml
        staging/ext-image-capture-source/ext-image-capture-source-v1.xml
        staging/ext-image-copy-capture/ext-image-copy-capture-v1.xml
        staging/ext-idle-notify/ext-idle-notify-v1.xml
        staging/ext-workspace/ext-workspace-v1.xml
        staging/ext-session-lock/ext-session-lock-v1.xml
        staging/fractional-scale/fractional-scale-v1.xml
        staging/single-pixel-buffer/single-pixel-buffer-v1.xml
        staging/xdg-activation/xdg-activation-v1.xml
        staging/xwayland-shell/xwayland-shell-v1.xml
        unstable/idle-inhibit/idle-inhibit-unstable-v1.xml
        unstable/keyboard-shortcuts-inhibit/keyboard-shortcuts-inhibit-unstable-v1.xml
        unstable/pointer-constraints/pointer-constraints-unstable-v1.xml
        unstable/pointer-gestures/pointer-gestures-unstable-v1.xml
        unstable/primary-selection/primary-selection-unstable-v1.xml
        unstable/relative-pointer/relative-pointer-unstable-v1.xml
        unstable/xdg-decoration/xdg-decoration-unstable-v1.xml
        unstable/xdg-output/xdg-output-unstable-v1.xml
        unstable/text-input/text-input-unstable-v3.xml
        staging/alpha-modifier/alpha-modifier-v1.xml
        staging/commit-timing/commit-timing-v1.xml
        stable/tablet/tablet-v2.xml
        staging/cursor-shape/cursor-shape-v1.xml
        staging/content-type/content-type-v1.xml
        staging/security-context/security-context-v1.xml
        staging/fifo/fifo-v1.xml
        staging/linux-drm-syncobj/linux-drm-syncobj-v1.xml
        staging/tearing-control/tearing-control-v1.xml
        ${PROJECT_SOURCE_DIR}/protocols/input-method-unstable-v2.xml
        ${PROJECT_SOURCE_DIR}/protocols/virtual-keyboard-unstable-v1.xml
        ${PROJECT_SOURCE_DIR}/protocols/wlr-foreign-toplevel-management-unstable-v1.xml
        ${PROJECT_SOURCE_DIR}/protocols/wlr-layer-shell-unstable-v1.xml
        ${PROJECT_SOURCE_DIR}/protocols/wlr-screencopy-unstable-v1.xml)
    target_include_directories(krakenwx-wayland PRIVATE src)
    target_link_libraries(krakenwx-wayland
        PUBLIC krakenwx-common krakenwx-xproto PkgConfig::KRAKENWX_WAYLAND_SERVER
        PRIVATE krakenwx-warnings PkgConfig::KRAKENWX_DRM PkgConfig::KRAKENWX_SESSION
        PkgConfig::KRAKENWX_XKB PkgConfig::KRAKENWX_CLIENTS)
endif()

if(KRAKENWX_X11)
    pkg_check_modules(KRAKENWX_XCB REQUIRED IMPORTED_TARGET
        xcb xcb-composite xcb-damage xcb-dri3 xcb-present xcb-randr xcb-shape
        xcb-sync xcb-xfixes xcb-xinput xcb-xkb xkbcommon xkbcommon-x11)
    add_library(krakenwx-x11
        src/x11/connection/Connection.cpp
        src/x11/input/Input.cpp
        src/x11/output/Output.cpp
        src/x11/wm/WindowManager.cpp)
    add_library(KrakenWX::x11 ALIAS krakenwx-x11)
    target_link_libraries(krakenwx-x11
        PUBLIC krakenwx-common krakenwx-xproto PkgConfig::KRAKENWX_XCB
        PRIVATE krakenwx-warnings)
endif()

if(KRAKENWX_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
