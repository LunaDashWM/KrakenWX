#include "krakenwx/xproto/Properties.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <span>

namespace kwx::xproto {

namespace {

template <typename T>
std::span<const T> values(const xcb_get_property_reply_t *r) {
  if (!r || r->format != sizeof(T) * 8)
    return {};
  return {static_cast<const T *>(xcb_get_property_value(r)), r->value_len};
}

int clampInt(std::uint32_t value) {
  return static_cast<int>(std::min<std::uint32_t>(value, 0x7fffffff));
}

} // namespace

std::string text(const xcb_get_property_reply_t *r) {
  const auto chars = values<char>(r);
  std::string result(chars.begin(), chars.end());
  // Lists of strings: the first one.
  if (const auto end = result.find('\0'); end != std::string::npos)
    result.resize(end);
  return result;
}

std::pair<std::string, std::string> wmClass(const xcb_get_property_reply_t *r) {
  const auto chars = values<char>(r);
  const std::string all(chars.begin(), chars.end());
  const auto end = all.find('\0');
  if (end == std::string::npos)
    return {all, {}};
  std::string second = all.substr(end + 1);
  if (const auto e = second.find('\0'); e != std::string::npos)
    second.resize(e);
  return {all.substr(0, end), second};
}

xcb_window_t window(const xcb_get_property_reply_t *r) {
  const auto v = values<std::uint32_t>(r);
  return v.empty() ? xcb_window_t{XCB_WINDOW_NONE} : v[0];
}

std::uint32_t cardinal(const xcb_get_property_reply_t *r) {
  const auto v = values<std::uint32_t>(r);
  return v.empty() ? 0 : v[0];
}

std::vector<xcb_atom_t> atomList(const xcb_get_property_reply_t *r) {
  const auto v = values<std::uint32_t>(r);
  return {v.begin(), v.end()};
}

SizeHints sizeHints(const xcb_get_property_reply_t *r) {
  // flags, x, y, width, height, min w/h, max w/h, increments, aspects, base
  // w/h, gravity.
  enum : std::uint32_t {
    UserPosition = 1,
    ProgramPosition = 4,
    MinSize = 16,
    MaxSize = 32,
    Increments = 64,
    BaseSize = 256
  };
  const auto v = values<std::uint32_t>(r);
  SizeHints hints;
  if (v.size() < 15)
    return hints;
  const std::uint32_t flags = v[0];
  hints.userPosition = flags & UserPosition;
  hints.programPosition = flags & ProgramPosition;
  if (flags & MinSize) {
    hints.minWidth = clampInt(v[5]);
    hints.minHeight = clampInt(v[6]);
  }
  if (flags & MaxSize) {
    hints.maxWidth = clampInt(v[7]);
    hints.maxHeight = clampInt(v[8]);
  }
  if (flags & Increments) {
    hints.widthIncrement = clampInt(v[9]);
    hints.heightIncrement = clampInt(v[10]);
  }
  if (v.size() >= 17 && (flags & BaseSize)) {
    hints.baseWidth = clampInt(v[15]);
    hints.baseHeight = clampInt(v[16]);
  }
  return hints;
}

WmHints wmHints(const xcb_get_property_reply_t *r) {
  // flags, input, initial state, ...; urgency is flag 256.
  enum : std::uint32_t { Input = 1, State = 2, Urgency = 256 };
  const auto v = values<std::uint32_t>(r);
  WmHints hints;
  if (v.size() < 3)
    return hints;
  if (v[0] & Input)
    hints.input = v[1] != 0;
  hints.startsIconic = (v[0] & State) && v[2] == 3;
  hints.urgent = v[0] & Urgency;
  return hints;
}

std::optional<bool> motifDecorations(const xcb_get_property_reply_t *r) {
  // flags, functions, decorations, ...: decorations count when flag 2 is set.
  const auto v = values<std::uint32_t>(r);
  if (v.size() < 3 || !(v[0] & 2))
    return std::nullopt;
  return v[2] != 0;
}

std::optional<Strut> strut(const xcb_get_property_reply_t *r) {
  const auto v = values<std::uint32_t>(r);
  if (v.size() != 4 && v.size() != 12)
    return std::nullopt;
  const auto at = [&](std::size_t i) { return static_cast<int>(v[i]); };
  // Without spans the whole edge.
  constexpr int kWhole = std::numeric_limits<int>::max();
  const bool spans = v.size() == 12;
  return Strut{at(0),
               at(1),
               at(2),
               at(3),
               spans ? at(4) : 0,
               spans ? at(5) : kWhole,
               spans ? at(6) : 0,
               spans ? at(7) : kWhole,
               spans ? at(8) : 0,
               spans ? at(9) : kWhole,
               spans ? at(10) : 0,
               spans ? at(11) : kWhole};
}

std::vector<Icon> icons(const xcb_get_property_reply_t *r) {
  const auto v = values<std::uint32_t>(r);
  std::vector<Icon> result;
  for (std::size_t i = 0; i + 2 <= v.size();) {
    const std::uint64_t w = v[i], h = v[i + 1];
    if (!w || !h || w > 4096 || h > 4096 || w * h > v.size() - i - 2)
      break;
    Icon icon{static_cast<int>(w), static_cast<int>(h), {}};
    icon.pixels.assign(v.begin() + static_cast<std::ptrdiff_t>(i + 2),
                       v.begin() + static_cast<std::ptrdiff_t>(i + 2 + w * h));
    result.push_back(std::move(icon));
    i += 2 + w * h;
  }
  return result;
}

std::uint32_t windowTypes(const Atoms &atoms,
                          const xcb_get_property_reply_t *r) {
  static constexpr std::pair<Atom, WindowType> kTypes[] = {
      {Atom::NET_WM_WINDOW_TYPE_NORMAL, Normal},
      {Atom::NET_WM_WINDOW_TYPE_DIALOG, Dialog},
      {Atom::NET_WM_WINDOW_TYPE_UTILITY, Utility},
      {Atom::NET_WM_WINDOW_TYPE_TOOLBAR, Toolbar},
      {Atom::NET_WM_WINDOW_TYPE_SPLASH, Splash},
      {Atom::NET_WM_WINDOW_TYPE_MENU, Menu},
      {Atom::NET_WM_WINDOW_TYPE_DROPDOWN_MENU, DropdownMenu},
      {Atom::NET_WM_WINDOW_TYPE_POPUP_MENU, PopupMenu},
      {Atom::NET_WM_WINDOW_TYPE_TOOLTIP, Tooltip},
      {Atom::NET_WM_WINDOW_TYPE_NOTIFICATION, Notification},
      {Atom::NET_WM_WINDOW_TYPE_COMBO, Combo},
      {Atom::NET_WM_WINDOW_TYPE_DND, Dnd},
      {Atom::NET_WM_WINDOW_TYPE_DESKTOP, Desktop},
      {Atom::NET_WM_WINDOW_TYPE_DOCK, Dock},
  };
  std::uint32_t types = 0;
  for (const xcb_atom_t atom : values<std::uint32_t>(r))
    for (const auto &[name, type] : kTypes)
      if (atoms[name] == atom)
        types |= type;
  return types;
}

PropertyReply &PropertyReply::operator=(PropertyReply &&other) noexcept {
  std::free(std::exchange(reply, std::exchange(other.reply, nullptr)));
  return *this;
}

PropertyReply::~PropertyReply() { std::free(reply); }

xcb_get_property_cookie_t requestProperty(xcb_connection_t *connection,
                                          xcb_window_t window,
                                          xcb_atom_t property) {
  // 4 MiB of 32-bit values: big icons fit.
  return xcb_get_property(connection, 0, window, property, XCB_ATOM_ANY, 0,
                          1 << 20);
}

PropertyReply takeProperty(xcb_connection_t *connection,
                           xcb_get_property_cookie_t cookie) {
  return PropertyReply(xcb_get_property_reply(connection, cookie, nullptr));
}

} // namespace kwx::xproto
