#include "krakenwx/wayland/server/Display.hpp"

#include <wayland-server-core.h>

namespace kwx::wayland {

std::unique_ptr<Display> Display::create(EventLoop &loop) {
  wl_display *native = wl_display_create();
  if (!native)
    return nullptr;
  std::unique_ptr<Display> display(new Display(native));
  wl_event_loop *events = wl_display_get_event_loop(native);
  display->source_ = loop.watch(wl_event_loop_get_fd(events),
                                EventLoop::Readable, [events](std::uint32_t) {
                                  wl_event_loop_dispatch(events, 0);
                                });
  if (!display->source_)
    return nullptr;
  display->flush_ =
      loop.beforeWait.connect([native] { wl_display_flush_clients(native); });
  return display;
}

Display::~Display() {
  flush_.disconnect();
  source_.reset();
  wl_display_destroy_clients(display_);
  wl_display_destroy(display_);
}

std::string Display::addSocket() {
  const char *name = wl_display_add_socket_auto(display_);
  return name ? name : "";
}

} // namespace kwx::wayland
