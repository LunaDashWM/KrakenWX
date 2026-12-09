#include "krakenwx/xproto/Atoms.hpp"

#include <cstdlib>
#include <cstring>

namespace kwx::xproto {

Atoms Atoms::intern(xcb_connection_t *connection) {
  static constexpr const char *kNames[] = {
#define KWX_ATOM_X(name) #name,
#define KWX_ATOM_U(name) "_" #name,
      KWX_XPROTO_ATOMS(KWX_ATOM_X, KWX_ATOM_U)
#undef KWX_ATOM_X
#undef KWX_ATOM_U
  };
  std::array<xcb_intern_atom_cookie_t, std::size(kNames)> cookies;
  for (std::size_t i = 0; i < std::size(kNames); ++i)
    cookies[i] = xcb_intern_atom(
        connection, 0, static_cast<std::uint16_t>(std::strlen(kNames[i])),
        kNames[i]);
  Atoms atoms;
  for (std::size_t i = 0; i < std::size(kNames); ++i) {
    xcb_intern_atom_reply_t *reply =
        xcb_intern_atom_reply(connection, cookies[i], nullptr);
    atoms.atoms_[i] = reply ? reply->atom : xcb_atom_t{XCB_ATOM_NONE};
    std::free(reply);
  }
  return atoms;
}

} // namespace kwx::xproto
