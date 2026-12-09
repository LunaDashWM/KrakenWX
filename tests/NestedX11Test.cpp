#include "Check.hpp"

#include "krakenwx/wayland/backend/x11/X11Backend.hpp"
#include "krakenwx/wayland/seat/Seat.hpp"
#include "krakenwx/wayland/server/Surface.hpp"
#include "krakenwx/wayland/server/XdgShell.hpp"
#include "krakenwx/wayland/server/protocols/LinuxDmabuf.hpp"

#include <drm_fourcc.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#include <xcb/xcb.h>
#include <xcb/xtest.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <future>
#include <thread>

using namespace kwx;
using namespace kwx::wayland;

extern char **environ;

namespace {

// A KrakenWX compositor on its own thread for a rootful Xwayland to run in.
struct Host {
  std::promise<std::string> socket;
  std::atomic<bool> stop{false};

  void run() {
    auto loop = EventLoop::create();
    auto display = Display::create(*loop);
    auto compositor = Compositor::create(
        *display, {DRM_FORMAT_ARGB8888, DRM_FORMAT_XRGB8888});
    auto device = gfx::Device::openRenderNode();
    KWX_CHECK(compositor && device);
    gfx::FormatSet formats;
    for (const std::uint32_t format :
         {DRM_FORMAT_ARGB8888, DRM_FORMAT_XRGB8888, DRM_FORMAT_ABGR8888,
          DRM_FORMAT_XBGR8888})
      if (auto probe =
              device->allocate(16, 16, format, {}, gfx::Device::Render))
        formats.add(format, probe->dmabuf()->modifier);
    auto dmabufs = LinuxDmabuf::create(*display, device->id(), formats,
                                       [](const auto &) { return true; });
    auto shell = XdgShell::create(*display);
    auto seat = Seat::create(*display, "host");
    KWX_CHECK(dmabufs && shell && seat);
    seat->setCapabilities(Seat::Pointer | Seat::KeyboardCap);
    std::vector<Signal<>::Connection> connections;
    auto toplevels = shell->newToplevel.connect([&](XdgToplevel &t) {
      connections.push_back(
          t.xdgSurface().initialCommit.connect([&t] { t.configure({}); }));
      Surface &surface = t.xdgSurface().surface();
      connections.push_back(
          surface.committed.connect([s = &surface] { s->sendFrameDone(0); }));
    });
    socket.set_value(display->addSocket());
    while (!stop)
      loop->dispatch(5);
  }
};

UniqueFd connectTo(const sockaddr_un &address) {
  UniqueFd fd(::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0));
  KWX_CHECK(::connect(fd.get(), reinterpret_cast<const sockaddr *>(&address),
                      sizeof address) == 0);
  return fd;
}

} // namespace

int main() {
  Host host;
  std::thread hostThread([&] { host.run(); });
  const std::string waylandSocket = host.socket.get_future().get();

  // Xwayland listens only on this socket, in the private runtime directory.
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  const std::string path =
      std::string(std::getenv("XDG_RUNTIME_DIR")) + "/kwx-nested-x11";
  std::strncpy(address.sun_path, path.c_str(), sizeof address.sun_path - 1);
  unlink(path.c_str());
  UniqueFd listener(::socket(AF_UNIX, SOCK_STREAM, 0));
  KWX_CHECK(::bind(listener.get(), reinterpret_cast<sockaddr *>(&address),
                   sizeof address) == 0 &&
            ::listen(listener.get(), 8) == 0);
  int ready[2];
  KWX_CHECK(pipe(ready) == 0);
  const std::string listenFd = std::to_string(listener.get());
  const std::string displayFd = std::to_string(ready[1]);
  std::vector<std::string> env;
  for (char **e = environ; *e; ++e)
    if (std::strncmp(*e, "WAYLAND_DISPLAY=", 16) != 0)
      env.emplace_back(*e);
  env.push_back("WAYLAND_DISPLAY=" + waylandSocket);
  std::vector<char *> envp;
  for (auto &e : env)
    envp.push_back(e.data());
  envp.push_back(nullptr);
  const char *argv[] = {"Xwayland",
                        ":97",
                        "-geometry",
                        "800x600",
                        "-nolock",
                        "-nolisten",
                        "tcp",
                        "-nolisten",
                        "unix",
                        "-nolisten",
                        "local",
                        "-listenfd",
                        listenFd.c_str(),
                        "-displayfd",
                        displayFd.c_str(),
                        nullptr};
  const pid_t xwayland = fork();
  if (xwayland == 0) {
    execvpe("Xwayland", const_cast<char **>(argv), envp.data());
    _exit(127);
  }
  close(ready[1]);
  pollfd wait{ready[0], POLLIN, 0};
  char number[16] = {};
  KWX_CHECK(poll(&wait, 1, 10000) == 1 && read(ready[0], number, 15) > 0);
  close(ready[0]);

  auto loop = EventLoop::create();
  auto backend = nested::X11Backend::create(*loop, connectTo(address));
  KWX_CHECK(backend);
  xcb_connection_t *control =
      xcb_connect_to_fd(connectTo(address).release(), nullptr);
  KWX_CHECK(!xcb_connection_has_error(control));
  const xcb_window_t root =
      xcb_setup_roots_iterator(xcb_get_setup(control)).data->root;

  std::string keymap;
  std::vector<std::uint32_t> keys;
  Output *focus = nullptr;
  double x = 0, y = 0;
  std::uint32_t button = 0;
  NestedInput &input = backend->input;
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
  auto added = backend->newOutput.connect([&](Output &o) { output = &o; });
  backend->addOutput(320, 200);
  KWX_CHECK(backend->start() && output && !keymap.empty());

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
  auto buffer = backend->device().allocate(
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
  KWX_CHECK(!output->test(state));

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
  backend.reset();
  xcb_disconnect(control);
  kill(xwayland, SIGTERM);
  waitpid(xwayland, nullptr, 0);
  unlink(path.c_str());
  host.stop = true;
  hostThread.join();
}
