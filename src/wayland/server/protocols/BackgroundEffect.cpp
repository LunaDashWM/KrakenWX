#include "krakenwx/wayland/server/protocols/BackgroundEffect.hpp"

#include "krakenwx/wayland/server/Surface.hpp"

#include "wayland/Resources.hpp"
#include "wayland/server/protocols/SurfaceExtension.hpp"

#include "ext-background-effect-v1-protocol.h"

namespace kwx::wayland {

namespace {

struct Effect : SurfaceExtension<Effect> {
  using SurfaceExtension::SurfaceExtension;
  ~Effect() {
    if (surface_) {
      surface_->pending().blur.clear();
      surface_->pending().fields |= SurfaceState::BlurField;
    }
  }
};

} // namespace

struct BackgroundEffectProtocol {
  static constexpr struct ext_background_effect_surface_v1_interface kEffect = {
      .destroy = destroyResource,
      .set_blur_region =
          [](wl_client *, wl_resource *resource, wl_resource *region) {
            Effect *effect = Effect::from(resource);
            if (!effect->surface()) {
              wl_resource_post_error(
                  resource,
                  EXT_BACKGROUND_EFFECT_SURFACE_V1_ERROR_SURFACE_DESTROYED,
                  "the surface is gone");
              return;
            }
            SurfaceState &pending = effect->surface()->pending();
            const Region *r = regionFromResource(region);
            pending.blur = r ? *r : Region();
            pending.fields |= SurfaceState::BlurField;
          },
  };

  static constexpr struct ext_background_effect_manager_v1_interface kManager = {
      .destroy = destroyResource,
      .get_background_effect =
          [](wl_client *client, wl_resource *resource, std::uint32_t id,
             wl_resource *surface) {
            Effect::create(
                client, resource, &ext_background_effect_surface_v1_interface,
                &kEffect, id, surface,
                EXT_BACKGROUND_EFFECT_MANAGER_V1_ERROR_BACKGROUND_EFFECT_EXISTS);
          },
  };

  static void sendCapabilities(wl_resource *resource, bool blur) {
    ext_background_effect_manager_v1_send_capabilities(
        resource, blur ? EXT_BACKGROUND_EFFECT_MANAGER_V1_CAPABILITY_BLUR : 0);
  }
};

std::unique_ptr<BackgroundEffectManager>
BackgroundEffectManager::create(Display &display) {
  std::unique_ptr<BackgroundEffectManager> self(new BackgroundEffectManager);
  wl_list_init(&self->resources_);
  self->global_ = wl_global_create(
      display.native(), &ext_background_effect_manager_v1_interface, 1,
      self.get(),
      [](wl_client *client, void *data, std::uint32_t version,
         std::uint32_t id) {
        auto *self = static_cast<BackgroundEffectManager *>(data);
        wl_resource *resource = wl_resource_create(
            client, &ext_background_effect_manager_v1_interface,
            static_cast<int>(version), id);
        if (!resource) {
          wl_client_post_no_memory(client);
          return;
        }
        wl_resource_set_implementation(
            resource, &BackgroundEffectProtocol::kManager, nullptr, unlink);
        wl_list_insert(&self->resources_, wl_resource_get_link(resource));
        BackgroundEffectProtocol::sendCapabilities(resource, self->blur_);
      });
  return self->global_ ? std::move(self) : nullptr;
}

BackgroundEffectManager::~BackgroundEffectManager() {
  detach(&resources_);
  wl_global_destroy(global_);
}

void BackgroundEffectManager::setBlurAvailable(bool available) {
  if (available == blur_)
    return;
  blur_ = available;
  wl_resource *resource;
  wl_resource_for_each(resource, &resources_) {
    BackgroundEffectProtocol::sendCapabilities(resource, blur_);
  }
}

} // namespace kwx::wayland
