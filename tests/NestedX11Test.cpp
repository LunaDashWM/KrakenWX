#include "RootfulXwayland.hpp"

#include "krakenwx/wayland/platform/x11/X11Platform.hpp"

#include <linux/input-event-codes.h>
#include <xcb/xcb.h>
#include <xcb/xtest.h>

#include <chrono>

using namespace kwx;
using namespace kwx::wayland;

int main() {
  test::RootfulXwayland server("kwx-nested-x11");
  auto loop = EventLoop::create();
  auto platform = nested::X11Platform::create(*loop, server.connect());
  KWX_CHECK(platform);
  xcb_connection_t *control =
      xcb_connect_to_fd(server.connect().release(), nullptr);
  KWX_CHECK(!xcb_connection_has_error(control));
  const xcb_window_t root =
      xcb_setup_roots_iterator(xcb_get_setup(control)).data->root;

  std::string keymap;
  std::vector<std::uint32_t> keys;
  Output *focus = nullptr;
  double x = 0, y = 0;
  std::uint32_t button = 0;
  NestedInput &input = platform->input;
  auto onKeymap = input.keymap.connect(
      [&](std::string_view text) { keymap = std::string(text); });
  auto onKey =
      input.key.connect([&](std::uint32_t, std::uint32_t key, bool pressed) {
        if (pressed)
          keys.push_back(key);
      });
  auto onFocus = input.pointerFocus.connect([&](Output *o) { focus = o; });
  auto onMotion =
      input.pointerMotion.connect([&](std::uint32_t, double px, double py) {
        x = px;
        y = py;
      });
  auto onButton = input.pointerButton.connect(
      [&](std::uint32_t, std::uint32_t b, bool pressed) {
        if (pressed)
          button = b;
      });

  Output *output = nullptr;
  auto added = platform->newOutput.connect([&](Output &o) { output = &o; });
  platform->addOutput(320, 200);
  KWX_CHECK(platform->start() && output && !keymap.empty());

  auto run = [&](const auto &done) {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!done() && std::chrono::steady_clock::now() < deadline)
      loop->dispatch(10);
  };

  // A frame through DRI3 and Present.
  int frames = 0, presented = 0;
  auto framed = output->frame.connect([&] { ++frames; });
  auto onPresented = output->presented.connect(
      [&](const Presentation &p) { presented += p.presented; });
  const auto *format = output->formats().find(DRM_FORMAT_ARGB8888);
  KWX_CHECK(format);
  auto buffer = platform->device().allocate(
      320, 200, DRM_FORMAT_ARGB8888, format->modifiers, gfx::Device::Render);
  KWX_CHECK(buffer);
  OutputState state;
  state.setEnabled(true);
  state.setMode(output->modes().front());
  state.setBuffer(gfx::BufferLock(buffer), {});
  KWX_CHECK(output->commit(state));
  output->scheduleFrame();
  run([&] { return frames == 1 && presented == 1; });
  KWX_CHECK(frames == 1 && presented == 1);
  // A frame request with nothing presented waits for the next vblank.
  output->scheduleFrame();
  run([&] { return frames == 2; });
  KWX_CHECK(frames == 2);

  // Input through XTEST: the pointer enters the window, which then has focus.
  xcb_test_fake_input(control, XCB_MOTION_NOTIFY, 0, XCB_CURRENT_TIME, root, 10,
                      20, 0);
  xcb_test_fake_input(control, XCB_BUTTON_PRESS, 1, XCB_CURRENT_TIME, root, 0,
                      0, 0);
  xcb_test_fake_input(control, XCB_BUTTON_RELEASE, 1, XCB_CURRENT_TIME, root, 0,
                      0, 0);
  xcb_test_fake_input(control, XCB_KEY_PRESS, KEY_A + 8, XCB_CURRENT_TIME, root,
                      0, 0, 0);
  xcb_test_fake_input(control, XCB_KEY_RELEASE, KEY_A + 8, XCB_CURRENT_TIME,
                      root, 0, 0, 0);
  xcb_flush(control);
  run([&] { return focus && button && !keys.empty(); });
  KWX_CHECK(focus == output && x == 10 && y == 20);
  KWX_CHECK(button == BTN_LEFT && keys == std::vector<std::uint32_t>{KEY_A});

  // The window manager's size wins: the output asks to be configured again.
  auto *tree =
      xcb_query_tree_reply(control, xcb_query_tree(control, root), nullptr);
  KWX_CHECK(tree && tree->children_len >= 1);
  const xcb_window_t window =
      xcb_query_tree_children(tree)[tree->children_len - 1];
  std::free(tree);
  int reconfigured = 0;
  auto onConfigure =
      output->needsConfiguration.connect([&] { ++reconfigured; });
  const std::uint32_t size[] = {400, 300};
  xcb_configure_window(control, window,
                       XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT,
                       size);
  xcb_flush(control);
  run([&] { return reconfigured == 1; });
  KWX_CHECK(reconfigured == 1 && output->modes().front().width == 400 &&
            output->modes().front().height == 300);
  OutputState stale;
  stale.setBuffer(gfx::BufferLock(buffer), {});
  KWX_CHECK(!output->test(stale));
  // Committing another size resizes the window, without asking back.
  KWX_CHECK(output->commit(state) && output->modes().front().width == 320);
  for (int i = 0; i < 10; ++i)
    loop->dispatch(10);
  auto *geometry = xcb_get_geometry_reply(
      control, xcb_get_geometry(control, window), nullptr);
  KWX_CHECK(geometry && geometry->width == 320 && geometry->height == 200);
  std::free(geometry);
  for (int i = 0; i < 10; ++i)
    loop->dispatch(10);
  KWX_CHECK(reconfigured == 1);

  // Closing the window removes the output.
  bool gone = false;
  auto onGone = output->destroying.connect([&] { gone = true; });
  auto atom = [&](const char *name) {
    auto *reply = xcb_intern_atom_reply(
        control,
        xcb_intern_atom(control, 0,
                        static_cast<std::uint16_t>(std::strlen(name)), name),
        nullptr);
    const xcb_atom_t value = reply->atom;
    std::free(reply);
    return value;
  };
  xcb_client_message_event_t close{};
  close.response_type = XCB_CLIENT_MESSAGE;
  close.format = 32;
  close.window = window;
  close.type = atom("WM_PROTOCOLS");
  close.data.data32[0] = atom("WM_DELETE_WINDOW");
  xcb_send_event(control, 0, window, XCB_EVENT_MASK_NO_EVENT,
                 reinterpret_cast<const char *>(&close));
  xcb_flush(control);
  run([&] { return gone; });
  KWX_CHECK(gone && !focus);

  // Buffers go before the device that allocated them.
  state = {};
  buffer.reset();
  platform.reset();
  xcb_disconnect(control);
}
