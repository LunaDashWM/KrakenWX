# Libraries: krakenwx-common (everything outside the two session areas), krakenwx-xproto
# (the X protocol client code both sessions share) and one library per session. Each is
# published as a dependency of the same name, for dependency('krakenwx-...') in a parent
# project.

# Vulkan structures are initialized as {sType}, leaving the rest zero.
vulkan_renderer = static_library(
    'krakenwx-vulkan-renderer',
    'render/vulkan/Renderer.cpp',
    shader_sources_header,
    spirv_headers,
    cpp_args: ['-Wno-missing-field-initializers'],
    include_directories: [public_include, private_include],
    dependencies: [threads_dep, pixman_dep, vulkan_dep, libdrm_dep, shaderc_dep],
)

krakenwx_common = static_library(
    'krakenwx-common',
    'anim/Animator.cpp',
    'anim/Config.cpp',
    'anim/Curve.cpp',
    'anim/Spring.cpp',
    'core/EventLoop.cpp',
    'core/Log.cpp',
    'core/LoopTask.cpp',
    'core/Region.cpp',
    'core/StallTrace.cpp',
    'core/UniqueFd.cpp',
    'gfx/Buffer.cpp',
    'gfx/CursorTheme.cpp',
    'gfx/Device.cpp',
    'gfx/Format.cpp',
    'gfx/Swapchain.cpp',
    'gfx/SyncTimeline.cpp',
    'render/Color.cpp',
    'render/gles/Egl.cpp',
    'render/gles/Renderer.cpp',
    'scene/Effects.cpp',
    'scene/Graphics.cpp',
    'scene/Node.cpp',
    'scene/Painter.cpp',
    'scene/Scene.cpp',
    shader_sources_header,
    link_whole: vulkan_renderer,
    include_directories: [public_include, private_include],
    dependencies: [
        threads_dep, pixman_dep, egl_dep, glesv2_dep, vulkan_dep,
        libdrm_dep, gbm_dep, shaderc_dep,
    ],
)
krakenwx_common_dep = declare_dependency(
    link_with: krakenwx_common,
    include_directories: public_include,
    dependencies: [threads_dep, pixman_dep, egl_dep, glesv2_dep, vulkan_dep],
)
meson.override_dependency('krakenwx-common', krakenwx_common_dep)

krakenwx_xproto = static_library(
    'krakenwx-xproto',
    'xproto/Atoms.cpp',
    'xproto/Present.cpp',
    'xproto/Properties.cpp',
    'xproto/Window.cpp',
    'xproto/WindowManager.cpp',
    include_directories: private_include,
    dependencies: [krakenwx_common_dep, xproto_deps],
)
krakenwx_xproto_dep = declare_dependency(
    link_with: krakenwx_xproto,
    dependencies: [krakenwx_common_dep, xproto_deps],
)
meson.override_dependency('krakenwx-xproto', krakenwx_xproto_dep)

if build_wayland
    wayland_server_dep = dependency('wayland-server')
    krakenwx_wayland = static_library(
        'krakenwx-wayland',
        'wayland/input/Input.cpp',
        'wayland/output/Cursor.cpp',
        'wayland/output/Output.cpp',
        'wayland/output/SceneOutput.cpp',
        'wayland/platform/drm/Drm.cpp',
        'wayland/platform/drm/Kms.cpp',
        'wayland/platform/headless/Headless.cpp',
        'wayland/platform/wayland/WaylandPlatform.cpp',
        'wayland/platform/x11/X11Platform.cpp',
        'wayland/seat/CursorShape.cpp',
        'wayland/seat/DataDevice.cpp',
        'wayland/seat/PointerProtocols.cpp',
        'wayland/seat/Seat.cpp',
        'wayland/seat/SelectionProtocols.cpp',
        'wayland/seat/TextInput.cpp',
        'wayland/server/ClientBuffer.cpp',
        'wayland/server/Display.cpp',
        'wayland/server/OutputGlobal.cpp',
        'wayland/server/ShellSurfaceTree.cpp',
        'wayland/server/Surface.cpp',
        'wayland/server/SurfaceTree.cpp',
        'wayland/server/XdgShell.cpp',
        'wayland/server/protocols/BackgroundEffect.cpp',
        'wayland/server/protocols/DrmLease.cpp',
        'wayland/server/protocols/ForeignToplevel.cpp',
        'wayland/server/protocols/FractionalScale.cpp',
        'wayland/server/protocols/Idle.cpp',
        'wayland/server/protocols/ImageCapture.cpp',
        'wayland/server/protocols/LayerShell.cpp',
        'wayland/server/protocols/LinuxDmabuf.cpp',
        'wayland/server/protocols/PresentationTime.cpp',
        'wayland/server/protocols/SecurityContext.cpp',
        'wayland/server/protocols/SessionLock.cpp',
        'wayland/server/protocols/SinglePixelBuffer.cpp',
        'wayland/server/protocols/SurfaceHints.cpp',
        'wayland/server/protocols/SurfaceSync.cpp',
        'wayland/server/protocols/Viewporter.cpp',
        'wayland/server/protocols/Workspace.cpp',
        'wayland/server/protocols/XdgActivation.cpp',
        'wayland/server/protocols/XdgDecoration.cpp',
        'wayland/server/protocols/XdgForeign.cpp',
        'wayland/server/protocols/XdgOutput.cpp',
        'wayland/session/Session.cpp',
        'wayland/xwayland/XWayland.cpp',
        'wayland/xwayland/Xwm.cpp',
        'wayland/xwayland/XwmSelection.cpp',
        protocol_sources,
        include_directories: private_include,
        dependencies: [
            krakenwx_xproto_dep,
            wayland_server_dep,
            libdrm_dep,
            xkbcommon_dep,
            # The nested platforms and XWayland's window manager are clients of X or
            # Wayland servers.
            dependency('wayland-client'),
            dependency('xcb'),
            dependency('xcb-composite'),
            dependency('xcb-dri3'),
            dependency('xcb-present'),
            dependency('xcb-render'),
            dependency('xcb-xfixes'),
            dependency('xcb-xinput'),
            dependency('xcb-xkb'),
            dependency('xkbcommon-x11'),
            dependency('libseat'),
            dependency('libudev'),
            dependency('libdisplay-info'),
            dependency('libxcvt'),
            dependency('libinput'),
        ],
    )
    krakenwx_wayland_dep = declare_dependency(
        link_with: krakenwx_wayland,
        dependencies: [krakenwx_xproto_dep, wayland_server_dep],
    )
    meson.override_dependency('krakenwx-wayland', krakenwx_wayland_dep)
endif

if build_x11
    xcb_deps = []
    foreach name : [
        'xcb', 'xcb-composite', 'xcb-damage', 'xcb-dri3', 'xcb-present', 'xcb-randr',
        'xcb-shape', 'xcb-sync', 'xcb-xfixes', 'xcb-xinput', 'xcb-xkb', 'xkbcommon',
        'xkbcommon-x11',
    ]
        xcb_deps += dependency(name)
    endforeach
    krakenwx_x11 = static_library(
        'krakenwx-x11',
        'x11/connection/Connection.cpp',
        'x11/input/Input.cpp',
        'x11/output/Output.cpp',
        'x11/wm/WindowManager.cpp',
        include_directories: private_include,
        dependencies: [krakenwx_xproto_dep, xcb_deps],
    )
    krakenwx_x11_dep = declare_dependency(
        link_with: krakenwx_x11,
        dependencies: [krakenwx_xproto_dep, xcb_deps],
    )
    meson.override_dependency('krakenwx-x11', krakenwx_x11_dep)
endif
