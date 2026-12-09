#pragma once

#include "krakenwx/xproto/Atoms.hpp"
#include "krakenwx/xproto/Window.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace kwx::xproto {

// WM_STATE.
enum class WmState : std::uint32_t { Withdrawn = 0, Normal = 1, Iconic = 3 };

// Edges as xdg-shell numbers them.
enum Edge : std::uint32_t { Top = 1, Bottom = 2, Left = 4, Right = 8 };

// A _NET_WM_MOVERESIZE request.
struct MoveResize {
  enum Kind { Move, Resize, Cancel } kind;
  std::uint32_t edges = 0;
};
std::optional<MoveResize> moveResize(std::uint32_t direction);

// _NET_WM_STATE requests: remove, add, toggle.
bool applyStateAction(std::uint32_t action, bool current);

// Makes `wmWindow` the window manager's: selects substructure redirection on
// the root, owns WM_S0 and _NET_WM_CM_S0, and advertises `supported`.
// False when another window manager runs.
bool becomeWindowManager(xcb_connection_t *connection, const Atoms &atoms,
                         xcb_window_t root, xcb_window_t wmWindow,
                         std::string_view name,
                         std::span<const xcb_atom_t> supported);

void setWmState(xcb_connection_t *connection, const Atoms &atoms,
                xcb_window_t window, WmState state);
void setAtoms(xcb_connection_t *connection, xcb_window_t window,
              xcb_atom_t property, std::span<const xcb_atom_t> atoms);
void setWindows(xcb_connection_t *connection, xcb_window_t window,
                xcb_atom_t property, std::span<const xcb_window_t> windows);
// A WM_PROTOCOLS message (WM_DELETE_WINDOW, WM_TAKE_FOCUS).
void sendProtocol(xcb_connection_t *connection, const Atoms &atoms,
                  xcb_window_t window, Atom protocol, xcb_timestamp_t time);

// The window-management core both sessions share: it tracks the root's
// top-level windows and keeps ICCCM and EWMH (state, focus, client lists).
// A session makes its own windows and feeds events from its connection.
class WindowManager {
public:
  virtual ~WindowManager();
  WindowManager(const WindowManager &) = delete;
  WindowManager &operator=(const WindowManager &) = delete;

  xcb_connection_t *connection() const { return c_; }
  const Atoms &atoms() const { return atoms_; }
  xcb_window_t root() const { return root_; }
  // The window manager's own window: selections, _NET_SUPPORTING_WM_CHECK.
  xcb_window_t wmWindow() const { return wmWindow_; }
  Window *find(xcb_window_t window) const;
  // A window of the compositor's own that is no client (Composite's
  // overlay): forgotten now if it was seen, and never taken.
  void ignore(xcb_window_t window);
  // Every top-level window, in no order.
  std::vector<Window *> windows() const;
  Window *focused() const { return focused_; }
  // _NET_WORKAREA: the root's area free of docks' struts, which maximized
  // windows and clients placing themselves keep to.
  void setWorkArea(int x, int y, int width, int height);
  // PropertyNotify for `window` too (a selection requestor), keeping what
  // the window manager selects on it.
  void watchProperties(xcb_window_t window);

  // Feeds an event; false when it is not about window management.
  bool handle(const xcb_generic_event_t *event);

protected:
  explicit WindowManager(xcb_connection_t *connection);
  // Takes over the root as `name`; false when another window manager runs.
  bool manage(std::string_view name);
  // Lets every window go; a session's destructor calls it while its own
  // hooks still work.
  void releaseWindows();

  virtual std::unique_ptr<Window> createWindow(xcb_window_t window, int x,
                                               int y, int width, int height,
                                               bool overrideRedirect) = 0;
  // After its properties were read / before it goes.
  virtual void windowAdded(Window &) {}
  virtual void windowRemoved(Window &) {}
  // Messages the core does not know; true when taken.
  virtual bool clientMessage(Window &, const xcb_client_message_event_t &) {
    return false;
  }

private:
  friend Window;
  void created(xcb_window_t window, int x, int y, int width, int height,
               bool overrideRedirect);
  void destroyed(xcb_window_t window);
  void readProperties(Window &window,
                      std::initializer_list<xcb_atom_t> properties);
  void apply(Window &window, xcb_atom_t property,
             const xcb_get_property_reply_t *reply);
  void message(const xcb_client_message_event_t &event);
  void focusIn(const xcb_focus_in_event_t &event);
  void focus(Window *window);
  void setViewable(Window &window, bool viewable);
  void writeClientLists();

  xcb_connection_t *c_;
  Atoms atoms_;
  xcb_window_t root_ = 0;
  xcb_window_t wmWindow_ = 0;
  std::unordered_map<xcb_window_t, std::unique_ptr<Window>> windows_;
  // Managed windows, oldest first and bottom to top.
  std::vector<xcb_window_t> clients_;
  std::vector<xcb_window_t> stacking_;
  std::vector<xcb_window_t> ignored_;
  Window *focused_ = nullptr;
};

} // namespace kwx::xproto
