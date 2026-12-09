#pragma once

#include <xcb/xcb.h>

#include <array>
#include <cstdint>

namespace kwx::xproto {

// Every atom window management uses. Names that start with an underscore
// in X drop it here (NET_WM_NAME is "_NET_WM_NAME").
#define KWX_XPROTO_ATOMS(X, U)                                                 \
  X(WM_PROTOCOLS)                                                              \
  X(WM_DELETE_WINDOW)                                                          \
  X(WM_TAKE_FOCUS)                                                             \
  X(WM_STATE)                                                                  \
  X(WM_CHANGE_STATE)                                                           \
  X(WM_S0)                                                                     \
  X(WM_WINDOW_ROLE)                                                            \
  X(UTF8_STRING)                                                               \
  X(TEXT)                                                                      \
  X(TARGETS)                                                                   \
  X(TIMESTAMP)                                                                 \
  X(INCR)                                                                      \
  X(CLIPBOARD)                                                                 \
  X(DELETE)                                                                    \
  X(WL_SURFACE_ID)                                                             \
  X(WL_SURFACE_SERIAL)                                                         \
  U(NET_WM_CM_S0)                                                              \
  U(NET_SUPPORTED)                                                             \
  U(NET_SUPPORTING_WM_CHECK)                                                   \
  U(NET_WM_NAME)                                                               \
  U(NET_WM_PID)                                                                \
  U(NET_WM_ICON)                                                               \
  U(NET_WM_STATE)                                                              \
  U(NET_WM_STATE_MODAL)                                                        \
  U(NET_WM_STATE_FULLSCREEN)                                                   \
  U(NET_WM_STATE_MAXIMIZED_VERT)                                               \
  U(NET_WM_STATE_MAXIMIZED_HORZ)                                               \
  U(NET_WM_STATE_HIDDEN)                                                       \
  U(NET_WM_STATE_FOCUSED)                                                      \
  U(NET_WM_STATE_ABOVE)                                                        \
  U(NET_WM_STATE_DEMANDS_ATTENTION)                                            \
  U(NET_WM_STATE_SKIP_TASKBAR)                                                 \
  U(NET_WM_STATE_SKIP_PAGER)                                                   \
  U(NET_WM_WINDOW_TYPE)                                                        \
  U(NET_WM_WINDOW_TYPE_NORMAL)                                                 \
  U(NET_WM_WINDOW_TYPE_DIALOG)                                                 \
  U(NET_WM_WINDOW_TYPE_UTILITY)                                                \
  U(NET_WM_WINDOW_TYPE_TOOLBAR)                                                \
  U(NET_WM_WINDOW_TYPE_SPLASH)                                                 \
  U(NET_WM_WINDOW_TYPE_MENU)                                                   \
  U(NET_WM_WINDOW_TYPE_DROPDOWN_MENU)                                          \
  U(NET_WM_WINDOW_TYPE_POPUP_MENU)                                             \
  U(NET_WM_WINDOW_TYPE_TOOLTIP)                                                \
  U(NET_WM_WINDOW_TYPE_NOTIFICATION)                                           \
  U(NET_WM_WINDOW_TYPE_COMBO)                                                  \
  U(NET_WM_WINDOW_TYPE_DND)                                                    \
  U(NET_WM_WINDOW_TYPE_DESKTOP)                                                \
  U(NET_WM_WINDOW_TYPE_DOCK)                                                   \
  U(NET_WM_MOVERESIZE)                                                         \
  U(NET_ACTIVE_WINDOW)                                                         \
  U(NET_CLIENT_LIST)                                                           \
  U(NET_CLIENT_LIST_STACKING)                                                  \
  U(NET_FRAME_EXTENTS)                                                         \
  U(NET_WM_STRUT)                                                              \
  U(NET_WM_STRUT_PARTIAL)                                                      \
  U(NET_WORKAREA)                                                              \
  U(MOTIF_WM_HINTS)

enum class Atom : std::uint8_t {
#define KWX_ATOM_ENUM(name) name,
  KWX_XPROTO_ATOMS(KWX_ATOM_ENUM, KWX_ATOM_ENUM)
#undef KWX_ATOM_ENUM
      Count
};

class Atoms {
public:
  // Interns them all in one round trip.
  static Atoms intern(xcb_connection_t *connection);

  xcb_atom_t operator[](Atom atom) const {
    return atoms_[static_cast<std::size_t>(atom)];
  }

private:
  std::array<xcb_atom_t, static_cast<std::size_t>(Atom::Count)> atoms_{};
};

} // namespace kwx::xproto
