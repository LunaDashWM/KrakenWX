#pragma once

#include "krakenwx/core/EventLoop.hpp"

#include <memory>
#include <string>

struct wl_display;

namespace kwx::wayland {

// The Wayland display of the session, dispatched by the session's EventLoop.
class Display {
public:
  static std::unique_ptr<Display> create(EventLoop &loop);
  ~Display();
  Display(const Display &) = delete;
  Display &operator=(const Display &) = delete;

  wl_display *native() const { return display_; }

  // Opens a listening socket in XDG_RUNTIME_DIR; returns its name, or an empty
  // string on failure.
  std::string addSocket();

private:
  explicit Display(wl_display *display) : display_(display) {}

  wl_display *display_;
  std::unique_ptr<EventLoop::Source> source_;
  Signal<>::Connection flush_;
};

} // namespace kwx::wayland
