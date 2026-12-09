#pragma once

#include "krakenwx/core/EventLoop.hpp"
#include "krakenwx/core/UniqueFd.hpp"
#include "krakenwx/wayland/xwayland/XWayland.hpp"
#include "krakenwx/xproto/Atoms.hpp"

#include <xcb/xcb.h>

#include <memory>
#include <unordered_map>
#include <vector>

namespace kwx::wayland {

class XwmSelections;

// XWayland's window manager, a client of Xwayland on the -wm socket.
class Xwm {
public:
  static std::unique_ptr<Xwm> create(XWayland &owner, UniqueFd socket);
  ~Xwm();

  // XWayland gave `surface` the serial an X window will name (or named).
  void surfaceSerial(Surface &surface, std::uint64_t serial);
  void setSeat(Seat *seat);
  void setCursor(const std::uint32_t *pixels, int width, int height,
                 int hotspotX, int hotspotY);

  xcb_connection_t *connection() const { return c_; }
  const xproto::Atoms &atoms() const { return atoms_; }
  xcb_window_t wmWindow() const { return wmWindow_; }
  xcb_window_t root() const { return root_; }
  EventLoop &loop() const;
  // PropertyNotify for `window` too (a selection requestor), keeping what
  // the window manager selects on it.
  void watchProperties(xcb_window_t window);

private:
  friend XWaylandSurface;
  Xwm(XWayland &owner, xcb_connection_t *connection);
  bool init();
  void handle(const xcb_generic_event_t *event);
  void created(xcb_window_t window, int x, int y, int width, int height,
               bool overrideRedirect);
  void destroyed(xcb_window_t window);
  void readProperties(XWaylandSurface &surface,
                      std::initializer_list<xcb_atom_t> properties);
  void apply(XWaylandSurface &surface, xcb_atom_t property,
             const xcb_get_property_reply_t *reply);
  void clientMessage(const xcb_client_message_event_t &event);
  void focusIn(const xcb_focus_in_event_t &event);
  void associate(XWaylandSurface &surface, Surface &wl);
  void dissociate(XWaylandSurface &surface);
  void focus(XWaylandSurface *surface);
  void writeClientLists();
  XWaylandSurface *find(xcb_window_t window) const;

  XWayland &owner_;
  xcb_connection_t *c_;
  xproto::Atoms atoms_;
  xcb_window_t root_ = 0;
  xcb_window_t wmWindow_ = 0;
  xcb_cursor_t cursor_ = 0;
  std::unordered_map<xcb_window_t, std::unique_ptr<XWaylandSurface>> surfaces_;
  // Managed windows, oldest first and bottom to top.
  std::vector<xcb_window_t> clients_;
  std::vector<xcb_window_t> stacking_;
  XWaylandSurface *focused_ = nullptr;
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
