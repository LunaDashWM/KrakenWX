#pragma once

#include "krakenwx/xproto/Atoms.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace kwx::xproto {

// WM_NORMAL_HINTS; 0 where the client set nothing.
struct SizeHints {
  int minWidth = 0;
  int minHeight = 0;
  int maxWidth = 0;
  int maxHeight = 0;
  int baseWidth = 0;
  int baseHeight = 0;
  int widthIncrement = 0;
  int heightIncrement = 0;
  // The client (user) or the program chose the position.
  bool userPosition = false;
  bool programPosition = false;
  friend bool operator==(const SizeHints &, const SizeHints &) = default;
};

// WM_HINTS.
struct WmHints {
  // Takes focus from the window manager (false: only by WM_TAKE_FOCUS).
  bool input = true;
  bool urgent = false;
  bool startsIconic = false;
  friend bool operator==(const WmHints &, const WmHints &) = default;
};

// Screen edges a dock reserves (_NET_WM_STRUT_PARTIAL, or _NET_WM_STRUT
// along whole edges), in root pixels: how far in from each edge, and the
// span of the edge it covers.
struct Strut {
  int left = 0;
  int right = 0;
  int top = 0;
  int bottom = 0;
  int leftStart = 0;
  int leftEnd = 0;
  int rightStart = 0;
  int rightEnd = 0;
  int topStart = 0;
  int topEnd = 0;
  int bottomStart = 0;
  int bottomEnd = 0;
  friend bool operator==(const Strut &, const Strut &) = default;
};

// One size of _NET_WM_ICON: ARGB, not premultiplied, rows top to bottom.
struct Icon {
  int width = 0;
  int height = 0;
  std::vector<std::uint32_t> pixels;
};

// _NET_WM_WINDOW_TYPE, as flags.
enum WindowType : std::uint32_t {
  Normal = 1 << 0,
  Dialog = 1 << 1,
  Utility = 1 << 2,
  Toolbar = 1 << 3,
  Splash = 1 << 4,
  Menu = 1 << 5,
  DropdownMenu = 1 << 6,
  PopupMenu = 1 << 7,
  Tooltip = 1 << 8,
  Notification = 1 << 9,
  Combo = 1 << 10,
  Dnd = 1 << 11,
  Desktop = 1 << 12,
  Dock = 1 << 13,
};

// Parsers of property replies; each takes a reply of any type and gives the
// empty value for a missing or malformed one.
std::string text(const xcb_get_property_reply_t *reply);
// WM_CLASS: instance and class.
std::pair<std::string, std::string>
wmClass(const xcb_get_property_reply_t *reply);
xcb_window_t window(const xcb_get_property_reply_t *reply);
std::uint32_t cardinal(const xcb_get_property_reply_t *reply);
std::vector<xcb_atom_t> atomList(const xcb_get_property_reply_t *reply);
SizeHints sizeHints(const xcb_get_property_reply_t *reply);
WmHints wmHints(const xcb_get_property_reply_t *reply);
// _MOTIF_WM_HINTS: whether the client wants decorations, when it says.
std::optional<bool> motifDecorations(const xcb_get_property_reply_t *reply);
// Either strut property; nullopt when it is not set.
std::optional<Strut> strut(const xcb_get_property_reply_t *reply);
std::vector<Icon> icons(const xcb_get_property_reply_t *reply);
std::uint32_t windowTypes(const Atoms &atoms,
                          const xcb_get_property_reply_t *reply);

// A property read now, whole.
struct PropertyReply {
  xcb_get_property_reply_t *reply = nullptr;
  PropertyReply() = default;
  explicit PropertyReply(xcb_get_property_reply_t *r) : reply(r) {}
  PropertyReply(PropertyReply &&other) noexcept
      : reply(std::exchange(other.reply, nullptr)) {}
  PropertyReply &operator=(PropertyReply &&other) noexcept;
  ~PropertyReply();
  const xcb_get_property_reply_t *get() const { return reply; }
};
xcb_get_property_cookie_t requestProperty(xcb_connection_t *connection,
                                          xcb_window_t window,
                                          xcb_atom_t property);
PropertyReply takeProperty(xcb_connection_t *connection,
                           xcb_get_property_cookie_t cookie);

} // namespace kwx::xproto
