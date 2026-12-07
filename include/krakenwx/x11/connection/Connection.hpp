#pragma once

#include "krakenwx/core/EventLoop.hpp"

#include <memory>

#include <xcb/xcb.h>

namespace kwx::x11 {

// The X11 session's connection to Xorg, dispatched by the session's EventLoop.
// Creation fails unless the server has every extension the session needs.
class Connection {
public:
  static std::unique_ptr<Connection> create(EventLoop &loop,
                                            const char *display = nullptr);
  ~Connection();
  Connection(const Connection &) = delete;
  Connection &operator=(const Connection &) = delete;

  xcb_connection_t *native() const { return connection_; }
  xcb_screen_t *screen() const { return screen_; }

  Signal<const xcb_generic_event_t &> event;

private:
  Connection(xcb_connection_t *connection, xcb_screen_t *screen)
      : connection_(connection), screen_(screen) {}
  void readEvents();

  xcb_connection_t *connection_;
  xcb_screen_t *screen_;
  std::unique_ptr<EventLoop::Source> source_;
  Signal<>::Connection flush_;
};

} // namespace kwx::x11
