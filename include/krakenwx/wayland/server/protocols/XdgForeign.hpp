#pragma once

#include "krakenwx/wayland/server/Display.hpp"

#include <wayland-server-core.h>

#include <memory>
#include <string>
#include <unordered_map>

namespace kwx::wayland {

struct XdgExport;
struct XdgForeignProtocol;

// zxdg_exporter_v2 and zxdg_importer_v2: a window of one client becomes the
// parent of another's, such as a portal's file chooser over the window that
// asked for it (XdgToplevel::parent()). Layer surfaces may be exported too, so
// a dialog a shell's panel asked for is that panel's
// (XdgToplevel::layerParent()).
class XdgForeign {
public:
  static std::unique_ptr<XdgForeign> create(Display &display);
  ~XdgForeign();
  XdgForeign(const XdgForeign &) = delete;
  XdgForeign &operator=(const XdgForeign &) = delete;

private:
  friend XdgExport;
  friend XdgForeignProtocol;
  explicit XdgForeign(wl_display *display);

  wl_global *exporter_ = nullptr;
  wl_global *importer_ = nullptr;
  wl_list resources_;
  std::unordered_map<std::string, XdgExport *> exports_;
};

} // namespace kwx::wayland
