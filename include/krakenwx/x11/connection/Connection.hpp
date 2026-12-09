#pragma once

#include "krakenwx/core/EventLoop.hpp"
#include "krakenwx/core/UniqueFd.hpp"

#include <memory>

#include <xcb/xcb.h>

namespace kwx::x11 {

// The X11 session's connection to Xorg, dispatched by the session's EventLoop.
// Creation fails unless the server has every extension the session needs.
class Connection {
public:
  static std::unique_ptr<Connection> create(EventLoop &loop,
                                            const char *display = nullptr);
  // Over a socket already connected to the server.
  static std::unique_ptr<Connection> create(EventLoop &loop, UniqueFd socket);
  ~Connection();
  Connection(const Connection &) = delete;
  Connection &operator=(const Connection &) = delete;

  xcb_connection_t *native() const { return connection_; }
  xcb_screen_t *screen() const { return screen_; }
  EventLoop &loop() const { return loop_; }

  // Every event, in order; errors too (response type 0).
  Signal<const xcb_generic_event_t &> event;

private:
  Connection(EventLoop &loop, xcb_connection_t *connection,
             xcb_screen_t *screen)
      : loop_(loop), connection_(connection), screen_(screen) {}
  static std::unique_ptr<Connection> open(EventLoop &loop,
                                          xcb_connection_t *native, int screen);
  void readEvents(bool queuedOnly);

  EventLoop &loop_;
  xcb_connection_t *connection_;
  xcb_screen_t *screen_;
  std::unique_ptr<EventLoop::Source> source_;
  Signal<>::Connection flush_;
};

} // namespace kwx::x11
