# Tests never reach the live session: no display variables, a private runtime dir.
set(KRAKENWX_TEST_ENVIRONMENT
    "DISPLAY=unset:" "WAYLAND_DISPLAY=unset:" "WAYLAND_SOCKET=unset:"
    "XDG_RUNTIME_DIR=set:${CMAKE_CURRENT_BINARY_DIR}/runtime"
    "LSAN_OPTIONS=set:suppressions=${CMAKE_CURRENT_SOURCE_DIR}/lsan.supp:print_suppressions=0")
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/runtime")

function(krakenwx_test name)
    add_executable(${name} ${name}.cpp)
    target_link_libraries(${name} PRIVATE ${ARGN} krakenwx-warnings)
    add_test(NAME ${name} COMMAND ${name})
    set_tests_properties(${name} PROPERTIES
        ENVIRONMENT_MODIFICATION "${KRAKENWX_TEST_ENVIRONMENT}")
endfunction()

krakenwx_test(CoreTest KrakenWX::common)
krakenwx_test(AnimTest KrakenWX::common)
krakenwx_test(GfxTest KrakenWX::common PkgConfig::KRAKENWX_DRM)
krakenwx_test(RenderTest KrakenWX::common PkgConfig::KRAKENWX_DRM)
krakenwx_test(SceneTest KrakenWX::common PkgConfig::KRAKENWX_DRM)

if(KRAKENWX_WAYLAND)
    pkg_check_modules(KRAKENWX_WAYLAND_CLIENT REQUIRED IMPORTED_TARGET wayland-client)
    krakenwx_test(WaylandDisplayTest KrakenWX::wayland PkgConfig::KRAKENWX_WAYLAND_CLIENT)
    krakenwx_test(WaylandOutputTest KrakenWX::wayland PkgConfig::KRAKENWX_DRM)
    krakenwx_test(DrmProbeTest KrakenWX::wayland PkgConfig::KRAKENWX_DRM)
    krakenwx_test(InputTest KrakenWX::wayland PkgConfig::KRAKENWX_SESSION)
    krakenwx_test(WaylandSurfaceTest KrakenWX::wayland PkgConfig::KRAKENWX_DRM
        PkgConfig::KRAKENWX_WAYLAND_CLIENT)
    krakenwx_test(XdgShellTest KrakenWX::wayland PkgConfig::KRAKENWX_DRM
        PkgConfig::KRAKENWX_WAYLAND_CLIENT)
    krakenwx_test(WaylandProtocolsTest KrakenWX::wayland PkgConfig::KRAKENWX_DRM
        PkgConfig::KRAKENWX_WAYLAND_CLIENT)
    krakenwx_test(WaylandOutputGlobalTest KrakenWX::wayland PkgConfig::KRAKENWX_DRM
        PkgConfig::KRAKENWX_WAYLAND_CLIENT)
    krakenwx_test(SeatTest KrakenWX::wayland PkgConfig::KRAKENWX_DRM
        PkgConfig::KRAKENWX_WAYLAND_CLIENT PkgConfig::KRAKENWX_XKB)
    krakenwx_test(DataDeviceTest KrakenWX::wayland PkgConfig::KRAKENWX_DRM
        PkgConfig::KRAKENWX_WAYLAND_CLIENT)
    krakenwx_test(ShellProtocolsTest KrakenWX::wayland PkgConfig::KRAKENWX_DRM
        PkgConfig::KRAKENWX_WAYLAND_CLIENT)
    krakenwx_test(InputProtocolsTest KrakenWX::wayland PkgConfig::KRAKENWX_DRM
        PkgConfig::KRAKENWX_WAYLAND_CLIENT)
    krakenwx_test(TextInputTest KrakenWX::wayland PkgConfig::KRAKENWX_DRM
        PkgConfig::KRAKENWX_WAYLAND_CLIENT)
    krakenwx_test(SurfaceSyncTest KrakenWX::wayland PkgConfig::KRAKENWX_DRM
        PkgConfig::KRAKENWX_WAYLAND_CLIENT)
    krakenwx_test(DesktopProtocolsTest KrakenWX::wayland PkgConfig::KRAKENWX_DRM
        PkgConfig::KRAKENWX_WAYLAND_CLIENT)
    krakenwx_test(ImageCaptureTest KrakenWX::wayland PkgConfig::KRAKENWX_DRM
        PkgConfig::KRAKENWX_WAYLAND_CLIENT)
    krakenwx_test(DrmLeaseTest KrakenWX::wayland PkgConfig::KRAKENWX_WAYLAND_CLIENT)
    krakenwx_test(NestedWaylandTest KrakenWX::wayland PkgConfig::KRAKENWX_DRM)
    krakenwx_test(SceneOutputTest KrakenWX::wayland PkgConfig::KRAKENWX_DRM)
    krakenwx_test(CursorTest KrakenWX::wayland PkgConfig::KRAKENWX_DRM)
    pkg_check_modules(KRAKENWX_XTEST REQUIRED IMPORTED_TARGET xcb xcb-xtest)
    krakenwx_test(NestedX11Test KrakenWX::wayland PkgConfig::KRAKENWX_DRM
        PkgConfig::KRAKENWX_XTEST)
    krakenwx_test(XWaylandTest KrakenWX::wayland PkgConfig::KRAKENWX_DRM)
endif()

if(KRAKENWX_X11)
    krakenwx_test(X11ConnectionTest KrakenWX::x11)
endif()

# The X11 session runs on a rootful Xwayland in a KrakenWX host.
if(KRAKENWX_X11 AND KRAKENWX_WAYLAND)
    krakenwx_test(X11SessionTest KrakenWX::x11 KrakenWX::wayland PkgConfig::KRAKENWX_DRM
        PkgConfig::KRAKENWX_XTEST PkgConfig::KRAKENWX_XKB)
endif()
