#include "krakenwx/wayland/server/Display.hpp"

#include <wayland-server-core.h>

namespace kwx::wayland {

std::unique_ptr<Display> Display::create(EventLoop &loop) {
  wl_display *native = wl_display_create();
  if (!native)
    return nullptr;
  std::unique_ptr<Display> display(new Display(loop, native));
  wl_event_loop *events = wl_display_get_event_loop(native);
  display->source_ = loop.watch(
      wl_event_loop_get_fd(events), EventLoop::Readable,
      [events](std::uint32_t) { wl_event_loop_dispatch(events, 0); });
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

wl_client *Display::addClient(UniqueFd fd) {
  wl_client *client = wl_client_create(display_, fd.get());
  if (client)
    fd.release();
  return client;
}

void Display::setGlobalFilter(GlobalFilter filter) {
  filter_ = std::move(filter);
  wl_display_set_global_filter(
      display_,
      filter_ ? +[](const wl_client *client, const wl_global *global,
                    void *data) {
        return static_cast<Display *>(data)->filter_(client, global);
      }
              : nullptr,
      this);
}

} // namespace kwx::wayland
