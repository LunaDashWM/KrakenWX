# KrakenWX architecture

KrakenWX is the display-server library behind the LunaDash desktop. It replaces wlroots.
It is not a general toolkit for many compositors: every module is shaped by what LunaDash
does, and anything LunaDash does not need is left out.

LunaDash ships two sessions, the way KDE Plasma did: a **Wayland session**, where
LunaDash is the display server, and an **X11 session**, where Xorg is the display server
and LunaDash is the compositing window manager. KrakenWX provides one library for each,
built from clearly divided source areas.

## Goals

- **Performance first.** Damage tracking everywhere, direct scanout and overlay planes,
  zero-copy buffer import, explicit sync, no per-frame allocation, one renderer dispatch
  per frame rather than per draw.
- **Modern display features as first-class state:** tearing (async page flips), VRR
  (adaptive sync), HDR (PQ / BT.2020, HDR metadata, colour management), and what a
  renderer needs around them (formats and modifiers, gamma, CTM, presentation timing).
- **X11 and Wayland in divided areas.** Shared code lives outside both. When something
  differs between them, each side gets its own function rather than a forced common API
  with flags and no-ops.
- **Animation and effects as core features,** not workarounds: node transforms with
  perspective, group opacity, snapshots that work for every client, mesh deformation,
  and a shader effect chain per node. See [Animation and effects](#animation-and-effects).
- **Two renderers:** OpenGL ES (3.2 down to 2.0, for old GPUs) and Vulkan, chosen at run
  time.
- **No compatibility shims.** One version of each dependency, no `#if HAS_FEATURE`
  switches inside a library. The only build-time choice is which session libraries to
  build.
- **C++20 API**, matching LunaDash. RAII ownership, typed signals, no C ABI.

## Libraries and build options

| Meson option | Default | Builds |
| --- | --- | --- |
| `wayland` | `true` | `krakenwx-wayland` — the Wayland session |
| `x11` | `true` | `krakenwx-x11` — the X11 session |

At least one must be on. `krakenwx-common` (everything outside the two areas) is always
built and both session libraries link it. LunaDash builds one binary per enabled session
(`lunadash-wayland`, `lunadash-x11`), like `kwin_wayland` and `kwin_x11`. Libraries are
static by default so LunaDash gets full LTO.

## What LunaDash uses from wlroots today

Survey of `src/` on LunaDash `dev` (88 files touch `wlr_`, about 300 distinct symbols):

| Area | wlroots pieces | Notes for KrakenWX |
| --- | --- | --- |
| Scene | `wlr_scene_tree/node/buffer/rect` (~120 tree uses), `for_each_buffer`, `node_at` | Heaviest use. LunaDash builds blur backdrops, rounded-corner clipping, opacity and thumbnails *around* wlroots' scene (`SceneBackdrop.c`, `WindowCorners`, `WindowGlass`). KrakenWX makes these scene features. |
| Renderer | `wlr_renderer`, render pass, `wlr_texture`, gles2 EGL access, Vulkan selection | LunaDash has its own GL layer (`renderer/opengl`). |
| Buffers | `wlr_buffer` impl/lock, dmabuf, `wlr_drm_format_set`, syncobj timelines | Explicit sync is required. |
| Output | `wlr_output`, `wlr_output_state`, modes, custom modes, scale, gamma LUT (night light), `wlr_output_layout`, frame scheduling | Mostly single-output (`primaryOutput`); multi-output stays supported. Night light becomes a colour-pipeline stage so it works with HDR. |
| Seat / input | `wlr_seat`, `wlr_cursor`, `wlr_xcursor_manager`, `wlr_keyboard`, raw libinput config, pointer constraints, relative pointer | Rebuilt around LunaDash's focus and grab model. |
| Text input | text-input-v3, input-method-v2, virtual-keyboard | Kept. |
| Shells | xdg-shell, xdg-decoration, layer-shell, session-lock, xdg-activation | Kept. |
| Desktop protocols | foreign-toplevel (wlr + ext list), ext-workspace, ext-image-capture-source / copy-capture, screencopy, data-device, data-control, idle-notify / inhibit, presentation-time, viewporter, fractional-scale, single-pixel-buffer, cursor-shape, xdg-output, linux-dmabuf, linux-drm-syncobj, ext-background-effect | Kept. New: tearing-control, color-management-v1, content-type, fifo, commit-timing. |
| XWayland | `wlr_xwayland` server and surfaces, icons via xcb-ewmh | Wayland session, using the shared X protocol module. |
| Platforms | `wlr_backend_autocreate` (DRM, nested X11, nested Wayland) | Explicit selection instead of autocreate. |

## Layout

```
KrakenWX/
├── meson.build, meson.options  libraries, dependencies and the session options
├── tools/                     shader build helpers (SPIR-V, embedded GLSL text)
├── protocols/                 protocol XML not shipped in wayland-protocols; wayland-scanner
├── include/krakenwx/          public headers, mirroring src/
├── src/
│   ├── core/                  event loop, signals, logging, stall trace, geometry, loop tasks
│   ├── gfx/                   formats + modifiers, buffers, dmabuf, GBM allocator, sync timelines
│   ├── render/
│   │   ├── gles/              OpenGL ES 2.0–3.2 renderer (EGL)
│   │   ├── vulkan/            Vulkan renderer
│   │   └── shaders/           one shader source for both renderers
│   ├── anim/                  presentation clock, springs, curves, property animations
│   ├── scene/                 scene graph: transforms, layers, snapshots, damage
│   │   └── effects/           built-in effects and custom shader effects
│   ├── xproto/                X protocol client code shared by both sessions (xcb):
│   │                          atoms, ICCCM/EWMH properties, window-manager helpers
│   ├── wayland/               ── Wayland session ──
│   │   ├── session/           libseat seat, device access, VT switching, udev GPU hotplug
│   │   ├── server/            wl_display, clients, wl_surface, subsurfaces
│   │   │   └── protocols/     one file per protocol global
│   │   ├── output/            output state, frame scheduler, present modes, layout
│   │   ├── seat/              wl_seat, focus, grabs, keyboard (xkb), pointer, cursor, touch
│   │   ├── input/             libinput devices and their configuration
│   │   ├── xwayland/          XWayland process and its window manager
│   │   └── platform/
│   │       ├── drm/           KMS atomic, libseat, udev hotplug, EDID, planes
│   │       ├── headless/      offscreen outputs for tests and capture
│   │       ├── wayland/       nested in a Wayland compositor (development)
│   │       └── x11/           nested in an X server (development)
│   └── x11/                   ── X11 session ──
│       ├── connection/        xcb connection, required extensions, event dispatch
│       ├── wm/                window management on xproto, Composite + Damage + DRI3 window content
│       ├── output/            the overlay presented with Present, RandR monitors
│       └── input/             XInput2 raw events, key grabs, XKB, device properties
└── docs/
```

Rules:

- `wayland/` and `x11/` never include each other. Both depend only on shared modules.
- Shared modules never include `wayland/` or `x11/`. The scene sees client content
  through a small surface interface (buffer, damage, input region, frame done) that each
  area implements.
- `xproto/` is shared because XWayland (Wayland session) and the X11 session speak the
  same X window-management protocol. It holds protocol code only, no session logic.
- Output, seat and input are per session: in the Wayland session KrakenWX owns the
  hardware (KMS, libinput); in the X11 session Xorg owns it and KrakenWX talks RandR,
  Present and XInput2. Each side has its own types and functions.

## Rendering features by session

| Feature | Wayland session | X11 session |
| --- | --- | --- |
| Tearing | `DRM_MODE_PAGE_FLIP_ASYNC`, per fullscreen surface via tearing-control | Present `PresentOptionAsync`; fullscreen windows unredirected |
| VRR | Connector `VRR_ENABLED`, engaged for fullscreen content | `_VARIABLE_REFRESH` on the overlay or an unredirected window (driver-dependent) |
| HDR | PQ / BT.2020, `HDR_OUTPUT_METADATA`, `Colorspace`, `max bpc`, color-management-v1 | **Not available.** Xorg has no HDR output path. |
| Gamma / night light | Colour-pipeline stage (CTM, `GAMMA_LUT`) | Colour-pipeline stage in the compositor's shaders |
| Direct scanout | Overlay and primary planes | Unredirection of fullscreen windows |
| Client buffers | dmabuf + linux-drm-syncobj | DRI3 `BuffersFromPixmap` dmabufs, implicit sync |

Session-specific capabilities are functions on that session's output type, for example
`wayland::Output::setPresentMode(Vsync | Async | Adaptive)` and `wayland::Output::setHdr()`,
and `x11::WindowManager::setRedirected(window, false)` and
`x11::Output::setVariableRefresh()`. Neither session has stubs for what it cannot do.

## Modules

### core
`EventLoop` is an epoll loop with fd sources, one-shot timers (timerfd, armed at a
monotonic time or after a delay) and a before-wait hook; its own fd lets another loop
(GLib's) poll it. The Wayland session plugs `wl_event_loop`'s fd into it; the X11 session
plugs in the xcb fd.
`Signal<Args...>` replaces `wl_signal`/`wl_listener` in the public API: typed, RAII
disconnect, safe against disconnects during emission. Also: geometry types, logging,
the stall trace and `LoopTask`.

### gfx
Buffers are reference-counted handles with a backing kind (dmabuf, shm, single-pixel).
Format sets carry modifiers. `Allocator` is GBM. `SyncTimeline` wraps DRM syncobj
timelines for client acquire/release points and KMS in/out fences.

### render
Two renderers, `gles::Renderer` (OpenGL ES on EGL) and `vulkan::Renderer`, both
satisfying one `Renderer` concept. LunaDash already builds renderers by composition
rather than virtual hierarchies (`Templates::RendererTemplate`); KrakenWX keeps that:
scene rendering is instantiated for each renderer and the choice is made once per frame
through a `std::variant`, so draws never go through virtual calls.

Shaders have one source with a small prelude: GLSL ES 3.20 for Vulkan, which compiles it
to SPIR-V at build time with `glslc`, and for OpenGL ES 3.1 and 3.2. Shaders declare their
interface with the prelude's macros (`PARAMS`, `BINDING`, `VARYING_IN`/`VARYING_OUT`,
`FRAGMENT_OUTPUT`, `UNIT_CORNER`), so the same text also compiles as GLSL ES 3.00 (the
renderer binds samplers and the parameter block by name) and GLSL ES 1.00 for OpenGL ES
2.0 (the parameter block is a uniform struct, the quad's corners a vertex attribute).
With `LIBGL_ALWAYS_SOFTWARE=1`, or when no driver takes the GPU, `Egl` renders on Mesa's
software device (llvmpipe). `Egl` takes the newest context the driver gives, from 3.2 down to 2.0
(`KRAKENWX_GLES_VERSION` caps it), and reports what is missing; the renderer adapts:
without FP16 targets linear composition is 8-bit, without native fences it waits with
`glFinish` and on the CPU, without unpack or pack row lengths it copies row by row, and
without external images it does not offer formats that need them.

Rendering is in linear light into FP16 targets when an output is HDR or wide-gamut; a final
encode pass writes PQ or sRGB into the scanout format. Night light, CTM and gamma are
stages of that colour pipeline. Damage-aware passes, dmabuf import without copies,
readback for thumbnails and capture.

### scene
A retained tree of nodes (`Tree`, `BufferNode`, `RectNode`) carrying 4×4 transforms about
an origin, opacity, clips with rounded corners, input regions and opaque regions. Whoever
creates a node owns it; a node whose tree goes first is detached until reparented. Changes
damage every `Output` (position, size, scale, transform, optional linear encoding) in
buffer pixels, through every transform and clip, and each output keeps three frames of
history so buffers of any age repaint only what they miss. `Output::collect` lists what
an output shows; `Output::scanoutCandidate` names the buffer to scan out when one opaque
dmabuf covers the output texel for texel. `Painter<Renderer>` paints outputs with either
renderer: it culls what opaque nodes hide, renders trees that need it (group opacity over
several leaves, rounded or non-rectilinear clips, or `setLayer`) into cached layers that
repaint only their damage, composes in FP16 linear light when the output has an encoding,
and captures any subtree into a thumbnail, or an output into memory for screenshots on GPUs that
cannot render into linear buffers. `Graphics` is a renderer and its painter with the API (GLES or
Vulkan) chosen at run time. `BufferNode::requestFrame` asks the outputs showing a node for
a frame when nothing changed, for clients that wait on a frame callback. `Snapshot` copies a subtree keeping its buffers
locked. After each submitted frame an output tells its buffer nodes whether they are
newly shown there or no longer (`outputEnter`/`outputLeave`). `Scene::nodeAt` hit-tests through transforms and clips. An output can leave out one
of the root's children (what it shows on a plane instead): the tree is not collected
there and its damage does not reach it. `SurfaceTree` (a surface
and its subsurfaces, told through `wl_surface.enter`/`leave` which outputs' frames showed
them, taking the largest of their scales as preferred) comes with the Wayland server, and `ShellSurfaceTree` adds an xdg or
layer surface's popups, nested, configured inside the popup bounds the compositor gives
(an output's area), placed from their geometry and shown while mapped.

### wayland session
`server/` owns the `wl_display`, clients, `wl_surface` state (double-buffered, explicit
sync, commit timing) and the protocol globals, each with a LunaDash-shaped API.
A surface's state is double-buffered field by field; synchronized subsurfaces cache their
commits until the parent commits, which applies the whole tree at once. Client buffers
(wl_shm through libwayland, and the buffers of other protocols) become `gfx::Buffer`s,
one per `wl_buffer`, released to the client when the last lock on them goes.
`SurfaceTree` mirrors a surface and its subsurfaces into scene nodes and sends frame
callbacks when a frame showing them is submitted.
`XdgShell` implements xdg_wm_base v7: configures carry serials and become current on
the commit after their ack; the first commit asks the compositor for a configure (a
0x0 one goes out when nobody answers), and a null buffer unmaps and resets the window.
Popups are placed by `XdgPositioner::unconstrain()` (flip, slide, then resize, per axis).
Protocol extensions that add surface state (viewporter and those that follow) write into
`Surface::pending()` and may refuse a commit through `Surface::validating`. linux-dmabuf v5
shares a sealed format table and names the render device in its feedback; a new buffer is
imported once through the compositor's check before the client gets it.
`OutputGlobal` is a wl_output (v4) described by plain `OutputInfo`, so any platform can
publish one; removed globals linger five seconds for clients still binding them.
xdg-output follows its updates. `PresentationTime` moves feedback with the surface's
commits: the compositor says which output a frame showing the surface went to
(`submitted`) and passes that output's `Presentation` on (`presented`); content replaced
before it was shown is discarded. Fractional scale sends `Surface::preferredScale()` as
is, and wl_surface gets it rounded up.
`Seat` (wl_seat v9) keeps the protocol consistent while the compositor decides focus
and routing: enter/leave pairs, held keys on enter, modifiers after keymap and layout
changes, wheel steps in 120ths with older clients' discrete fallback, touch frames, and
a ring of recent press serials that move, resize and popup grabs are checked against.
`Keyboard` owns the xkb keymap (shared with clients as a sealed memfd) and state, and
returns the keysyms a key makes with the modifiers held before it, for bindings.
The seat also holds the clipboard and the primary selection as `DataSource`s, whether a
client's or the compositor's own; a replaced source is cancelled. `DataDeviceManager`
(wl_data_device_manager) offers the clipboard to the client with keyboard focus and runs
drag and drop: `Drag` takes the pointer while the compositor routes it, negotiates the
action (the target's preference, else copy, move, ask), and drops only when the target
accepted a type and an action. `PrimarySelectionManager` does the same for middle-click
paste, and `DataControlManager` (ext-data-control) lets clipboard managers read and set
both selections without focus.
`LayerShell` (wlr-layer-shell v4, its XML in `protocols/` with the others not in
wayland-protocols) maps panels, docks and wallpapers like xdg surfaces, and
`LayerSurface::place` gives the box for an output and shrinks the usable area by the
surface's exclusive zone; layer popups are xdg popups parented through `setParent`.
`SessionLock` holds a lock screen: the compositor calls `sendLocked()` once every output
shows a lock surface, and a lock whose client dies without unlocking stays locked.
`XdgDecoration` carries the client's preference and the compositor's mode, and
`XdgActivation` hands out single-use tokens (also the compositor's own for launches)
marked by whether a recent input press backed them.
Pointer extras send to the seat's pointer focus: relative motion, and gestures that
stay with the surface they began on until they end. `PointerConstraint` (lock or
confine) carries a region and cursor hint applied with surface commits; the compositor
activates it, and a one-shot one is defunct once deactivated. `ShortcutsInhibitor` is
the same kind of compositor-decided switch for keyboard shortcuts. `IdleNotifier`
(ext-idle-notify v2) runs one timer per notification on the display's loop: the
compositor reports input with `activity()` and holds all but input-only notifications
with `setInhibited()` while an `IdleInhibitor` surface it counts is visible.
Text input v3, input method v2 and virtual keyboard v1 are separate objects, and
`TextInputRelay` (moved from LunaDash's wlroots code) wires one seat the usual way: the
text field of the keyboard focus talks to the seat's one input method, a second input
method is told it is unavailable, popups get the field's cursor rectangle, and a keyboard
grab gets the seat's keymap, repeat info and modifiers; the compositor sends keys to
`keyboardGrab()` while there is one. A virtual keyboard has a `Keyboard` of its own
compiled from the client's keymap; while it types, `Seat::setActiveKeyboard` gives clients
its keymap, modifiers and held keys.

A surface commit can be held back: `Surface::lockPending()` locks the commit being
validated and `unlock()` lets it go; later commits queue behind it and apply in order.
linux-drm-syncobj waits for the acquire point there and signals the release point once
the buffer is replaced and unlocked, FIFO waits for `FifoManager::refreshed()`, and
commit-timing waits for its timestamp. Alpha modifier, tearing control and content
type are plain fields of `SurfaceState`. These per-surface objects share
`SurfaceExtension`, which makes them inert when their surface goes first.

`ForeignToplevels` publishes one `ForeignToplevel` per window on both
ext-foreign-toplevel-list and wlr foreign toplevel management, with wlr requests as
signals; `WorkspaceManager` does the same for ext-workspace, handing a client's requests
over in order at its commit. Setters send at once and one `done` follows each batch from
an idle callback. `CursorShapeManager` turns cursor-shape requests into theme names, and
`SecurityContextManager` accepts clients on a sandbox's socket and tags them with its
`SecurityContext` for `Display::setGlobalFilter`.

Screen capture goes through `CaptureSource`s the compositor owns (an output, a window),
each with the buffer constraints it can fill. `ImageCapture` serves ext-image-capture-source,
ext-image-copy-capture and wlr-screencopy over them: it checks client buffers against
the constraints, then hands one `CaptureFrame` per capture to `frameRequested`, which the
compositor fills on its next render and answers with `ready()` or `fail()`. Frames fail
on their own when their source goes or stops fitting.

`BackgroundEffectManager` puts ext-background-effect blur regions in `SurfaceState::blur`
and tells clients whether blur is available. `DrmLeaseDevice` serves drm-lease over a
`DrmLeaseProvider`; the DRM platform is one, offering non-desktop connectors (VR headsets)
with a free CRTC and primary plane each, which its outputs then leave alone. Mesa's legacy
wl_drm is left out: linux-dmabuf v4 and later covers its clients.
`input/` runs libinput on the session's udev seat, opening devices through libseat and
suspending with the session. `InputDevice::configure` takes a `DeviceConfig` whose
unset fields fall back to the device default (acceleration, natural scroll, tap, drag,
disable-while-typing, click and scroll methods, left-handed, calibration). Events
arrive translated: keys and buttons only on the first press and last release across
devices, wheel steps in 120ths, touch, swipe/pinch/hold gestures, switches, tablet
tools and pads.
`output/` applies `OutputState` atomically (test, then commit) and schedules frames in
three present modes: vsync, async (tearing) and adaptive (VRR).
`predictPresentation()` gives the vblank a frame committed now will reach, which is the
time animations are evaluated at. `Cursor` is the pointer's image
at a layout position: an XCursor (`gfx::CursorTheme` reads themes, their inherited themes
and CSS-to-X name aliases, at the nearest nominal size, animated) or a client's cursor
surface. Where an output has a cursor plane and the image fits its scale exactly, a linear
dmabuf copy goes on the plane and that output leaves the cursor's tree out; elsewhere it
is drawn in the scene. `SceneOutput` shows a scene on an output: it picks
a format both the renderer and the plane take, renders into a swapchain when the scene
changed there (only frame callbacks go out otherwise), commits the frame with its fence,
and applies a mode, scale, transform and layout position as one test-then-commit. When
the scene's scanout candidate (a client dmabuf covering the output texel for texel, with
no encoding) exists, it commits that buffer instead of rendering: direct scanout, falling
back to rendering for a format and modifier the plane refused. `setPresentation()`
switches the present mode and content type with the next frame, without a modeset.
HDR (`Config::hdr`) renders into a 10-bit target with PQ encoding in BT.2020, SDR white
at `Config::sdrWhite` nits, and sends the HDR10 metadata, colorimetry and `max bpc`;
`setColorTransform()` (night light) composes with it.
`seat/` and `input/`
implement one seat with LunaDash's focus model on libinput and xkbcommon, with typed
device configuration (accel profile and speed, tap, natural scroll, disable-while-typing).
`session/` holds the seat (libseat: logind, seatd or direct), opens device nodes through
it and watches udev for GPU hot-plug. `platform/drm` uses atomic KMS, and the legacy interface (SetCrtc, page flips, the cursor ioctls, the CRTC gamma ramp) on drivers without atomic, such as radeon, or with `KRAKENWX_DRM_LEGACY=1`; legacy outputs have no VRR, HDR, CTM or test commits. Frames are
nonblocking commits that carry the render fence as `IN_FENCE_FD`; the page-flip event is
the presentation, and `scheduleFrame()` waits for the next vblank with a CRTC sequence
event. Tearing frames are async flips: they may change only the framebuffer and take no
fence, so the platform waits for the fence on the event loop and falls back to a vblank
flip when the driver refuses. HDR10 sets `HDR_OUTPUT_METADATA` and `Colorspace`; gamma
ramps, the colour matrix, `max bpc` and the content type map to their KMS properties.
Cursor moves ride in the next frame's commit, or in a cursor-only commit when no frame is
coming; a frame committed during a cursor-only flip is queued behind it. Modes the display
does not list get CVT timings (libxcvt), and EDID is read with libdisplay-info. A DRM
lease fd works in place of the session. Multi-GPU is out of scope for now. `platform/headless` refreshes outputs on a timerfd aligned to a
vblank grid, so frame pacing, presentation feedback and tearing can be tested without a
display.

`platform/wayland` makes each output a window of a host Wayland compositor. Frames are
imported over linux-dmabuf with the host's format table and attached once their fence
signals. Presentation-time feedback drives `presented`, or frame callbacks when the host
has none. The window's size follows the host's configure, committing another mode
resizes it (its buffers then have that size), a window can open fullscreen, and close
removes the output.
Host input arrives through `NestedInput`, a plain set of signals that the X11 nested
platform shares, so a compositor feeds both into its seat the same way.

`platform/x11` does the same in an X server, presenting through xproto's `PresentTarget`
(described below). The keymap comes from xkbcommon-x11, keys and the pointer from XInput 2.2, and the
host cursor is hidden so that the scene draws its own. ConfigureNotify resizes the output,
committing another mode resizes the window, `_NET_WM_STATE_FULLSCREEN` opens it
fullscreen, and WM_DELETE_WINDOW removes it. The test runs a rootful Xwayland on a KrakenWX host
inside the test, listening only on a socket in the private runtime directory.

### xproto
`Atoms` interns every window-management atom in one round trip. The property parsers
(title, WM_CLASS, transient, pid, window type, size and WM hints, Motif decorations,
_NET_WM_ICON) take a reply of any type and give the empty value for a missing or
malformed one. `WindowManager.hpp` holds what both window managers do the same way:
becoming the window manager (substructure redirect, WM_S0, _NET_WM_CM_S0,
_NET_SUPPORTED), WM_STATE, WM_PROTOCOLS messages and _NET_WM_MOVERESIZE directions.
`Window` and `WindowManager` are the window-management core both sessions run. It tracks
the root's top-level windows (adopting those already there), reads their ICCCM/EWMH
state (docks' struts too), and turns client messages into requests. It writes WM_STATE,
_NET_WM_STATE, _NET_ACTIVE_WINDOW, the client lists and the work area the compositor
leaves free of struts, and it keeps focus. A session subclasses both:
it makes its own windows, adds its own messages, and feeds events from its connection.

`Present.hpp` is the DRI3 and Present client code. It finds the server's render device
and the modifiers it takes, and it exports a pixmap as a dmabuf (a composited window's
content). `PresentTarget` shows dmabufs on a window: each buffer becomes a DRI3 pixmap,
cached until the buffer goes and held until IdleNotify. A frame waits for its fence, then
goes out with PresentPixmap, with its damage as an XFixes region and tearing as the async
option. CompleteNotify reports the presentation, and NotifyMSC wakes a frame when nothing
is in flight. The nested X11 platform and the X11 session's overlay both present with it.

### XWayland
`XWayland` locks a display (`/tmp/.XN-lock`), listens on its socket (and the abstract one),
and runs a rootless Xwayland with `-listenfd`, `-wm` and `-displayfd`. With `lazy` it starts
at the first X client, and again after it exits. Its Wayland connection is a socketpair
handed over as WAYLAND_SOCKET. Only that client sees `xwayland_shell_v1` (through
`Display::setGlobalOwner`), whose serials pair each X window with its wl_surface;
Xwayland older than 23.1 (WL_SURFACE_ID) is not supported. The window manager (`Xwm`) is
the xproto core on the `-wm` socket. It redirects the root's subwindows, and its
`XWaylandSurface` adds the wl_surface to xproto's `Window`. A surface is mapped while its X window is mapped and its
wl_surface has a buffer. The clipboard and primary selection are bridged with the seat
both ways: X targets become MIME types, and transfers stream through pipes, with INCR
for large data. Drag and drop is not bridged yet. The root cursor is set through
XRender. The test runs all of this against a KrakenWX compositor, with the display's
socket and lock in the private runtime directory.

### x11 session
`connection/` connects to Xorg (by display name or over a socket) and requires Composite,
Damage, XFixes, Present, RandR, XInput2, DRI3, SYNC, Shape and XKB. It reads events when
the fd is readable and drains those xcb queued while waiting for replies before the loop
sleeps.

`wm/` is xproto's window-management core with compositing added. Every top-level window
is redirected; a mapped window's pixmap is named and exported through DRI3 as a dmabuf
the scene draws, renamed when the window is resized. Damage reports what the client drew.
`setRedirected(window, false)` lets a fullscreen window reach the screen directly. Creation
fails while another window manager or compositor runs.

`output/` is the screen: the Composite overlay window, with an empty input shape so input
reaches the windows below, which the window manager is told to leave alone. Frames are
presented with xproto's `PresentTarget` and timed by Present. RandR reports the screen size
and its monitors.

`input/` follows input the X server delivers to clients. XI2 raw events on the root report
pointer motion (the position is queried once per batch) and buttons. XKB keeps the core
keyboard's keymap and state current. Passive grabs take the keys the compositor binds,
whatever the lock modifiers are. Device settings go through the devices' libinput
properties, set only when the device has them with that type and length.

The test runs all of this on a rootful Xwayland inside a KrakenWX compositor.

## Animation and effects

wlroots' scene only knows position, a destination size and per-buffer opacity. LunaDash
works around that today (`window/animation/SceneAnimation`): it fakes scaling by resizing
every buffer of a window, fades buffers one by one so overlapping subsurfaces show through,
copies scene buffers to build open/close snapshots and has to skip snapshots for clients
using explicit sync, and draws blur and rounded corners outside the scene. KrakenWX makes
all of that part of the scene and adds what wlroots cannot do at all.

**Scene capabilities**

- **Transforms.** Every node has a 4×4 transform (translate, scale, rotate, skew,
  perspective) about a chosen origin, applied to its whole subtree. Hit-testing and damage
  follow the transform, so input keeps working on a scaled or tilted window.
- **Layers.** Any subtree can render into an offscreen layer that is then drawn as one
  image: correct group opacity, effects over a whole window (surface, subsurfaces,
  decorations), and caching when the content does not change.
- **Snapshots.** A subtree can be frozen into a snapshot that holds its buffers (and
  their release points) instead of copying pixels. Works for every client, explicit sync
  included, so open, close, minimise and workspace animations never skip a window.
- **Meshes.** A node can be drawn on a subdivided grid whose vertices an effect moves:
  wobbly windows, magic lamp / genie minimise, page curls, ripples.
- **Effect chain.** Each node or layer has an ordered list of effects running in the
  renderer.

**Built-in effects**

Backdrop blur (dual Kawase, recomputed only when what is behind changes), antialiased
rounded corners, analytic drop shadows and glows (signed distance fields), borders and
gradient borders, colour transforms (dim, saturation, tint, invert, night light),
glass/noise, dissolve and other transition shaders, and the mesh deformations above.

**Custom effects**

LunaDash and its plugins can register effects: a shader in the shared shader language
plus typed uniforms. Uniforms are animatable properties like any other. Both renderers
run the same effect, compiled from the same source.

**How effects run.** An effect is GLSL defining `vec4 effect()` against one interface
(`render/shaders/Effect.glsl`: two input images, the quad's coordinates and size, 32
floats of parameters). The GLES renderer compiles it with the driver; the Vulkan renderer
compiles it to SPIR-V at run time with shaderc. Built-in effects use the same path.
`scene::Effects` on any node adds a shadow and a frosted-glass backdrop behind it, a
border over it, and colour, dissolve, custom-shader and mesh changes to its own pixels.
A single pixel effect runs while the node is drawn; a chain runs its earlier steps
offscreen. Trees with pixel effects draw through their layer. Backdrops are captured
from what lies below, blurred with dual Kawase into a mip chain, and reused until what
is behind them changes. Meshes draw each cell as the unit square mapped projectively
onto its four moved points.

**Animation engine (`anim/`)**

- Driven by the **presentation clock**: each output predicts when its next frame reaches
  the screen and animations are evaluated at that time, so motion is smooth at any refresh
  rate, with VRR and with tearing.
- **Springs** with exact steps for any frame length (LunaDash's `stepSceneSpring`),
  interruptible and retargetable while keeping velocity; **curves** (cubic Bézier,
  steps); **timers** on the same clock that sequence animations.
- **Animated values** (`Animated<T>`) that hold their current value, target, curve or
  spring, and a config that can inherit from a parent config, so one LunaDash setting can
  tune a whole family of animations (as Hyprland does with hyprutils' animation tree).
  Bézier curves are baked into lookup tables once.
- **Property animations** on any scene property: transform components, opacity, clip
  radius, layer, mesh parameters and effect uniforms.
- Only outputs that show a running animation schedule frames; damage covers the animated
  bounds before and after each step; with nothing animating the engine costs nothing.

**Performance rules for effects**

Layers and blur results are cached and re-rendered only when damaged. Effects on one node
are fused into a single pass where possible. An output shows direct scanout whenever no
effect or animation touches the fullscreen surface on it. Both sessions get the same
effects, since in the X11 session KrakenWX composites everything except unredirected
fullscreen windows.

## References

- **[aquamarine](https://github.com/hyprwm/aquamarine)** (BSD-3-Clause), Hyprland's
  wlroots replacement, for the Wayland session's DRM platform and output model: an output
  state with per-field dirty flags; test and commit plus asynchronous commits whose result
  arrives as an event; per-output commit capabilities (queued, timed, VRR, tearing, late
  cursor); a commit thread with a lead time before vblank; HDR metadata, wide colour
  gamut, CTM, gamma and degamma LUTs, max bpc, colour range and content type as state;
  explicit in and out fences. KrakenWX keeps these ideas but exposes them only on
  `wayland::Output`, and adds the scene, renderers and protocols that aquamarine leaves to
  the compositor.
- **[hyprutils](https://github.com/hyprwm/hyprutils) `animation/`** (BSD-3-Clause):
  animated variables, an animation manager, Bézier curves, springs and inheritable
  animation configs. KrakenWX's `anim/` follows the same split.

Both are design references. KrakenWX's code is its own; if code is ever taken from them,
it keeps their BSD-3-Clause notice.

## Taken from LunaDash

Generic pieces of LunaDash move into KrakenWX instead of being rewritten. LunaDash keeps
its copies until it switches to the library.

| LunaDash source | KrakenWX | When |
| --- | --- | --- |
| `core/geometry/Geometry.hpp` | `core/Geometry.hpp` | skeleton |
| `core/log/Log`, `core/log/StallTrace` | `core/Log`, `core/StallTrace` (wired into `EventLoop`) | skeleton |
| `core/process/LoopTask` | `core/LoopTask` (on `core::EventLoop`) | skeleton |
| `window/animation/SceneAnimation` (`SceneSpring`, `stepSceneSpring`) | `anim/Spring` | skeleton |
| `window/animation/SceneAnimation` (`Motion`, snapshots) | `anim::Animated` (a `Motion` is an `Animated<std::array<float, 4>>`), `scene::Snapshot` | anim (done) |
| `core/templates/WaylandSlot.hpp`, `LunaClint.hpp` (`listen<>`) | `wayland/server/Slot.hpp` | surfaces |
| `core/templates/Feature.hpp`, `Renderer.hpp` | `render/Renderer.hpp` concept | renderer |
| `renderer/opengl/*` (GL dispatch, shaders, programs, textures, framebuffers) | `render/gles/` | renderer |
| `renderer/opengl/shaders/*`, `blur/BlurPass` | `render/shaders/`, `effects/Kawase*` | effects (done) |
| `renderer/clip/CornerGeometry` | replaced by SDF corners on leaves and tree clips | scene (done) |
| `renderer/color/NightColor` | `render::nightLightMatrix` (output encoding), `ColorMatrix::nightLight` | effects (done) |
| `renderer/blur/SceneBackdrop`, `WindowGlass` | `scene::Blur` backdrop effect | effects (done) |
| `renderer/capture/ThumbnailReadback` | `scene::Painter::capture` | scene (done) |

Each piece moves with the module that first uses it, so nothing sits in the library
unbuilt or untested. Policy stays in LunaDash: window animation profiles, templates and
which animation runs when (`AnimationProfile`, `WindowTemplate`) decide *what* to animate;
KrakenWX provides *how*.

## Dependencies

Common: libdrm, gbm, egl, glesv2, vulkan, shaderc (`glslc` at build time, the library
for custom effects at run time), pixman.
Wayland session: wayland-server, wayland-client, wayland-protocols, wayland-scanner,
libinput, libseat, libudev, xkbcommon, libdisplay-info, libxcvt, xcb (XWayland WM), Xwayland at
run time. X11 session: xcb with composite, damage, xfixes, present, randr, xinput, dri3,
sync, shape, xkb, and xkbcommon-x11.

## Migration in LunaDash

LunaDash keeps building against wlroots until KrakenWX covers a whole layer. Order: core
and gfx; renderers; scene with layers, snapshots and effects; animation engine; Wayland session output with the DRM, headless and nested Wayland and X11 platforms;
surfaces and xdg-shell; seat and input; the remaining protocols; XWayland; then the X11
session. Each step lands behind LunaDash's existing component boundaries
(`OutputComponent`, `XdgShellComponent`, `PointerComponent`, …), not through a wlroots
compatibility layer.
