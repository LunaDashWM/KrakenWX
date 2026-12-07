#pragma once

#include "krakenwx/wayland/server/Display.hpp"

#include <memory>

struct wl_global;

namespace kwx::wayland {

// zxdg_output_manager_v1 v3: logical position and size of each OutputGlobal.
class XdgOutputManager {
public:
  static std::unique_ptr<XdgOutputManager> create(Display &display);
  ~XdgOutputManager();
  XdgOutputManager(const XdgOutputManager &) = delete;
  XdgOutputManager &operator=(const XdgOutputManager &) = delete;

private:
  XdgOutputManager() = default;
  wl_global *global_ = nullptr;
};

} // namespace kwx::wayland
