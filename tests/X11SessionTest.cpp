#include "RootfulXwayland.hpp"

#include "krakenwx/x11/connection/Connection.hpp"
#include "krakenwx/x11/input/Input.hpp"
#include "krakenwx/x11/output/Output.hpp"
#include "krakenwx/x11/wm/WindowManager.hpp"

#include <linux/input-event-codes.h>
#include <xcb/xcb.h>
#include <xcb/xtest.h>
#include <xkbcommon/xkbcommon.h>

#include <algorithm>
#include <chrono>

using namespace kwx;

int main() {
  test::RootfulXwayland server("kwx-x11-session");
  auto loop = EventLoop::create();
  auto connection = x11::Connection::create(*loop, server.connect());
  KWX_CHECK(connection);
  auto run = [&](const auto &done) {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!done() && std::chrono::steady_clock::now() < deadline)
      loop->dispatch(10);
  };

  auto wm = x11::WindowManager::create(*connection);
  KWX_CHECK(wm);
  // Only one window manager and compositor.
  {
    auto other = x11::Connection::create(*loop, server.connect());
    KWX_CHECK(other && !x11::WindowManager::create(*other));
  }

  auto output = x11::Output::create(*connection, *wm);
  KWX_CHECK(output && output->width() == 800 && output->height() == 600);
  KWX_CHECK(!output->monitors().empty());
  auto input = x11::Input::create(*connection);
  KWX_CHECK(input && input->keymap() && input->state());

  // A frame of the screen on the overlay.
  int frames = 0, presented = 0;
  auto framed = output->frame.connect([&] { ++frames; });
  auto onPresented = output->presented.connect(
      [&](const xproto::PresentTarget::Completion &c) {
        presented += c.presented;
      });
  const auto *format = output->formats().find(DRM_FORMAT_XRGB8888);
  KWX_CHECK(format);
  auto screen = output->device().allocate(
      800, 600, DRM_FORMAT_XRGB8888, format->modifiers, gfx::Device::Render);
  KWX_CHECK(screen);
  output->present(gfx::BufferLock(screen), {}, {}, false);
  output->requestFrame();
  run([&] { return frames == 1 && presented == 1; });
  KWX_CHECK(frames == 1 && presented == 1);
  // The overlay is the compositor's, never a client.
  KWX_CHECK(!wm->find(output->overlay()) && wm->windows().empty());

  // A client window, composited.
  xcb_connection_t *client =
      xcb_connect_to_fd(server.connect().release(), nullptr);
  KWX_CHECK(!xcb_connection_has_error(client));
  const xcb_screen_t *root =
      xcb_setup_roots_iterator(xcb_get_setup(client)).data;
  x11::Window *window = nullptr;
  int mapped = 0, unmapped = 0, resized = 0, damaged = 0;
  bool destroyed = false;
  std::vector<Signal<>::Connection> watches;
  Signal<const Region &>::Connection onDamage;
  Signal<const xproto::Window::ConfigureRequest &>::Connection onConfigure;
  auto added = wm->newWindow.connect([&](x11::Window &w) {
    window = &w;
    watches.push_back(w.mapping.connect([&] { ++mapped; }));
    watches.push_back(w.unmapping.connect([&] { ++unmapped; }));
    watches.push_back(w.bufferChanged.connect([&] { ++resized; }));
    watches.push_back(w.destroying.connect([&] { destroyed = true; }));
    onDamage = w.damaged.connect([&](const Region &) { ++damaged; });
    // The window manager grants what the client asks.
    onConfigure = w.requestConfigure.connect(
        [&w](const xproto::Window::ConfigureRequest &r) {
          w.configure(r.x, r.y, r.width, r.height);
        });
  });
  const xcb_window_t id = xcb_generate_id(client);
  const std::uint32_t background = 0xff336699;
  xcb_create_window(client, XCB_COPY_FROM_PARENT, id, root->root, 10, 10, 100,
                    80, 0, XCB_WINDOW_CLASS_INPUT_OUTPUT, root->root_visual,
                    XCB_CW_BACK_PIXEL, &background);
  xcb_map_window(client, id);
  xcb_flush(client);
  run([&] { return mapped == 1; });
  KWX_CHECK(window && window->window() == id && mapped == 1);
  KWX_CHECK(window->buffer() && window->buffer()->dmabuf() &&
            window->buffer()->width() == 100 &&
            window->buffer()->height() == 80);

  // What the client draws is damage.
  const xcb_gcontext_t gc = xcb_generate_id(client);
  const std::uint32_t foreground = 0xffffffff;
  xcb_create_gc(client, gc, id, XCB_GC_FOREGROUND, &foreground);
  const xcb_rectangle_t rect{5, 5, 20, 20};
  xcb_poly_fill_rectangle(client, id, gc, 1, &rect);
  xcb_flush(client);
  run([&] { return damaged > 0; });
  KWX_CHECK(damaged > 0);

  // A resized window gets new storage.
  const std::uint32_t size[] = {200, 150};
  xcb_configure_window(
      client, id, XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, size);
  xcb_flush(client);
  run([&] { return resized == 1; });
  KWX_CHECK(resized == 1 && window->buffer()->width() == 200 &&
            window->buffer()->height() == 150);

  // A dock reserves the top edge; the work area leaves it out.
  int struts = 0;
  watches.push_back(window->strutChanged.connect([&] { ++struts; }));
  auto intern = [&](const char *name) {
    xcb_intern_atom_reply_t *reply = xcb_intern_atom_reply(
        client,
        xcb_intern_atom(client, 0, static_cast<std::uint16_t>(strlen(name)),
                        name),
        nullptr);
    const xcb_atom_t atom = reply->atom;
    free(reply);
    return atom;
  };
  const std::uint32_t strut[] = {0, 0, 30, 0, 0, 0, 0, 0, 0, 799, 0, 0};
  xcb_change_property(client, XCB_PROP_MODE_REPLACE, id,
                      intern("_NET_WM_STRUT_PARTIAL"), XCB_ATOM_CARDINAL, 32,
                      12, strut);
  // The legacy property does not override the partial one.
  const std::uint32_t legacy[] = {5, 0, 0, 0};
  xcb_change_property(client, XCB_PROP_MODE_REPLACE, id,
                      intern("_NET_WM_STRUT"), XCB_ATOM_CARDINAL, 32, 4,
                      legacy);
  xcb_flush(client);
  run([&] { return struts == 1 && window->strut().top == 30; });
  KWX_CHECK(struts == 1 && window->strut().top == 30 &&
            window->strut().topEnd == 799 && window->strut().left == 0);
  wm->setWorkArea(0, 30, 800, 570);
  xcb_flush(connection->native());
  xcb_get_property_reply_t *area = xcb_get_property_reply(
      client,
      xcb_get_property(client, 0, root->root, intern("_NET_WORKAREA"),
                       XCB_ATOM_CARDINAL, 0, 4),
      nullptr);
  KWX_CHECK(area && xcb_get_property_value_length(area) == 16 &&
            static_cast<const std::uint32_t *>(
                xcb_get_property_value(area))[1] == 30);
  free(area);

  // Unredirected it shows without the compositor, then comes back.
  wm->setRedirected(*window, false);
  KWX_CHECK(!window->redirected() && !window->buffer() && unmapped == 1);
  wm->setRedirected(*window, true);
  KWX_CHECK(window->buffer() && mapped == 2);
  output->setVariableRefresh(true);

  // Keys the compositor binds, the pointer and its buttons.
  std::vector<std::uint32_t> bound;
  auto onKey = input->boundKey.connect(
      [&](std::uint32_t, std::uint32_t key, bool pressed) {
        if (pressed)
          bound.push_back(key);
      });
  std::uint32_t button = 0;
  auto onButton = input->pointerButton.connect(
      [&](std::uint32_t, std::uint32_t b, bool pressed) {
        if (pressed)
          button = b;
      });
  int moved = 0;
  auto onMoved = input->pointerMoved.connect([&] { ++moved; });
  KWX_CHECK(input->grabKey(XKB_KEY_a, XCB_MOD_MASK_4));
  auto fake = [&](std::uint8_t type, std::uint8_t detail, std::int16_t px = 0,
                  std::int16_t py = 0) {
    xcb_test_fake_input(client, type, detail, XCB_CURRENT_TIME, root->root, px,
                        py, 0);
  };
  fake(XCB_KEY_PRESS, KEY_LEFTMETA + 8);
  fake(XCB_KEY_PRESS, KEY_A + 8);
  fake(XCB_KEY_RELEASE, KEY_A + 8);
  fake(XCB_KEY_RELEASE, KEY_LEFTMETA + 8);
  // Without the modifier the client gets it.
  fake(XCB_KEY_PRESS, KEY_A + 8);
  fake(XCB_KEY_RELEASE, KEY_A + 8);
  fake(XCB_MOTION_NOTIFY, 0, 30, 40);
  fake(XCB_BUTTON_PRESS, 1);
  fake(XCB_BUTTON_RELEASE, 1);
  xcb_flush(client);
  run([&] { return !bound.empty() && button && input->pointerX() == 30; });
  KWX_CHECK(bound == std::vector<std::uint32_t>{KEY_A});
  KWX_CHECK(button == BTN_LEFT && moved > 0 && input->pointerX() == 30 &&
            input->pointerY() == 40);
  input->ungrabKey(XKB_KEY_a, XCB_MOD_MASK_4);

  // Devices; a property the device lacks is refused.
  const auto devices = input->devices();
  KWX_CHECK(!devices.empty());
  // Xwayland's devices are no libinput touchpads.
  KWX_CHECK(
      std::ranges::none_of(devices, [](const auto &d) { return d.touchpad; }));
  const float speed[] = {0.5f};
  KWX_CHECK(!input->setProperty(devices.front().id, "KrakenWX No Such Property",
                                speed));

  // Unmapped and destroyed.
  xcb_unmap_window(client, id);
  xcb_flush(client);
  run([&] { return unmapped == 2; });
  KWX_CHECK(unmapped == 2 && !window->mapped());
  xcb_destroy_window(client, id);
  xcb_flush(client);
  run([&] { return destroyed; });
  KWX_CHECK(destroyed && !wm->find(id));

  xcb_disconnect(client);
  screen.reset();
  input.reset();
  output.reset();
  wm.reset();
  connection.reset();
}
