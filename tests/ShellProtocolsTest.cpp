#include "WaylandClient.hpp"

#include "krakenwx/wayland/seat/Seat.hpp"
#include "krakenwx/wayland/server/OutputGlobal.hpp"
#include "krakenwx/wayland/server/XdgShell.hpp"
#include "krakenwx/wayland/server/protocols/LayerShell.hpp"
#include "krakenwx/wayland/server/protocols/SessionLock.hpp"
#include "krakenwx/wayland/server/protocols/XdgActivation.hpp"
#include "krakenwx/wayland/server/protocols/XdgDecoration.hpp"

#include "ext-session-lock-v1-client-protocol.h"
#include "xdg-activation-v1-client-protocol.h"
#include "xdg-decoration-unstable-v1-client-protocol.h"
#define namespace namespace_
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#undef namespace

#include <drm_fourcc.h>
#include <linux/input-event-codes.h>

#include <atomic>
#include <mutex>
#include <string>

using namespace kwx;
using namespace kwx::wayland;
using kwx::test::Client;

namespace {

struct Seen {
  std::uint32_t layerSerial = 0;
  std::uint32_t layerWidth = 0, layerHeight = 0;
  std::uint32_t decorationMode = 0;
  std::uint32_t xdgSerial = 0;
  std::string token;
  std::uint32_t lockSerial = 0;
  int locked = 0;
};

Seen *seen(void *data) { return static_cast<Seen *>(data); }

const zwlr_layer_surface_v1_listener kLayer = {
    .configure =
        [](void *data, zwlr_layer_surface_v1 *, std::uint32_t serial,
           std::uint32_t width, std::uint32_t height) {
          seen(data)->layerSerial = serial;
          seen(data)->layerWidth = width;
          seen(data)->layerHeight = height;
        },
    .closed = [](void *, zwlr_layer_surface_v1 *) {},
};
const zxdg_toplevel_decoration_v1_listener kDecoration = {
    .configure = [](void *data, zxdg_toplevel_decoration_v1 *,
                    std::uint32_t mode) { seen(data)->decorationMode = mode; },
};
const xdg_surface_listener kXdgSurface = {
    .configure = [](void *data, xdg_surface *,
                    std::uint32_t serial) { seen(data)->xdgSerial = serial; },
};
const xdg_activation_token_v1_listener kToken = {
    .done = [](void *data, xdg_activation_token_v1 *,
               const char *token) { seen(data)->token = token; },
};
const ext_session_lock_v1_listener kLock = {
    .locked = [](void *data, ext_session_lock_v1 *) { ++seen(data)->locked; },
    .finished = [](void *, ext_session_lock_v1 *) {},
};
const ext_session_lock_surface_v1_listener kLockSurface = {
    .configure = [](void *data, ext_session_lock_surface_v1 *,
                    std::uint32_t serial, std::uint32_t,
                    std::uint32_t) { seen(data)->lockSerial = serial; },
};

} // namespace

int main() {
  auto loop = EventLoop::create();
  auto display = Display::create(*loop);
  auto compositor = Compositor::create(*display, {DRM_FORMAT_ARGB8888});
  auto xdg = XdgShell::create(*display);
  auto seat = Seat::create(*display, "seat0");
  OutputInfo info;
  info.name = "TEST-1";
  info.logicalWidth = 1000;
  info.logicalHeight = 800;
  auto output = OutputGlobal::create(*display, info);
  auto layers = LayerShell::create(*display);
  auto locks = SessionLockManager::create(*display);
  auto decorations = XdgDecorationManager::create(*display);
  auto activation = XdgActivation::create(*display);
  KWX_CHECK(compositor && xdg && seat && output && layers && locks &&
            decorations && activation);
  seat->setCapabilities(Seat::Pointer);
  const auto socket = display->addSocket();

  std::vector<Surface *> surfaces;
  auto added = compositor->newSurface.connect(
      [&](Surface &surface) { surfaces.push_back(&surface); });

  const Rect screen(0, 0, 1000, 800);
  LayerSurface *panel = nullptr;
  std::vector<Signal<>::Connection> connections;
  Signal<SessionLockSurface &>::Connection lockSurfaces;
  auto newLayer = layers->newSurface.connect([&](LayerSurface &layer) {
    panel = &layer;
    connections.push_back(layer.initialCommit.connect([&] {
      Rect usable = screen;
      const Rect box = panel->place(screen, usable);
      panel->configure(box.width(), box.height());
    }));
  });

  XdgToplevel *window = nullptr;
  auto newToplevel = xdg->newToplevel.connect(
      [&](XdgToplevel &toplevel) { window = &toplevel; });
  auto newDecoration =
      decorations->newDecoration.connect([&](XdgDecoration &decoration) {
        connections.push_back(decoration.requestMode.connect([&decoration] {
          decoration.setMode(
              decoration.requested().value_or(XdgDecoration::Mode::ServerSide));
        }));
      });

  std::vector<std::pair<std::string, bool>> activations;
  auto activated = activation->requestActivate.connect(
      [&](const XdgActivation::Request &request) {
        activations.emplace_back(request.token.appId, request.token.fromInput);
      });
  std::atomic<std::uint32_t> pressSerial = 0;
  std::mutex tokenLock;
  std::string compositorToken;

  SessionLock *lock = nullptr;
  bool unlocked = false;
  auto newLock = locks->newLock.connect([&](SessionLock &l) {
    lock = &l;
    connections.push_back(l.unlocked.connect([&] { unlocked = true; }));
    lockSurfaces = l.newSurface.connect([&](SessionLockSurface &surface) {
      surface.configure(100, 80);
      connections.push_back(
          surface.mapping.connect([&] { lock->sendLocked(); }));
    });
  });

  test::Steps steps;
  Seen s;
  std::thread clientThread([&] {
    Client client(socket);
    auto *wlSeat = client.bind<wl_seat>(wl_seat_interface, 9);
    auto *wlOutput = client.bind<wl_output>(wl_output_interface, 4);
    auto *layerShell =
        client.bind<zwlr_layer_shell_v1>(zwlr_layer_shell_v1_interface, 4);
    auto *lockManager = client.bind<ext_session_lock_manager_v1>(
        ext_session_lock_manager_v1_interface, 1);
    auto *decorationManager = client.bind<zxdg_decoration_manager_v1>(
        zxdg_decoration_manager_v1_interface, 1);
    auto *activator =
        client.bind<xdg_activation_v1>(xdg_activation_v1_interface, 1);
    wl_surface *panelSurface =
        client.keep(wl_compositor_create_surface(client.compositor));
    wl_surface *windowSurface =
        client.keep(wl_compositor_create_surface(client.compositor));
    wl_surface *lockSurface =
        client.keep(wl_compositor_create_surface(client.compositor));

    // A panel along the top edge.
    auto *layer = client.keep(zwlr_layer_shell_v1_get_layer_surface(
        layerShell, panelSurface, nullptr, ZWLR_LAYER_SHELL_V1_LAYER_TOP,
        "panel"));
    zwlr_layer_surface_v1_add_listener(layer, &kLayer, &s);
    zwlr_layer_surface_v1_set_size(layer, 0, 30);
    zwlr_layer_surface_v1_set_anchor(layer,
                                     ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
                                         ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
                                         ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    zwlr_layer_surface_v1_set_exclusive_zone(layer, 30);
    wl_surface_commit(panelSurface);
    client.roundtrip();
    KWX_CHECK(s.layerWidth == 1000 && s.layerHeight == 30);
    zwlr_layer_surface_v1_ack_configure(layer, s.layerSerial);
    wl_surface_attach(panelSurface, client.buffer(1000, 30, 0xff202020), 0, 0);
    wl_surface_commit(panelSurface);
    client.roundtrip();
    steps.reached(1);

    // A window asking for server-side decorations.
    auto *xdgSurface =
        client.keep(xdg_wm_base_get_xdg_surface(client.wmBase, windowSurface));
    xdg_surface_add_listener(xdgSurface, &kXdgSurface, &s);
    auto *toplevel = client.keep(xdg_surface_get_toplevel(xdgSurface));
    auto *decoration =
        client.keep(zxdg_decoration_manager_v1_get_toplevel_decoration(
            decorationManager, toplevel));
    zxdg_toplevel_decoration_v1_add_listener(decoration, &kDecoration, &s);
    zxdg_toplevel_decoration_v1_set_mode(
        decoration, ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
    wl_surface_commit(windowSurface);
    client.roundtrip();
    KWX_CHECK(s.decorationMode ==
                  ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE &&
              s.xdgSerial != 0);
    steps.reached(2);

    // Activation tokens, the client's own and the compositor's.
    auto *token = xdg_activation_v1_get_activation_token(activator);
    xdg_activation_token_v1_add_listener(token, &kToken, &s);
    xdg_activation_token_v1_set_serial(token, pressSerial, wlSeat);
    xdg_activation_token_v1_set_app_id(token, "org.test.App");
    xdg_activation_token_v1_set_surface(token, windowSurface);
    xdg_activation_token_v1_commit(token);
    client.roundtrip();
    xdg_activation_token_v1_destroy(token);
    KWX_CHECK(s.token.size() == 32);
    xdg_activation_v1_activate(activator, s.token.c_str(), windowSurface);
    xdg_activation_v1_activate(activator, s.token.c_str(), windowSurface);
    {
      std::lock_guard guard(tokenLock);
      xdg_activation_v1_activate(activator, compositorToken.c_str(),
                                 windowSurface);
    }
    client.roundtrip();
    steps.reached(3);

    // Lock, show the lock surface, unlock.
    auto *locker = ext_session_lock_manager_v1_lock(lockManager);
    ext_session_lock_v1_add_listener(locker, &kLock, &s);
    auto *lockRole = client.keep(
        ext_session_lock_v1_get_lock_surface(locker, lockSurface, wlOutput));
    ext_session_lock_surface_v1_add_listener(lockRole, &kLockSurface, &s);
    client.roundtrip();
    KWX_CHECK(s.lockSerial != 0);
    ext_session_lock_surface_v1_ack_configure(lockRole, s.lockSerial);
    wl_surface_attach(lockSurface, client.buffer(100, 80, 0xff000000), 0, 0);
    wl_surface_commit(lockSurface);
    client.roundtrip();
    client.roundtrip();
    KWX_CHECK(s.locked == 1);
    ext_session_lock_v1_unlock_and_destroy(locker);
    client.roundtrip();
    steps.reached(4);

    client.roundtrip();
    client.disconnect();
    steps.finished = true;
  });

  steps.serve(*loop, [&](int step) {
    switch (step) {
    case 1: {
      KWX_CHECK(panel && panel->mapped() && panel->nameSpace() == "panel");
      KWX_CHECK(panel->current().layer == LayerState::Layer::Top);
      Rect usable = screen;
      KWX_CHECK(panel->place(screen, usable) == Rect(0, 0, 1000, 30));
      KWX_CHECK(usable == Rect(0, 30, 1000, 770));
      break;
    }
    case 2: {
      KWX_CHECK(window);
      XdgDecoration *decoration = decorations->decoration(*window);
      KWX_CHECK(decoration &&
                decoration->mode() == XdgDecoration::Mode::ServerSide);
      seat->setPointerFocus(surfaces[1], 1, 1);
      pressSerial = seat->sendPointerButton(1, BTN_LEFT, true);
      std::lock_guard guard(tokenLock);
      compositorToken = activation->createToken("org.test.Launched");
      break;
    }
    case 3:
      // The second use of a token does nothing.
      KWX_CHECK(activations.size() == 2);
      KWX_CHECK(activations[0].first == "org.test.App" &&
                activations[0].second);
      KWX_CHECK(activations[1].first == "org.test.Launched" &&
                activations[1].second);
      break;
    case 4:
      KWX_CHECK(unlocked);
      break;
    }
  });
  clientThread.join();
}
