#pragma once

#include "krakenwx/xproto/Atoms.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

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

} // namespace kwx::xproto
