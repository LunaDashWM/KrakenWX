#include "WaylandClient.hpp"

#include "krakenwx/scene/Scene.hpp"
#include "krakenwx/wayland/server/ShellSurfaceTree.hpp"
#include "krakenwx/wayland/server/XdgShell.hpp"

#include <drm_fourcc.h>

#include <cerrno>

using namespace kwx;
using namespace kwx::wayland;
using kwx::test::Client;

namespace {

void positioner() {
  using P = XdgPositioner;
  P rules;
  rules.width = 30;
  rules.height = 20;
  rules.anchorRect = {0, 0, 20, 10};
  rules.anchor = P::Bottom | P::Right;
  rules.gravity = P::Bottom | P::Right;
  const Rect placed = rules.place();
  KWX_CHECK(placed.x() == 20 && placed.y() == 10);
  // Too far right: flipping puts it left of the anchor, inside.
  rules.adjust = P::FlipX;
  const Rect flipped = rules.unconstrain({-40, 0, 70, 100});
  KWX_CHECK(flipped.x() == -30 && flipped.y() == 10);
  // Neither side fits: slide, then shrink.
  rules.adjust = P::FlipX | P::SlideX;
  KWX_CHECK(rules.unconstrain({0, 0, 40, 100}).x() == 10);
  rules.adjust = P::ResizeY;
  const Rect shrunk = rules.unconstrain({0, 0, 100, 25});
  KWX_CHECK(shrunk.y() == 10 && shrunk.height() == 15);
  // Centred on the anchor rectangle's centre without edges.
  rules.anchor = rules.gravity = P::None;
  KWX_CHECK(rules.place().x() == -5 && rules.place().y() == -5);
}

struct ToplevelEvents {
  int width = -1;
  int height = -1;
  bool activated = false;
  bool closed = false;
  std::uint32_t serial = 0;
  int popupX = 0, popupY = 0, popupWidth = 0, popupHeight = 0;
};

const xdg_surface_listener kXdgSurface = {
    .configure =
        [](void *data, xdg_surface *, std::uint32_t serial) {
          static_cast<ToplevelEvents *>(data)->serial = serial;
        },
};

const xdg_toplevel_listener kToplevel = {
    .configure =
        [](void *data, xdg_toplevel *, std::int32_t width, std::int32_t height,
           wl_array *states) {
          auto *events = static_cast<ToplevelEvents *>(data);
          events->width = width;
          events->height = height;
          events->activated = false;
          const auto *state = static_cast<const std::uint32_t *>(states->data);
          for (std::size_t i = 0; i < states->size / sizeof *state; ++i)
            events->activated |= state[i] == XDG_TOPLEVEL_STATE_ACTIVATED;
        },
    .close =
        [](void *data, xdg_toplevel *) {
          static_cast<ToplevelEvents *>(data)->closed = true;
        },
    .configure_bounds = [](void *, xdg_toplevel *, std::int32_t,
                           std::int32_t) {},
    .wm_capabilities = [](void *, xdg_toplevel *, wl_array *) {},
};

const xdg_popup_listener kPopup = {
    .configure =
        [](void *data, xdg_popup *, std::int32_t x, std::int32_t y,
           std::int32_t width, std::int32_t height) {
          auto *events = static_cast<ToplevelEvents *>(data);
          events->popupX = x;
          events->popupY = y;
          events->popupWidth = width;
          events->popupHeight = height;
        },
    .popup_done = [](void *, xdg_popup *) {},
    .repositioned = [](void *, xdg_popup *, std::uint32_t) {},
};

} // namespace

int main() {
  positioner();

  auto loop = EventLoop::create();
  auto display = Display::create(*loop);
  auto compositor = Compositor::create(*display, {DRM_FORMAT_ARGB8888});
  auto shell = XdgShell::create(*display);
  KWX_CHECK(compositor && shell);
  const auto socket = display->addSocket();

  XdgToplevel *toplevel = nullptr;
  int mapped = 0, initial = 0;
  // The toplevel and its popups in a scene.
  scene::Scene scene;
  std::unique_ptr<ShellSurfaceTree> shown;
  std::vector<Signal<>::Connection> connections;
  auto onToplevel = shell->newToplevel.connect([&](XdgToplevel &t) {
    toplevel = &t;
    XdgSurface &xdg = t.xdgSurface();
    shown = std::make_unique<ShellSurfaceTree>(xdg, scene.root());
    connections.push_back(xdg.initialCommit.connect([&] {
      ++initial;
      XdgToplevelConfigure state;
      state.width = 800;
      state.height = 600;
      state.activated = true;
      toplevel->configure(state);
    }));
    connections.push_back(xdg.mapping.connect([&] { ++mapped; }));
    connections.push_back(xdg.destroying.connect([&] {
      toplevel = nullptr;
      shown.reset();
    }));
  });
  auto onPopup = shell->newPopup.connect([&](XdgPopup &popup) {
    connections.push_back(popup.xdgSurface().initialCommit.connect(
        [&popup] { popup.unconstrain({0, 0, 40, 25}); }));
  });

  test::Steps steps;
  ToplevelEvents events;
  bool failed = false;
  int error = 0;
  std::thread clientThread([&] {
    Client client(socket);
    KWX_CHECK(client.wmBase);
    wl_surface *surface =
        client.keep(wl_compositor_create_surface(client.compositor));
    xdg_surface *xdg =
        client.keep(xdg_wm_base_get_xdg_surface(client.wmBase, surface));
    xdg_surface_add_listener(xdg, &kXdgSurface, &events);
    xdg_toplevel *top = client.keep(xdg_surface_get_toplevel(xdg));
    xdg_toplevel_add_listener(top, &kToplevel, &events);
    xdg_toplevel_set_title(top, "Kraken");
    xdg_toplevel_set_app_id(top, "kwx.test");
    xdg_toplevel_set_min_size(top, 100, 50);
    wl_surface_commit(surface);
    client.roundtrip();
    KWX_CHECK(events.width == 800 && events.height == 600 && events.activated);
    steps.reached(1);

    xdg_surface_ack_configure(xdg, events.serial);
    xdg_surface_set_window_geometry(xdg, 2, 2, 20, 10);
    wl_surface_attach(surface, client.buffer(24, 14, 0xff202020), 0, 0);
    wl_surface_commit(surface);
    client.roundtrip();
    steps.reached(2);

    xdg_positioner *rules =
        client.keep(xdg_wm_base_create_positioner(client.wmBase));
    xdg_positioner_set_size(rules, 30, 20);
    xdg_positioner_set_anchor_rect(rules, 0, 0, 20, 10);
    xdg_positioner_set_anchor(rules, XDG_POSITIONER_ANCHOR_BOTTOM_RIGHT);
    xdg_positioner_set_gravity(rules, XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT);
    xdg_positioner_set_constraint_adjustment(
        rules, XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_FLIP_X |
                   XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_Y);
    wl_surface *popupSurface =
        client.keep(wl_compositor_create_surface(client.compositor));
    xdg_surface *popupXdg =
        client.keep(xdg_wm_base_get_xdg_surface(client.wmBase, popupSurface));
    xdg_popup *popup = client.keep(xdg_surface_get_popup(popupXdg, xdg, rules));
    xdg_popup_add_listener(popup, &kPopup, &events);
    xdg_surface_add_listener(popupXdg, &kXdgSurface, &events);
    wl_surface_commit(popupSurface);
    client.roundtrip();
    KWX_CHECK(events.popupX == 20 && events.popupY == 5 &&
              events.popupWidth == 30 && events.popupHeight == 20);
    xdg_surface_ack_configure(popupXdg, events.serial);
    wl_surface_attach(popupSurface, client.buffer(30, 20, 0xff404040), 0, 0);
    wl_surface_commit(popupSurface);
    client.roundtrip();
    steps.reached(3);
    client.roundtrip();
    KWX_CHECK(events.closed);

    // A buffer before the first configure is an error.
    wl_surface *eager =
        client.keep(wl_compositor_create_surface(client.compositor));
    xdg_surface *eagerXdg =
        client.keep(xdg_wm_base_get_xdg_surface(client.wmBase, eager));
    client.keep(xdg_surface_get_toplevel(eagerXdg));
    wl_surface_attach(eager, client.buffer(4, 4, 0), 0, 0);
    wl_surface_commit(eager);
    failed = !client.roundtrip();
    error = client.error();
    client.disconnect();
    steps.finished = true;
  });

  steps.serve(*loop, [&](int step) {
    switch (step) {
    case 1:
      KWX_CHECK(toplevel && initial == 1 && mapped == 0);
      KWX_CHECK(toplevel->title() == "Kraken" &&
                toplevel->appId() == "kwx.test");
      break;
    case 2: {
      KWX_CHECK(mapped == 1 && toplevel->xdgSurface().mapped());
      const Rect geometry = toplevel->xdgSurface().geometry();
      KWX_CHECK(geometry.x() == 2 && geometry.width() == 20);
      KWX_CHECK(toplevel->current().activated &&
                toplevel->current().width == 800);
      KWX_CHECK(toplevel->minSize().width() == 100);
      break;
    }
    case 3: {
      // Where it was slid to, from the toplevel's window geometry (at 2, 2).
      const auto &children = shown->tree().children();
      KWX_CHECK(children.size() == 2);
      const scene::Node &popup = *children.back();
      KWX_CHECK(popup.x() == 22 && popup.y() == 7 && popup.enabled());
      toplevel->close();
      break;
    }
    }
  });
  clientThread.join();
  KWX_CHECK(failed && error == EPROTO);
  KWX_CHECK(!toplevel);
}
