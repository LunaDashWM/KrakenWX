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

bool Display::addSocket(const std::string &name) {
  return wl_display_add_socket(display_, name.c_str()) == 0;
}

wl_client *Display::addClient(UniqueFd fd) {
  wl_client *client = wl_client_create(display_, fd.get());
  if (client)
    fd.release();
  return client;
}

void Display::setGlobalFilter(GlobalFilter filter) {
  filter_ = std::move(filter);
  updateFilter();
}

void Display::setGlobalOwner(const wl_global *global, const wl_client *client) {
  if (client)
    owners_[global] = client;
  else
    owners_.erase(global);
  updateFilter();
}

void Display::updateFilter() {
  if (!filter_ && owners_.empty()) {
    wl_display_set_global_filter(display_, nullptr, nullptr);
    return;
  }
  wl_display_set_global_filter(
      display_,
      [](const wl_client *client, const wl_global *global, void *data) {
        const auto *self = static_cast<const Display *>(data);
        if (const auto it = self->owners_.find(global);
            it != self->owners_.end())
          return it->second == client;
        return !self->filter_ || self->filter_(client, global);
      },
      this);
}

} // namespace kwx::wayland
