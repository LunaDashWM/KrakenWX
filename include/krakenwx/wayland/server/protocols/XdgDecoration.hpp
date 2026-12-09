#pragma once

#include "krakenwx/core/Signal.hpp"
#include "krakenwx/wayland/server/Display.hpp"

#include <wayland-server-core.h>

#include <memory>
#include <optional>
#include <unordered_map>

namespace kwx::wayland {

class XdgToplevel;
class XdgDecorationManager;
struct XdgDecorationProtocol;

// Who draws a toplevel's decorations (zxdg_toplevel_decoration_v1).
class XdgDecoration {
public:
  enum class Mode { ClientSide = 1, ServerSide = 2 };

  ~XdgDecoration();
  XdgDecoration(const XdgDecoration &) = delete;
  XdgDecoration &operator=(const XdgDecoration &) = delete;

  XdgToplevel &toplevel() const { return toplevel_; }
  // What the client prefers; nullopt: no preference.
  std::optional<Mode> requested() const { return requested_; }
  Mode mode() const { return mode_; }
  // Tells the client, followed by an xdg_surface.configure.
  void setMode(Mode mode);

  Signal<> requestMode;
  Signal<> destroying;

private:
  friend XdgDecorationProtocol;
  friend XdgDecorationManager;
  XdgDecoration(XdgDecorationManager &manager, XdgToplevel &toplevel,
                wl_resource *resource);

  XdgDecorationManager *manager_;
  XdgToplevel &toplevel_;
  wl_resource *resource_;
  std::optional<Mode> requested_;
  Mode mode_ = Mode::ClientSide;
  Signal<>::Connection toplevelDestroying_;
};

// zxdg_decoration_manager_v1.
class XdgDecorationManager {
public:
  static std::unique_ptr<XdgDecorationManager> create(Display &display);
  ~XdgDecorationManager();
  XdgDecorationManager(const XdgDecorationManager &) = delete;
  XdgDecorationManager &operator=(const XdgDecorationManager &) = delete;

  XdgDecoration *decoration(XdgToplevel &toplevel) const;

  Signal<XdgDecoration &> newDecoration;

private:
  friend XdgDecorationProtocol;
  friend XdgDecoration;
  explicit XdgDecorationManager(wl_display *display);

  wl_global *global_ = nullptr;
  wl_list resources_;
  std::unordered_map<XdgToplevel *, XdgDecoration *> decorations_;
};

} // namespace kwx::wayland
