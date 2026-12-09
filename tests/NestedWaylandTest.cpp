#include "Check.hpp"

#include "krakenwx/wayland/platform/wayland/WaylandPlatform.hpp"
#include "krakenwx/wayland/seat/Seat.hpp"
#include "krakenwx/wayland/server/Surface.hpp"
#include "krakenwx/wayland/server/XdgShell.hpp"
#include "krakenwx/wayland/server/protocols/LinuxDmabuf.hpp"

#include <drm_fourcc.h>
#include <linux/input-event-codes.h>

#include <atomic>
#include <chrono>
#include <future>
#include <thread>

using namespace kwx;
using namespace kwx::wayland;

namespace {

// A host compositor made of KrakenWX, on its own thread: it sizes the window,
// shows frames and types into it.
struct Host {
  std::promise<std::string> socket;
  std::atomic<bool> stop{false};
  std::atomic<int> frames{0};
  std::atomic<int> width{0};
  std::atomic<bool> dmabuf{false};

  void run() {
    auto loop = EventLoop::create();
    auto display = Display::create(*loop);
    auto compositor = Compositor::create(*display, {DRM_FORMAT_ARGB8888});
    auto device = gfx::Device::openRenderNode();
    KWX_CHECK(compositor && device);
    // What this GPU allocates by itself (NVIDIA has no linear GBM buffers).
    auto probe =
        device->allocate(16, 16, DRM_FORMAT_ABGR8888, {}, gfx::Device::Render);
    KWX_CHECK(probe && probe->dmabuf());
    gfx::FormatSet formats;
    formats.add(DRM_FORMAT_ABGR8888, probe->dmabuf()->modifier);
    auto dmabufs = LinuxDmabuf::create(*display, device->id(), formats,
                                       [](const auto &) { return true; });
    auto shell = XdgShell::create(*display);
    auto seat = Seat::create(*display, "host");
    KWX_CHECK(dmabufs && shell && seat);
    seat->setCapabilities(Seat::Pointer | Seat::KeyboardCap);
    std::vector<Signal<>::Connection> connections;
    auto toplevels = shell->newToplevel.connect([&](XdgToplevel &t) {
      connections.push_back(t.xdgSurface().initialCommit.connect([&t] {
        XdgToplevelConfigure state;
        state.width = 320;
        state.height = 200;
        t.configure(state);
      }));
      Surface &surface = t.xdgSurface().surface();
      connections.push_back(surface.committed.connect([&, s = &surface] {
        if (!s->buffer())
          return;
        width = s->buffer()->width();
        dmabuf = s->buffer()->dmabuf() != nullptr;
        if (frames++ == 0) {
          seat->setKeyboardFocus(s);
          seat->keyboard().key(KEY_A, true);
          seat->sendKey(1, KEY_A, true);
          seat->setPointerFocus(s, 10, 20);
          seat->sendPointerButton(2, BTN_LEFT, true);
          seat->sendPointerFrame();
        }
        s->sendFrameDone(3);
      }));
    });
    socket.set_value(display->addSocket());
    while (!stop)
      loop->dispatch(10);
  }
};

} // namespace

int main() {
  Host host;
  std::thread hostThread([&] { host.run(); });
  const std::string socket = host.socket.get_future().get();

  auto loop = EventLoop::create();
  auto platform = nested::WaylandPlatform::create(*loop, socket);
  KWX_CHECK(platform);
  std::vector<std::uint32_t> keys;
  std::string keymap;
  Output *focus = nullptr;
  double x = 0, y = 0;
  std::uint32_t button = 0;
  NestedInput &input = platform->input;
  auto onKeymap = input.keymap.connect(
      [&](std::string_view text) { keymap = std::string(text); });
  auto onKey = input.key.connect(
      [&](std::uint32_t, std::uint32_t key, bool) { keys.push_back(key); });
  auto onFocus = input.pointerFocus.connect([&](Output *o) { focus = o; });
  auto onMotion =
      input.pointerMotion.connect([&](std::uint32_t, double px, double py) {
        x = px;
        y = py;
      });
  auto onButton = input.pointerButton.connect(
      [&](std::uint32_t, std::uint32_t b, bool) { button = b; });

  Output *output = nullptr;
  auto added = platform->newOutput.connect([&](Output &o) { output = &o; });
  platform->addOutput(640, 480);
  KWX_CHECK(platform->start() && output);
  // The host chose the size.
  KWX_CHECK(output->modes().front().width == 320 &&
            output->modes().front().height == 200);

  int frames = 0;
  auto framed = output->frame.connect([&] { ++frames; });
  int presented = 0;
  auto onPresented =
      output->presented.connect([&](const Presentation &) { ++presented; });
  const auto *format = output->formats().find(DRM_FORMAT_ABGR8888);
  KWX_CHECK(format);
  auto buffer = platform->device().allocate(
      320, 200, DRM_FORMAT_ABGR8888, format->modifiers, gfx::Device::Render);
  KWX_CHECK(buffer);
  OutputState state;
  state.setEnabled(true);
  state.setMode(output->modes().front());
  state.setBuffer(gfx::BufferLock(buffer), {});
  KWX_CHECK(output->commit(state));
  output->scheduleFrame();

  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while ((frames == 0 || keys.empty() || button == 0) &&
         std::chrono::steady_clock::now() < deadline)
    loop->dispatch(10);
  KWX_CHECK(host.frames >= 1 && host.width == 320 && host.dmabuf);
  KWX_CHECK(frames == 1 && presented == 1);
  KWX_CHECK(!keymap.empty() && keys == std::vector<std::uint32_t>{KEY_A});
  KWX_CHECK(focus == output && x == 10 && y == 20 && button == BTN_LEFT);

  // Another size resizes the window: its buffers have that size.
  OutputState wrong;
  wrong.setBuffer(gfx::BufferLock(buffer), {});
  wrong.setMode({640, 480, 60000, false});
  KWX_CHECK(!output->test(wrong));
  auto bigger = platform->device().allocate(
      640, 480, DRM_FORMAT_ABGR8888, format->modifiers, gfx::Device::Render);
  KWX_CHECK(bigger);
  OutputState resized;
  resized.setMode({640, 480, 60000, false});
  resized.setBuffer(gfx::BufferLock(bigger), {});
  KWX_CHECK(output->commit(resized) && output->modes().front().width == 640);
  const auto resizeDeadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (host.width != 640 && std::chrono::steady_clock::now() < resizeDeadline)
    loop->dispatch(10);
  KWX_CHECK(host.width == 640);
  resized = {};
  wrong = {};
  bigger.reset();

  // Buffers go before the device that allocated them.
  state = {};
  buffer.reset();
  platform.reset();
  host.stop = true;
  hostThread.join();
}
