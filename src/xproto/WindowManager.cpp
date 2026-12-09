#include "krakenwx/xproto/WindowManager.hpp"

#include <cstdlib>

namespace kwx::xproto {

std::optional<MoveResize> moveResize(std::uint32_t direction) {
  static constexpr std::uint32_t kEdges[] = {
      Top | Left,     Top,    Top | Right,   Right,
      Bottom | Right, Bottom, Bottom | Left, Left};
  if (direction < 8)
    return MoveResize{MoveResize::Resize, kEdges[direction]};
  switch (direction) {
  case 8:  // move
  case 10: // move by keyboard
    return MoveResize{MoveResize::Move, 0};
  case 11:
    return MoveResize{MoveResize::Cancel, 0};
  default:
    return std::nullopt;
  }
}

bool applyStateAction(std::uint32_t action, bool current) {
  switch (action) {
  case 0:
    return false;
  case 1:
    return true;
  case 2:
    return !current;
  default:
    return current;
  }
}

bool becomeWindowManager(xcb_connection_t *c, const Atoms &atoms,
                         xcb_window_t root, xcb_window_t wmWindow,
                         std::string_view name,
                         std::span<const xcb_atom_t> supported) {
  const std::uint32_t mask = XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT |
                             XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY |
                             XCB_EVENT_MASK_PROPERTY_CHANGE;
  xcb_generic_error_t *error = xcb_request_check(
      c,
      xcb_change_window_attributes_checked(c, root, XCB_CW_EVENT_MASK, &mask));
  if (error) {
    std::free(error);
    return false;
  }
  for (const xcb_window_t window : {root, wmWindow})
    xcb_change_property(c, XCB_PROP_MODE_REPLACE, window,
                        atoms[Atom::NET_SUPPORTING_WM_CHECK], XCB_ATOM_WINDOW,
                        32, 1, &wmWindow);
  xcb_change_property(c, XCB_PROP_MODE_REPLACE, wmWindow,
                      atoms[Atom::NET_WM_NAME], atoms[Atom::UTF8_STRING], 8,
                      static_cast<std::uint32_t>(name.size()), name.data());
  setAtoms(c, root, atoms[Atom::NET_SUPPORTED], supported);
  for (const Atom selection : {Atom::WM_S0, Atom::NET_WM_CM_S0})
    xcb_set_selection_owner(c, wmWindow, atoms[selection], XCB_CURRENT_TIME);
  return true;
}

void setWmState(xcb_connection_t *c, const Atoms &atoms, xcb_window_t window,
                WmState state) {
  const std::uint32_t value[] = {static_cast<std::uint32_t>(state),
                                 XCB_WINDOW_NONE};
  xcb_change_property(c, XCB_PROP_MODE_REPLACE, window, atoms[Atom::WM_STATE],
                      atoms[Atom::WM_STATE], 32, 2, value);
}

void setAtoms(xcb_connection_t *c, xcb_window_t window, xcb_atom_t property,
              std::span<const xcb_atom_t> list) {
  xcb_change_property(c, XCB_PROP_MODE_REPLACE, window, property, XCB_ATOM_ATOM,
                      32, static_cast<std::uint32_t>(list.size()), list.data());
}

void setWindows(xcb_connection_t *c, xcb_window_t window, xcb_atom_t property,
                std::span<const xcb_window_t> list) {
  xcb_change_property(c, XCB_PROP_MODE_REPLACE, window, property,
                      XCB_ATOM_WINDOW, 32,
                      static_cast<std::uint32_t>(list.size()), list.data());
}

void sendProtocol(xcb_connection_t *c, const Atoms &atoms, xcb_window_t window,
                  Atom protocol, xcb_timestamp_t time) {
  xcb_client_message_event_t event{};
  event.response_type = XCB_CLIENT_MESSAGE;
  event.format = 32;
  event.window = window;
  event.type = atoms[Atom::WM_PROTOCOLS];
  event.data.data32[0] = atoms[protocol];
  event.data.data32[1] = time;
  xcb_send_event(c, 0, window, XCB_EVENT_MASK_NO_EVENT,
                 reinterpret_cast<const char *>(&event));
}

} // namespace kwx::xproto
