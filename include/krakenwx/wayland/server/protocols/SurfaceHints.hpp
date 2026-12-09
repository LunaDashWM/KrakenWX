#pragma once

#include "krakenwx/wayland/server/Display.hpp"

#include <memory>

struct wl_global;

namespace kwx::wayland {

// wp_alpha_modifier_v1: SurfaceState::alpha.
class AlphaModifier {
public:
  static std::unique_ptr<AlphaModifier> create(Display &display);
  ~AlphaModifier();
  AlphaModifier(const AlphaModifier &) = delete;
  AlphaModifier &operator=(const AlphaModifier &) = delete;

private:
  AlphaModifier() = default;
  wl_global *global_ = nullptr;
};

// wp_tearing_control_manager_v1: SurfaceState::tearing. Whether to tear is
// the compositor's call (fullscreen, the output allows it).
class TearingControlManager {
public:
  static std::unique_ptr<TearingControlManager> create(Display &display);
  ~TearingControlManager();
  TearingControlManager(const TearingControlManager &) = delete;
  TearingControlManager &operator=(const TearingControlManager &) = delete;

private:
  TearingControlManager() = default;
  wl_global *global_ = nullptr;
};

// wp_content_type_manager_v1: SurfaceState::contentType, for picking a VRR or
// colour mode.
class ContentTypeManager {
public:
  static std::unique_ptr<ContentTypeManager> create(Display &display);
  ~ContentTypeManager();
  ContentTypeManager(const ContentTypeManager &) = delete;
  ContentTypeManager &operator=(const ContentTypeManager &) = delete;

private:
  ContentTypeManager() = default;
  wl_global *global_ = nullptr;
};

} // namespace kwx::wayland
