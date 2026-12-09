#include "Check.hpp"

#include "krakenwx/core/EventLoop.hpp"
#include "krakenwx/wayland/server/Display.hpp"

#include <atomic>
#include <thread>

#include <wayland-client.h>

using namespace kwx;

int main() {
  auto loop = EventLoop::create();
  auto display = wayland::Display::create(*loop);
  KWX_CHECK(display);
  const auto socket = display->addSocket();
  KWX_CHECK(!socket.empty());
  // A name of its own; taken once.
  KWX_CHECK(display->addSocket("kwx-display-test") &&
            !display->addSocket("kwx-display-test"));

  std::atomic<bool> finished = false;
  bool roundtrip = false;
  std::thread client([&] {
    wl_display *connection = wl_display_connect(socket.c_str());
    if (connection) {
      roundtrip = wl_display_roundtrip(connection) >= 0;
      wl_display_disconnect(connection);
    }
    finished = true;
  });
  while (!finished)
    KWX_CHECK(loop->dispatch(100));
  client.join();
  KWX_CHECK(roundtrip);
}
