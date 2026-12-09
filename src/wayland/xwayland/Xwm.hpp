#pragma once

#include "krakenwx/core/EventLoop.hpp"
#include "krakenwx/core/UniqueFd.hpp"
#include "krakenwx/wayland/xwayland/XWayland.hpp"
#include "krakenwx/xproto/WindowManager.hpp"

#include <memory>
#include <unordered_map>

namespace kwx::wayland {

class XwmSelections;

// XWayland's window manager, a client of Xwayland on the -wm socket.
class Xwm final : public xproto::WindowManager {
public:
  static std::unique_ptr<Xwm> create(XWayland &owner, UniqueFd socket);
  ~Xwm() override;

  // XWayland gave `surface` the serial an X window will name (or named).
  void surfaceSerial(Surface &surface, std::uint64_t serial);
  void setSeat(Seat *seat);
  void setCursor(const std::uint32_t *pixels, int width, int height,
                 int hotspotX, int hotspotY);
  EventLoop &loop() const;

private:
  friend XWaylandSurface;
  Xwm(XWayland &owner, xcb_connection_t *connection);
  bool init();
  void dispatch(const xcb_generic_event_t *event);
  void associate(XWaylandSurface &surface, Surface &wl);
  void dissociate(XWaylandSurface &surface);

  std::unique_ptr<xproto::Window> createWindow(xcb_window_t window, int x,
                                               int y, int width, int height,
                                               bool overrideRedirect) override;
  void windowAdded(xproto::Window &window) override;
  void windowRemoved(xproto::Window &window) override;
  bool clientMessage(xproto::Window &window,
                     const xcb_client_message_event_t &event) override;

  XWayland &owner_;
  xcb_cursor_t cursor_ = 0;
  // wl_surfaces whose serial no X window named yet.
  struct Unpaired {
    Surface *surface;
    Signal<>::Connection destroying;
  };
  std::unordered_map<std::uint64_t, Unpaired> unpaired_;
  std::unique_ptr<XwmSelections> selections_;
  std::unique_ptr<EventLoop::Source> source_;
  Signal<>::Connection flush_;
};

} // namespace kwx::wayland
