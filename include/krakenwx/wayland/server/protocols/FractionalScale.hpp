#pragma once

#include "krakenwx/wayland/server/Display.hpp"

#include <memory>

struct wl_global;

namespace kwx::wayland {

// wp_fractional_scale_manager_v1: sends Surface::preferredScale() exactly.
class FractionalScaleManager {
public:
  static std::unique_ptr<FractionalScaleManager> create(Display &display);
  ~FractionalScaleManager();
  FractionalScaleManager(const FractionalScaleManager &) = delete;
  FractionalScaleManager &operator=(const FractionalScaleManager &) = delete;

private:
  FractionalScaleManager() = default;
  wl_global *global_ = nullptr;
};

} // namespace kwx::wayland
