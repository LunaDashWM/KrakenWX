#include "WaylandClient.hpp"

#include "krakenwx/wayland/seat/DataDevice.hpp"
#include "krakenwx/wayland/seat/SelectionProtocols.hpp"

#include "ext-data-control-v1-client-protocol.h"
#include "primary-selection-unstable-v1-client-protocol.h"

#include <drm_fourcc.h>
#include <linux/input-event-codes.h>

#include <fcntl.h>

#include <atomic>
#include <string>

using namespace kwx;
using namespace kwx::wayland;
using kwx::test::Client;

namespace {

struct Seen {
  wl_seat *seat = nullptr;
  wl_data_device_manager *manager = nullptr;
  wl_data_offer *lastOffer = nullptr;
  std::vector<std::string> offered;
  wl_data_offer *selection = nullptr;
  int selections = 0;
  wl_data_offer *entered = nullptr;
  std::uint32_t enterSerial = 0;
  std::uint32_t sourceActions = 0;
  std::uint32_t offerAction = 0;
  int drops = 0;
  std::string target;
  std::uint32_t sourceAction = 0;
  int cancelled = 0;
  int dropPerformed = 0;
  int finished = 0;
  zwp_primary_selection_device_manager_v1 *primaryManager = nullptr;
  ext_data_control_manager_v1 *controlManager = nullptr;
  void *primaryOffer = nullptr;
  void *controlSelection = nullptr;
  void *controlPrimary = nullptr;
  int controlEvents = 0;
};

Seen *seen(void *data) { return static_cast<Seen *>(data); }

const wl_data_offer_listener kOffer = {
    .offer = [](void *data, wl_data_offer *,
                const char *mime) { seen(data)->offered.emplace_back(mime); },
    .source_actions =
        [](void *data, wl_data_offer *, std::uint32_t actions) {
          seen(data)->sourceActions = actions;
        },
    .action = [](void *data, wl_data_offer *,
                 std::uint32_t action) { seen(data)->offerAction = action; },
};

const wl_data_device_listener kDevice = {
    .data_offer =
        [](void *data, wl_data_device *, wl_data_offer *offer) {
          seen(data)->lastOffer = offer;
          seen(data)->offered.clear();
          wl_data_offer_add_listener(offer, &kOffer, data);
        },
    .enter =
        [](void *data, wl_data_device *, std::uint32_t serial, wl_surface *,
           wl_fixed_t, wl_fixed_t, wl_data_offer *offer) {
          seen(data)->entered = offer;
          seen(data)->enterSerial = serial;
        },
    .leave = [](void *, wl_data_device *) {},
    .motion = [](void *, wl_data_device *, std::uint32_t, wl_fixed_t,
                 wl_fixed_t) {},
    .drop = [](void *data, wl_data_device *) { ++seen(data)->drops; },
    .selection =
        [](void *data, wl_data_device *, wl_data_offer *offer) {
          if (seen(data)->selection)
            wl_data_offer_destroy(seen(data)->selection);
          seen(data)->selection = offer;
          ++seen(data)->selections;
        },
};

const wl_data_source_listener kSource = {
    .target = [](void *data, wl_data_source *,
                 const char *mime) { seen(data)->target = mime ? mime : ""; },
    .send =
        [](void *, wl_data_source *, const char *mime, std::int32_t fd) {
          const std::string text = std::string("data:") + mime;
          KWX_CHECK(write(fd, text.data(), text.size()) ==
                    static_cast<ssize_t>(text.size()));
          close(fd);
        },
    .cancelled = [](void *data, wl_data_source *) { ++seen(data)->cancelled; },
    .dnd_drop_performed = [](void *data,
                             wl_data_source *) { ++seen(data)->dropPerformed; },
    .dnd_finished = [](void *data,
                       wl_data_source *) { ++seen(data)->finished; },
    .action = [](void *data, wl_data_source *,
                 std::uint32_t action) { seen(data)->sourceAction = action; },
};

template <typename Request> std::string read(Client &client, Request request) {
  int fds[2];
  KWX_CHECK(pipe2(fds, O_CLOEXEC) == 0);
  request(fds[1]);
  close(fds[1]);
  client.roundtrip();
  std::string text(64, '\0');
  const ssize_t n = ::read(fds[0], text.data(), text.size());
  close(fds[0]);
  text.resize(n > 0 ? static_cast<std::size_t>(n) : 0);
  return text;
}

std::string receive(Client &client, wl_data_offer *offer, const char *mime) {
  return read(client, [&](int fd) { wl_data_offer_receive(offer, mime, fd); });
}

void writeMime(const char *mime, std::int32_t fd) {
  const std::string text = std::string("data:") + mime;
  KWX_CHECK(write(fd, text.data(), text.size()) ==
            static_cast<ssize_t>(text.size()));
  close(fd);
}

const zwp_primary_selection_offer_v1_listener kPrimaryOffer = {
    .offer = [](void *, zwp_primary_selection_offer_v1 *, const char *) {},
};
const zwp_primary_selection_device_v1_listener kPrimaryDevice = {
    .data_offer =
        [](void *data, zwp_primary_selection_device_v1 *,
           zwp_primary_selection_offer_v1 *offer) {
          zwp_primary_selection_offer_v1_add_listener(offer, &kPrimaryOffer,
                                                      data);
        },
    .selection =
        [](void *data, zwp_primary_selection_device_v1 *,
           zwp_primary_selection_offer_v1 *offer) {
          if (seen(data)->primaryOffer)
            zwp_primary_selection_offer_v1_destroy(
                static_cast<zwp_primary_selection_offer_v1 *>(
                    seen(data)->primaryOffer));
          seen(data)->primaryOffer = offer;
        },
};
const zwp_primary_selection_source_v1_listener kPrimarySource = {
    .send = [](void *, zwp_primary_selection_source_v1 *, const char *mime,
               std::int32_t fd) { writeMime(mime, fd); },
    .cancelled = [](void *, zwp_primary_selection_source_v1 *) {},
};
const ext_data_control_offer_v1_listener kControlOffer = {
    .offer = [](void *, ext_data_control_offer_v1 *, const char *) {},
};
const ext_data_control_device_v1_listener kControlDevice = {
    .data_offer =
        [](void *data, ext_data_control_device_v1 *,
           ext_data_control_offer_v1 *offer) {
          ext_data_control_offer_v1_add_listener(offer, &kControlOffer, data);
        },
    .selection =
        [](void *data, ext_data_control_device_v1 *,
           ext_data_control_offer_v1 *offer) {
          if (seen(data)->controlSelection)
            ext_data_control_offer_v1_destroy(
                static_cast<ext_data_control_offer_v1 *>(
                    seen(data)->controlSelection));
          seen(data)->controlSelection = offer;
          ++seen(data)->controlEvents;
        },
    .finished = [](void *, ext_data_control_device_v1 *) {},
    .primary_selection =
        [](void *data, ext_data_control_device_v1 *,
           ext_data_control_offer_v1 *offer) {
          if (seen(data)->controlPrimary)
            ext_data_control_offer_v1_destroy(
                static_cast<ext_data_control_offer_v1 *>(
                    seen(data)->controlPrimary));
          seen(data)->controlPrimary = offer;
          ++seen(data)->controlEvents;
        },
};
const ext_data_control_source_v1_listener kControlSource = {
    .send = [](void *, ext_data_control_source_v1 *, const char *mime,
               std::int32_t fd) { writeMime(mime, fd); },
    .cancelled = [](void *, ext_data_control_source_v1 *) {},
};

} // namespace

int main() {
  auto loop = EventLoop::create();
  auto display = Display::create(*loop);
  auto compositor = Compositor::create(*display, {DRM_FORMAT_ARGB8888});
  auto seat = Seat::create(*display, "seat0");
  auto manager = DataDeviceManager::create(*display);
  auto primary = PrimarySelectionManager::create(*display);
  auto control = DataControlManager::create(*display);
  KWX_CHECK(primary && control);
  KWX_CHECK(compositor && seat && manager);
  seat->setCapabilities(Seat::Pointer | Seat::KeyboardCap);
  const auto socket = display->addSocket();

  std::vector<Surface *> surfaces;
  auto added = compositor->newSurface.connect(
      [&](Surface &surface) { surfaces.push_back(&surface); });
  Drag *started = nullptr;
  auto dragStarted =
      manager->dragStarted.connect([&](Drag &drag) { started = &drag; });
  int dragsEnded = 0;
  Signal<>::Connection dragEnded;
  std::atomic<std::uint32_t> pressSerial = 0;

  test::Steps steps;
  Seen s;
  std::thread clientThread([&] {
    Client client(socket);
    static const wl_registry_listener kRegistry = {
        .global =
            [](void *data, wl_registry *registry, std::uint32_t name,
               const char *interface, std::uint32_t) {
              if (std::strcmp(interface, wl_seat_interface.name) == 0)
                seen(data)->seat = static_cast<wl_seat *>(
                    wl_registry_bind(registry, name, &wl_seat_interface, 9));
              if (std::strcmp(interface,
                              wl_data_device_manager_interface.name) == 0)
                seen(data)->manager =
                    static_cast<wl_data_device_manager *>(wl_registry_bind(
                        registry, name, &wl_data_device_manager_interface, 3));
              if (std::strcmp(
                      interface,
                      zwp_primary_selection_device_manager_v1_interface.name) ==
                  0)
                seen(data)->primaryManager =
                    static_cast<zwp_primary_selection_device_manager_v1 *>(
                        wl_registry_bind(
                            registry, name,
                            &zwp_primary_selection_device_manager_v1_interface,
                            1));
              if (std::strcmp(interface,
                              ext_data_control_manager_v1_interface.name) == 0)
                seen(data)->controlManager =
                    static_cast<ext_data_control_manager_v1 *>(wl_registry_bind(
                        registry, name, &ext_data_control_manager_v1_interface,
                        1));
            },
        .global_remove = [](void *, wl_registry *, std::uint32_t) {},
    };
    wl_registry_add_listener(
        client.keep(wl_display_get_registry(client.display)), &kRegistry, &s);
    client.roundtrip();
    client.keep(s.seat);
    client.keep(s.manager);
    wl_data_device *device =
        client.keep(wl_data_device_manager_get_data_device(s.manager, s.seat));
    wl_data_device_add_listener(device, &kDevice, &s);
    client.keep(s.primaryManager);
    client.keep(s.controlManager);
    auto *primaryDevice =
        client.keep(zwp_primary_selection_device_manager_v1_get_device(
            s.primaryManager, s.seat));
    zwp_primary_selection_device_v1_add_listener(primaryDevice, &kPrimaryDevice,
                                                 &s);
    auto *controlDevice = client.keep(
        ext_data_control_manager_v1_get_data_device(s.controlManager, s.seat));
    ext_data_control_device_v1_add_listener(controlDevice, &kControlDevice, &s);
    wl_surface *window =
        client.keep(wl_compositor_create_surface(client.compositor));
    client.keep(wl_compositor_create_surface(client.compositor));
    wl_surface *icon =
        client.keep(wl_compositor_create_surface(client.compositor));
    client.roundtrip();
    steps.reached(1);

    // Copy, then paste through a pipe.
    client.roundtrip();
    KWX_CHECK(s.selections == 1 && !s.selection);
    wl_data_source *copied =
        client.keep(wl_data_device_manager_create_data_source(s.manager));
    wl_data_source_add_listener(copied, &kSource, &s);
    wl_data_source_offer(copied, "text/plain");
    wl_data_source_offer(copied, "text/plain");
    wl_data_device_set_selection(device, copied, pressSerial);
    client.roundtrip();
    KWX_CHECK(s.selections == 2 && s.selection == s.lastOffer &&
              s.offered == std::vector<std::string>{"text/plain"});
    KWX_CHECK(receive(client, s.selection, "text/plain") == "data:text/plain");
    // Clipboard managers see it without focus.
    KWX_CHECK(s.controlEvents == 3 && s.controlSelection && !s.controlPrimary);
    KWX_CHECK(
        read(client, [&](int fd) {
          ext_data_control_offer_v1_receive(
              static_cast<ext_data_control_offer_v1 *>(s.controlSelection),
              "text/plain", fd);
        }) == "data:text/plain");
    steps.reached(2);

    // Drag from the window with an icon.
    wl_data_source *dragged =
        client.keep(wl_data_device_manager_create_data_source(s.manager));
    wl_data_source_add_listener(dragged, &kSource, &s);
    wl_data_source_offer(dragged, "text/uri-list");
    wl_data_source_set_actions(dragged,
                               WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY |
                                   WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE);
    wl_data_device_start_drag(device, dragged, window, icon, pressSerial);
    wl_surface_offset(icon, -3, -4);
    wl_surface_commit(icon);
    client.roundtrip();
    steps.reached(3);

    client.roundtrip();
    KWX_CHECK(s.entered && s.entered == s.lastOffer &&
              s.offered == std::vector<std::string>{"text/uri-list"});
    KWX_CHECK(s.sourceActions == (WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY |
                                  WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE));
    wl_data_offer_accept(s.entered, s.enterSerial, "text/uri-list");
    wl_data_offer_set_actions(s.entered,
                              WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY |
                                  WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE,
                              WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE);
    client.roundtrip();
    KWX_CHECK(s.target == "text/uri-list");
    KWX_CHECK(s.offerAction == WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE &&
              s.sourceAction == WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE);
    steps.reached(4);

    client.roundtrip();
    KWX_CHECK(s.drops == 1 && s.dropPerformed == 1 && s.cancelled == 0);
    KWX_CHECK(receive(client, s.entered, "text/uri-list") ==
              "data:text/uri-list");
    wl_data_offer_finish(s.entered);
    wl_data_offer_destroy(s.entered);
    // Clearing the selection cancels the copied source.
    wl_data_device_set_selection(device, nullptr, pressSerial);
    client.roundtrip();
    KWX_CHECK(s.finished == 1 && s.cancelled == 1 && !s.selection);
    steps.reached(5);

    // Primary selection, then a clipboard manager takes the clipboard.
    auto *selected =
        client.keep(zwp_primary_selection_device_manager_v1_create_source(
            s.primaryManager));
    zwp_primary_selection_source_v1_add_listener(selected, &kPrimarySource, &s);
    zwp_primary_selection_source_v1_offer(selected, "text/plain;charset=utf-8");
    zwp_primary_selection_device_v1_set_selection(primaryDevice, selected,
                                                  pressSerial);
    client.roundtrip();
    KWX_CHECK(s.primaryOffer && s.controlPrimary);
    KWX_CHECK(
        read(client, [&](int fd) {
          zwp_primary_selection_offer_v1_receive(
              static_cast<zwp_primary_selection_offer_v1 *>(s.primaryOffer),
              "text/plain;charset=utf-8", fd);
        }) == "data:text/plain;charset=utf-8");
    auto *managed = client.keep(
        ext_data_control_manager_v1_create_data_source(s.controlManager));
    ext_data_control_source_v1_add_listener(managed, &kControlSource, &s);
    ext_data_control_source_v1_offer(managed, "x/managed");
    ext_data_control_device_v1_set_selection(controlDevice, managed);
    client.roundtrip();
    KWX_CHECK(s.selection &&
              receive(client, s.selection, "x/managed") == "data:x/managed");
    steps.reached(6);

    client.roundtrip();
    if (s.selection)
      wl_data_offer_destroy(s.selection);
    zwp_primary_selection_offer_v1_destroy(
        static_cast<zwp_primary_selection_offer_v1 *>(s.primaryOffer));
    for (void *offer : {s.controlSelection, s.controlPrimary})
      ext_data_control_offer_v1_destroy(
          static_cast<ext_data_control_offer_v1 *>(offer));
    client.disconnect();
    steps.finished = true;
  });

  steps.serve(*loop, [&](int step) {
    switch (step) {
    case 1:
      KWX_CHECK(surfaces.size() == 3);
      seat->setKeyboardFocus(surfaces[0]);
      seat->setPointerFocus(surfaces[0], 1, 1);
      pressSerial = seat->sendPointerButton(1, BTN_LEFT, true);
      break;
    case 2:
      KWX_CHECK(seat->selection() &&
                seat->selection()->mimeTypes() ==
                    std::vector<std::string>{"text/plain"});
      break;
    case 3:
      KWX_CHECK(started && manager->drag(*seat) == started);
      KWX_CHECK(started->icon() == surfaces[2] && started->iconX() == -3 &&
                started->iconY() == -4);
      KWX_CHECK(!seat->pointerFocus());
      KWX_CHECK(std::string(surfaces[2]->roleName()) == "wl_data_device-icon");
      dragEnded = started->ended.connect([&] { ++dragsEnded; });
      started->setFocus(surfaces[1], 1, 2);
      break;
    case 4:
      started->drop(5);
      KWX_CHECK(dragsEnded == 1 && !manager->drag(*seat));
      break;
    case 5:
      KWX_CHECK(!seat->selection());
      break;
    case 6:
      KWX_CHECK(seat->primarySelection() && seat->selection() &&
                seat->selection()->mimeTypes() ==
                    std::vector<std::string>{"x/managed"});
      break;
    }
  });
  clientThread.join();
}
