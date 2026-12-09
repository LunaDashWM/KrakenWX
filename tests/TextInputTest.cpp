#include "WaylandClient.hpp"

#include "krakenwx/wayland/seat/TextInput.hpp"

#include "input-method-unstable-v2-client-protocol.h"
#include "text-input-unstable-v3-client-protocol.h"
#include "virtual-keyboard-unstable-v1-client-protocol.h"

#include <drm_fourcc.h>
#include <linux/input-event-codes.h>

#include <string>

using namespace kwx;
using namespace kwx::wayland;
using kwx::test::Client;

namespace {

struct Seen {
  int enters = 0;
  std::string preedit;
  std::string committed;
  std::uint32_t doneSerial = 0;
  int activates = 0, deactivates = 0, dones = 0, unavailable = 0;
  std::string surrounding;
  std::uint32_t purpose = 0;
  int rectX = -1, rectHeight = -1;
  int keymapFd = -1;
  std::uint32_t keymapSize = 0;
  std::uint32_t grabbedKey = 0;
  int repeatRate = 0;
};

Seen *seen(void *data) { return static_cast<Seen *>(data); }

const zwp_text_input_v3_listener kText = {
    .enter = [](void *data, zwp_text_input_v3 *,
                wl_surface *) { ++seen(data)->enters; },
    .leave = [](void *, zwp_text_input_v3 *, wl_surface *) {},
    .preedit_string =
        [](void *data, zwp_text_input_v3 *, const char *text, std::int32_t,
           std::int32_t) { seen(data)->preedit = text ? text : ""; },
    .commit_string = [](void *data, zwp_text_input_v3 *,
                        const char *text) { seen(data)->committed = text; },
    .delete_surrounding_text = [](void *, zwp_text_input_v3 *, std::uint32_t,
                                  std::uint32_t) {},
    .done = [](void *data, zwp_text_input_v3 *,
               std::uint32_t serial) { seen(data)->doneSerial = serial; },
#ifdef ZWP_TEXT_INPUT_V3_ACTION_SINCE_VERSION
    .action = [](void *, zwp_text_input_v3 *, std::uint32_t, std::uint32_t) {},
    .language = [](void *, zwp_text_input_v3 *, const char *) {},
    .preedit_hint = [](void *, zwp_text_input_v3 *, std::uint32_t,
                       std::uint32_t, std::uint32_t) {},
#endif
};

const zwp_input_method_v2_listener kMethod = {
    .activate = [](void *data,
                   zwp_input_method_v2 *) { ++seen(data)->activates; },
    .deactivate = [](void *data,
                     zwp_input_method_v2 *) { ++seen(data)->deactivates; },
    .surrounding_text = [](void *data, zwp_input_method_v2 *, const char *text,
                           std::uint32_t,
                           std::uint32_t) { seen(data)->surrounding = text; },
    .text_change_cause = [](void *, zwp_input_method_v2 *, std::uint32_t) {},
    .content_type =
        [](void *data, zwp_input_method_v2 *, std::uint32_t,
           std::uint32_t purpose) { seen(data)->purpose = purpose; },
    .done = [](void *data, zwp_input_method_v2 *) { ++seen(data)->dones; },
    .unavailable = [](void *data,
                      zwp_input_method_v2 *) { ++seen(data)->unavailable; },
};

const zwp_input_popup_surface_v2_listener kPopup = {
    .text_input_rectangle =
        [](void *data, zwp_input_popup_surface_v2 *, std::int32_t x,
           std::int32_t, std::int32_t, std::int32_t height) {
          seen(data)->rectX = x;
          seen(data)->rectHeight = height;
        },
};

const zwp_input_method_keyboard_grab_v2_listener kGrab = {
    .keymap =
        [](void *data, zwp_input_method_keyboard_grab_v2 *, std::uint32_t,
           std::int32_t fd, std::uint32_t size) {
          seen(data)->keymapFd = fd;
          seen(data)->keymapSize = size;
        },
    .key = [](void *data, zwp_input_method_keyboard_grab_v2 *, std::uint32_t,
              std::uint32_t, std::uint32_t key,
              std::uint32_t) { seen(data)->grabbedKey = key; },
    .modifiers = [](void *, zwp_input_method_keyboard_grab_v2 *, std::uint32_t,
                    std::uint32_t, std::uint32_t, std::uint32_t,
                    std::uint32_t) {},
    .repeat_info = [](void *data, zwp_input_method_keyboard_grab_v2 *,
                      std::int32_t rate,
                      std::int32_t) { seen(data)->repeatRate = rate; },
};

} // namespace

int main() {
  auto loop = EventLoop::create();
  auto display = Display::create(*loop);
  auto compositor = Compositor::create(*display, {DRM_FORMAT_ARGB8888});
  auto seat = Seat::create(*display, "seat0");
  auto texts = TextInputManager::create(*display);
  auto methods = InputMethodManager::create(*display);
  auto virtuals = VirtualKeyboardManager::create(*display);
  KWX_CHECK(compositor && seat && texts && methods && virtuals);
  TextInputRelay relay(*seat, *texts, *methods);
  seat->setCapabilities(Seat::KeyboardCap);
  const auto socket = display->addSocket();

  std::vector<Surface *> surfaces;
  auto added = compositor->newSurface.connect(
      [&](Surface &surface) { surfaces.push_back(&surface); });
  int popups = 0;
  auto newPopup = relay.newPopup.connect([&](InputPopup &) { ++popups; });
  std::vector<std::uint32_t> virtualKeys;
  Signal<std::uint32_t, std::uint32_t, bool>::Connection virtualKey;
  auto newVirtual =
      virtuals->newVirtualKeyboard.connect([&](VirtualKeyboard &keyboard) {
        virtualKey = keyboard.key.connect(
            [&](std::uint32_t, std::uint32_t key, bool pressed) {
              if (pressed)
                virtualKeys.push_back(key);
            });
      });

  test::Steps steps;
  Seen s, other;
  std::thread clientThread([&] {
    Client client(socket);
    auto *wlSeat = client.bind<wl_seat>(wl_seat_interface, 9);
    auto *textManager = client.bind<zwp_text_input_manager_v3>(
        zwp_text_input_manager_v3_interface, 1);
    auto *methodManager = client.bind<zwp_input_method_manager_v2>(
        zwp_input_method_manager_v2_interface, 1);
    auto *virtualManager = client.bind<zwp_virtual_keyboard_manager_v1>(
        zwp_virtual_keyboard_manager_v1_interface, 1);
    client.keep(wl_compositor_create_surface(client.compositor));
    wl_surface *candidates =
        client.keep(wl_compositor_create_surface(client.compositor));
    auto *method = client.keep(
        zwp_input_method_manager_v2_get_input_method(methodManager, wlSeat));
    zwp_input_method_v2_add_listener(method, &kMethod, &s);
    auto *second = client.keep(
        zwp_input_method_manager_v2_get_input_method(methodManager, wlSeat));
    zwp_input_method_v2_add_listener(second, &kMethod, &other);
    auto *text = client.keep(
        zwp_text_input_manager_v3_get_text_input(textManager, wlSeat));
    zwp_text_input_v3_add_listener(text, &kText, &s);
    client.roundtrip();
    KWX_CHECK(other.unavailable == 1 && s.unavailable == 0);
    steps.reached(1);

    // The focused field enables; the input method sees it and answers.
    client.roundtrip();
    KWX_CHECK(s.enters == 1);
    zwp_text_input_v3_enable(text);
    zwp_text_input_v3_set_surrounding_text(text, "hello", 5, 5);
    zwp_text_input_v3_set_content_type(text,
                                       ZWP_TEXT_INPUT_V3_CONTENT_HINT_NONE,
                                       ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_EMAIL);
    zwp_text_input_v3_set_cursor_rectangle(text, 10, 20, 1, 15);
    zwp_text_input_v3_commit(text);
    client.roundtrip();
    KWX_CHECK(s.activates == 1 && s.dones == 1 && s.surrounding == "hello" &&
              s.purpose == ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_EMAIL);
    auto *popup = client.keep(
        zwp_input_method_v2_get_input_popup_surface(method, candidates));
    zwp_input_popup_surface_v2_add_listener(popup, &kPopup, &s);
    zwp_input_method_v2_set_preedit_string(method, "ni", 0, 2);
    zwp_input_method_v2_commit_string(method, "你好");
    zwp_input_method_v2_commit(method, 1);
    auto *grab = client.keep(zwp_input_method_v2_grab_keyboard(method));
    zwp_input_method_keyboard_grab_v2_add_listener(grab, &kGrab, &s);
    client.roundtrip();
    KWX_CHECK(s.preedit == "ni" && s.committed == "你好" && s.doneSerial == 1);
    KWX_CHECK(s.rectX == 10 && s.rectHeight == 15);
    KWX_CHECK(s.keymapFd >= 0 && s.repeatRate == 25);
    steps.reached(2);

    // Keys reach the grab; a virtual keyboard types with the same keymap.
    client.roundtrip();
    KWX_CHECK(s.grabbedKey == KEY_A);
    auto *keyboard =
        client.keep(zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(
            virtualManager, wlSeat));
    zwp_virtual_keyboard_v1_keymap(keyboard, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1,
                                   s.keymapFd, s.keymapSize);
    close(s.keymapFd);
    zwp_virtual_keyboard_v1_key(keyboard, 1, KEY_B,
                                WL_KEYBOARD_KEY_STATE_PRESSED);
    zwp_text_input_v3_disable(text);
    zwp_text_input_v3_commit(text);
    client.roundtrip();
    KWX_CHECK(s.deactivates == 1);
    steps.reached(3);

    client.roundtrip();
    client.disconnect();
    steps.finished = true;
  });

  steps.serve(*loop, [&](int step) {
    switch (step) {
    case 1:
      KWX_CHECK(surfaces.size() == 2 && relay.inputMethod() && !relay.active());
      seat->setKeyboardFocus(surfaces[0]);
      break;
    case 2:
      KWX_CHECK(relay.active() && relay.keyboardGrab() && popups == 1);
      KWX_CHECK(relay.active()->current().cursorRectangle ==
                Rect(10, 20, 1, 15));
      relay.keyboardGrab()->sendKey(1, KEY_A, true);
      break;
    case 3:
      KWX_CHECK(virtualKeys == std::vector<std::uint32_t>{KEY_B});
      KWX_CHECK(!relay.active());
      break;
    }
  });
  clientThread.join();
}
