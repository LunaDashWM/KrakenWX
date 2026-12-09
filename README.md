# KrakenWX

KrakenWX is the display-server library of the [LunaDash](https://github.com/LuYishan-4/LunaDash)
desktop, replacing wlroots. It is built for LunaDash alone: performance first, tearing,
VRR and HDR as first-class output state, OpenGL ES and Vulkan renderers, and a scene with
transforms, layers, snapshots, meshes and shader effects for animations wlroots cannot do.

LunaDash has two sessions, and KrakenWX one library for each:

- **Wayland session** (`KrakenWX::wayland`): LunaDash is the display server, on DRM/KMS.
- **X11 session** (`KrakenWX::x11`): Xorg is the display server and LunaDash its
  compositing window manager.

The design is in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md). So far there are the event
loop, signals and logging; buffers, GBM allocation and sync timelines; the OpenGL ES and
Vulkan renderers with shader effects; the scene (transforms, damage, layers, snapshots,
capture, shadows, borders, backdrop blur, colour, dissolve, meshes); the animation
engine; the Wayland display, surfaces and subsurfaces, xdg-shell,
linux-dmabuf, viewporter, single-pixel buffers, wl_output and xdg-output,
presentation-time, fractional scale, the seat (xkb keyboard, pointer, touch), clipboard, drag and drop, primary
selection and data control, layer-shell, session lock, xdg-decoration,
xdg-activation, relative pointer, pointer constraints and gestures, shortcut
inhibitors, idle notify and inhibit, text input, input method and virtual
keyboard, explicit sync, FIFO, commit timing, alpha modifier, tearing
control, content type, cursor shape, security context,
foreign toplevel list and management, workspaces, screen capture
(ext image copy capture, wlr screencopy), background blur, DRM leases, libinput devices, session, output model, and DRM, headless, nested Wayland and nested X11
platforms; XWayland with its window manager and clipboard bridge; the X
protocol module both sessions share; the X11 session's connection, composited window
management, overlay output and input.

## Building

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build
```

| Option | Default | Effect |
| --- | --- | --- |
| `KRAKENWX_WAYLAND` | `ON` | Build the Wayland session library |
| `KRAKENWX_X11` | `ON` | Build the X11 session library |
| `KRAKENWX_TESTS` | `ON` when top-level | Build the tests |

At least one session must be enabled. Libraries are static unless `BUILD_SHARED_LIBS` is
set.

Dependencies so far: a C++20 compiler, CMake 3.22, pkg-config, libdrm, gbm, pixman, EGL
with GLESv2, Vulkan and shaderc; wayland-server, libseat, libudev, libdisplay-info,
libxcvt, libinput and xkbcommon for the Wayland session (wayland-client for its tests); xcb with the composite,
damage, dri3, present, randr, shape, sync, xfixes, xinput and xkb extensions and
xkbcommon-x11 for the X11 session (Xwayland and xcb-xtest for its tests).

## License

GPL-3.0-only, like LunaDash. See [LICENSE](LICENSE).
