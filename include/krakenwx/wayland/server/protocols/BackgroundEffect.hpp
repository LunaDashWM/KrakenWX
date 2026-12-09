#pragma once

#include "krakenwx/wayland/server/Display.hpp"

#include <wayland-server-core.h>

#include <memory>

namespace kwx::wayland {

// ext_background_effect_manager_v1: clients ask for blur behind their
// surfaces; the region lands in SurfaceState::blur. How it looks is the
// compositor's.
class BackgroundEffectManager {
public:
  static std::unique_ptr<BackgroundEffectManager> create(Display &display);
  ~BackgroundEffectManager();
  BackgroundEffectManager(const BackgroundEffectManager &) = delete;
  BackgroundEffectManager &operator=(const BackgroundEffectManager &) = delete;

  bool blurAvailable() const { return blur_; }
  // Tells every client whether blur works now (effects off, a slow GPU).
  void setBlurAvailable(bool available);

private:
  friend struct BackgroundEffectProtocol;
  BackgroundEffectManager() = default;

  wl_global *global_ = nullptr;
  wl_list resources_;
  bool blur_ = true;
};

} // namespace kwx::wayland
