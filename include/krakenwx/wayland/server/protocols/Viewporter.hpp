#pragma once

#include "krakenwx/wayland/server/Display.hpp"

#include <memory>

struct wl_global;

namespace kwx::wayland {

// wp_viewporter: crops (source) and scales (destination) surfaces; the result
// lands in SurfaceState's viewport fields.
class Viewporter {
public:
  static std::unique_ptr<Viewporter> create(Display &display);
  ~Viewporter();
  Viewporter(const Viewporter &) = delete;
  Viewporter &operator=(const Viewporter &) = delete;

private:
  Viewporter() = default;
  wl_global *global_ = nullptr;
};

} // namespace kwx::wayland
