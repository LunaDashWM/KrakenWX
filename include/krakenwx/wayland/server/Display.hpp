#pragma once

#include "krakenwx/core/EventLoop.hpp"
#include "krakenwx/core/UniqueFd.hpp"

#include <functional>
#include <memory>
#include <string>
#include <unordered_map>

struct wl_client;
struct wl_display;
struct wl_global;

namespace kwx::wayland {

// The Wayland display of the session, dispatched by the session's EventLoop.
class Display {
public:
  static std::unique_ptr<Display> create(EventLoop &loop);
  ~Display();
  Display(const Display &) = delete;
  Display &operator=(const Display &) = delete;

  wl_display *native() const { return display_; }
  EventLoop &loop() const { return loop_; }

  // Opens a listening socket in XDG_RUNTIME_DIR; returns its name, or an empty
  // string on failure.
  std::string addSocket();
  // The socket `name` in XDG_RUNTIME_DIR; false when it is taken.
  bool addSocket(const std::string &name);
  // A client on an already connected socket (a sandbox's, XWayland's).
  wl_client *addClient(UniqueFd fd);
  // Which globals each client sees; all of them without a filter.
  using GlobalFilter =
      std::function<bool(const wl_client *client, const wl_global *global)>;
  void setGlobalFilter(GlobalFilter filter);
  // Only `client` sees `global` (XWayland's shell), whatever the filter says;
  // a null client lifts that.
  void setGlobalOwner(const wl_global *global, const wl_client *client);

private:
  void updateFilter();
  Display(EventLoop &loop, wl_display *display)
      : loop_(loop), display_(display) {}

  EventLoop &loop_;
  wl_display *display_;
  GlobalFilter filter_;
  std::unordered_map<const wl_global *, const wl_client *> owners_;
  std::unique_ptr<EventLoop::Source> source_;
  Signal<>::Connection flush_;
};

} // namespace kwx::wayland
