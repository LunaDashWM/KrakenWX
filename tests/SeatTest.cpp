#include "WaylandClient.hpp"

#include "krakenwx/wayland/seat/Seat.hpp"

#include <drm_fourcc.h>
#include <linux/input-event-codes.h>
#include <xkbcommon/xkbcommon.h>

#include <string>

using namespace kwx;
using namespace kwx::wayland;
using kwx::test::Client;

namespace {

struct Seen {
  wl_seat *seat = nullptr;
  std::string keymap;
  int rate = 0, delay = 0;
  std::vector<std::uint32_t> enterKeys;
  std::uint32_t depressed = 0;
  std::vector<std::uint32_t> keys;
  int keyboardLeaves = 0;
  std::uint32_t pointerSerial = 0;
  double enterX = 0, motionX = 0;
  std::uint32_t button = 0;
  std::int32_t value120 = 0;
  double axis = 0;
  int pointerFrames = 0;
  int touchDowns = 0, touchUps = 0, touchFrames = 0;
};

Seen *seen(void *data) { return static_cast<Seen *>(data); }

const wl_keyboard_listener kKeyboard = {
    .keymap =
        [](void *data, wl_keyboard *, std::uint32_t, std::int32_t fd,
           std::uint32_t size) {
          void *map = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
          KWX_CHECK(map != MAP_FAILED);
          seen(data)->keymap.assign(static_cast<const char *>(map), size - 1);
          munmap(map, size);
          close(fd);
        },
    .enter =
        [](void *data, wl_keyboard *, std::uint32_t, wl_surface *,
           wl_array *keys) {
          const auto *k = static_cast<const std::uint32_t *>(keys->data);
          seen(data)->enterKeys.assign(k, k + keys->size / sizeof *k);
        },
    .leave = [](void *data, wl_keyboard *, std::uint32_t,
                wl_surface *) { ++seen(data)->keyboardLeaves; },
    .key = [](void *data, wl_keyboard *, std::uint32_t, std::uint32_t,
              std::uint32_t key,
              std::uint32_t) { seen(data)->keys.push_back(key); },
    .modifiers = [](void *data, wl_keyboard *, std::uint32_t,
                    std::uint32_t depressed, std::uint32_t, std::uint32_t,
                    std::uint32_t) { seen(data)->depressed = depressed; },
    .repeat_info =
        [](void *data, wl_keyboard *, std::int32_t rate, std::int32_t delay) {
          seen(data)->rate = rate;
          seen(data)->delay = delay;
        },
};

const wl_pointer_listener kPointer = {
    .enter =
        [](void *data, wl_pointer *, std::uint32_t serial, wl_surface *,
           wl_fixed_t x, wl_fixed_t) {
          seen(data)->pointerSerial = serial;
          seen(data)->enterX = wl_fixed_to_double(x);
        },
    .leave = [](void *, wl_pointer *, std::uint32_t, wl_surface *) {},
    .motion = [](void *data, wl_pointer *, std::uint32_t, wl_fixed_t x,
                 wl_fixed_t) { seen(data)->motionX = wl_fixed_to_double(x); },
    .button = [](void *data, wl_pointer *, std::uint32_t, std::uint32_t,
                 std::uint32_t button,
                 std::uint32_t) { seen(data)->button = button; },
    .axis =
        [](void *data, wl_pointer *, std::uint32_t, std::uint32_t,
           wl_fixed_t value) { seen(data)->axis = wl_fixed_to_double(value); },
    .frame = [](void *data, wl_pointer *) { ++seen(data)->pointerFrames; },
    .axis_source = [](void *, wl_pointer *, std::uint32_t) {},
    .axis_stop = [](void *, wl_pointer *, std::uint32_t, std::uint32_t) {},
    .axis_discrete = [](void *, wl_pointer *, std::uint32_t, std::int32_t) {},
    .axis_value120 = [](void *data, wl_pointer *, std::uint32_t,
                        std::int32_t value) { seen(data)->value120 = value; },
    .axis_relative_direction = [](void *, wl_pointer *, std::uint32_t,
                                  std::uint32_t) {},
#ifdef WL_POINTER_WARP_SINCE_VERSION
    .warp = [](void *, wl_pointer *, wl_fixed_t, wl_fixed_t) {},
#endif
};

const wl_touch_listener kTouch = {
    .down = [](void *data, wl_touch *, std::uint32_t, std::uint32_t,
               wl_surface *, std::int32_t, wl_fixed_t,
               wl_fixed_t) { ++seen(data)->touchDowns; },
    .up = [](void *data, wl_touch *, std::uint32_t, std::uint32_t,
             std::int32_t) { ++seen(data)->touchUps; },
    .motion = [](void *, wl_touch *, std::uint32_t, std::int32_t, wl_fixed_t,
                 wl_fixed_t) {},
    .frame = [](void *data, wl_touch *) { ++seen(data)->touchFrames; },
    .cancel = [](void *, wl_touch *) {},
    .shape = [](void *, wl_touch *, std::int32_t, wl_fixed_t, wl_fixed_t) {},
    .orientation = [](void *, wl_touch *, std::int32_t, wl_fixed_t) {},
};

} // namespace

int main() {
  // Bindings see keysyms with the modifiers held before the key.
  Keyboard standalone;
  KWX_CHECK(standalone.key(KEY_LEFTSHIFT, true).size() == 1);
  KWX_CHECK(standalone.activeModifiers() == Keyboard::Shift);
  KWX_CHECK(standalone.key(KEY_A, true) ==
            std::vector<std::uint32_t>{XKB_KEY_A});
  standalone.key(KEY_A, false);
  standalone.key(KEY_LEFTSHIFT, false);
  KWX_CHECK(standalone.activeModifiers() == 0);
  KWX_CHECK(standalone.setKeymap({"", "", "us,de", "", ""}) &&
            standalone.layoutCount() == 2);
  standalone.setLayout(1);
  KWX_CHECK(standalone.layout() == 1 &&
            standalone.key(KEY_Y, true) ==
                std::vector<std::uint32_t>{XKB_KEY_z});

  auto loop = EventLoop::create();
  auto display = Display::create(*loop);
  auto compositor = Compositor::create(*display, {DRM_FORMAT_ARGB8888});
  auto seat = Seat::create(*display, "seat0");
  KWX_CHECK(compositor && seat);
  seat->setCapabilities(Seat::Pointer | Seat::KeyboardCap | Seat::Touch);
  const auto socket = display->addSocket();

  std::vector<Surface *> surfaces;
  auto added = compositor->newSurface.connect(
      [&](Surface &surface) { surfaces.push_back(&surface); });
  std::vector<Seat::CursorRequest> cursors;
  auto cursorRequested = seat->requestCursor.connect(
      [&](const Seat::CursorRequest &request) { cursors.push_back(request); });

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
            },
        .global_remove = [](void *, wl_registry *, std::uint32_t) {},
    };
    wl_registry_add_listener(
        client.keep(wl_display_get_registry(client.display)), &kRegistry, &s);
    client.roundtrip();
    client.keep(s.seat);
    wl_keyboard_add_listener(client.keep(wl_seat_get_keyboard(s.seat)),
                             &kKeyboard, &s);
    wl_pointer *pointer = client.keep(wl_seat_get_pointer(s.seat));
    wl_pointer_add_listener(pointer, &kPointer, &s);
    wl_touch_add_listener(client.keep(wl_seat_get_touch(s.seat)), &kTouch, &s);
    client.keep(wl_compositor_create_surface(client.compositor));
    wl_surface *cursor =
        client.keep(wl_compositor_create_surface(client.compositor));
    client.roundtrip();
    KWX_CHECK(s.keymap.starts_with("xkb_keymap"));
    KWX_CHECK(s.rate == 25 && s.delay == 600);
    steps.reached(1);

    client.roundtrip();
    KWX_CHECK(s.enterKeys == std::vector<std::uint32_t>{KEY_LEFTSHIFT});
    KWX_CHECK(s.depressed != 0);
    KWX_CHECK(s.keys == std::vector<std::uint32_t>{KEY_A});
    KWX_CHECK(s.enterX == 5 && s.motionX == 7 && s.button == BTN_LEFT);
    KWX_CHECK(s.value120 == 120 && s.axis == 15 && s.pointerFrames >= 2);
    KWX_CHECK(s.touchDowns == 1 && s.touchUps == 1 && s.touchFrames == 2);
    KWX_CHECK(s.rate == 30 && s.delay == 400);
    // A stale serial is ignored; the enter serial sets the cursor.
    wl_pointer_set_cursor(pointer, s.pointerSerial + 1000, cursor, 1, 1);
    wl_pointer_set_cursor(pointer, s.pointerSerial, cursor, 3, 4);
    client.roundtrip();
    steps.reached(2);

    client.roundtrip();
    KWX_CHECK(s.keyboardLeaves == 1);
    // Another keyboard types: its keymap, then the seat's again.
    KWX_CHECK(s.keymap.find("qwertz") != std::string::npos);
    steps.reached(3);
    client.roundtrip();
    KWX_CHECK(s.keymap.find("qwertz") == std::string::npos);
    client.disconnect();
    steps.finished = true;
  });

  Keyboard german;
  steps.serve(*loop, [&](int step) {
    switch (step) {
    case 1: {
      KWX_CHECK(surfaces.size() == 2);
      Surface &window = *surfaces[0];
      Keyboard &keyboard = seat->keyboard();
      keyboard.key(KEY_LEFTSHIFT, true);
      seat->setKeyboardFocus(&window);
      KWX_CHECK(keyboard.key(KEY_A, true) ==
                std::vector<std::uint32_t>{XKB_KEY_A});
      seat->sendKey(1, KEY_A, true);
      seat->setPointerFocus(&window, 5, 6);
      seat->sendPointerMotion(2, 7, 8);
      seat->sendPointerFrame();
      const std::uint32_t serial = seat->sendPointerButton(3, BTN_LEFT, true);
      KWX_CHECK(seat->validatePressSerial(window.client(), serial));
      KWX_CHECK(!seat->validatePressSerial(window.client(), serial + 1));
      seat->sendPointerFrame();
      seat->sendPointerAxis(4, Seat::Axis::Vertical, 15, 120,
                            Seat::AxisSource::Wheel);
      seat->sendPointerFrame();
      seat->sendTouchDown(5, 1, window, 1, 2);
      seat->sendTouchFrame();
      seat->sendTouchUp(6, 1);
      seat->sendTouchFrame();
      seat->setRepeatInfo(30, 400);
      break;
    }
    case 2:
      KWX_CHECK(cursors.size() == 1 && cursors[0].surface == surfaces[1] &&
                cursors[0].hotspotX == 3);
      KWX_CHECK(std::string(surfaces[1]->roleName()) == "wl_pointer");
      seat->setKeyboardFocus(nullptr);
      KWX_CHECK(german.setKeymap({"evdev", "pc105", "de", "", ""}));
      seat->setActiveKeyboard(&german);
      KWX_CHECK(&seat->activeKeyboard() == &german);
      break;
    case 3:
      seat->setActiveKeyboard(nullptr);
      break;
    }
  });
  clientThread.join();
}
