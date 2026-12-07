#include "krakenwx/wayland/server/protocols/FractionalScale.hpp"

#include "krakenwx/wayland/server/Surface.hpp"

#include "fractional-scale-v1-protocol.h"

#include <cmath>
#include <unordered_set>

namespace kwx::wayland {

namespace {

std::unordered_set<const Surface *> scaled;

struct Scale {
  Surface *surface;
  wl_resource *resource;
  Signal<>::Connection changed;
  Signal<>::Connection destroying;

  void send() const {
    wp_fractional_scale_v1_send_preferred_scale(
        resource, static_cast<std::uint32_t>(
                      std::lround(surface->preferredScale() * 120)));
  }
  void forget() {
    scaled.erase(surface);
    surface = nullptr;
    changed.disconnect();
    destroying.disconnect();
  }
};

void destroyResource(wl_client *, wl_resource *resource) {
  wl_resource_destroy(resource);
}

const struct wp_fractional_scale_v1_interface kScale = {.destroy =
                                                            destroyResource};

const struct wp_fractional_scale_manager_v1_interface kManager = {
    .destroy = destroyResource,
    .get_fractional_scale =
        [](wl_client *client, wl_resource *resource, std::uint32_t id,
           wl_resource *surfaceResource) {
          Surface *surface = Surface::from(surfaceResource);
          if (scaled.contains(surface)) {
            wl_resource_post_error(
                resource,
                WP_FRACTIONAL_SCALE_MANAGER_V1_ERROR_FRACTIONAL_SCALE_EXISTS,
                "the surface has a fractional scale object");
            return;
          }
          wl_resource *object =
              wl_resource_create(client, &wp_fractional_scale_v1_interface,
                                 wl_resource_get_version(resource), id);
          if (!object) {
            wl_client_post_no_memory(client);
            return;
          }
          auto *scale = new Scale{surface, object, {}, {}};
          scaled.insert(surface);
          wl_resource_set_implementation(
              object, &kScale, scale, [](wl_resource *r) {
                auto *s = static_cast<Scale *>(wl_resource_get_user_data(r));
                if (s->surface)
                  s->forget();
                delete s;
              });
          scale->changed = surface->preferredScaleChanged.connect(
              [scale] { scale->send(); });
          scale->destroying =
              surface->destroying.connect([scale] { scale->forget(); });
          scale->send();
        },
};

} // namespace

std::unique_ptr<FractionalScaleManager>
FractionalScaleManager::create(Display &display) {
  std::unique_ptr<FractionalScaleManager> manager(new FractionalScaleManager);
  manager->global_ = wl_global_create(
      display.native(), &wp_fractional_scale_manager_v1_interface, 1, nullptr,
      [](wl_client *client, void *, std::uint32_t version, std::uint32_t id) {
        wl_resource *resource = wl_resource_create(
            client, &wp_fractional_scale_manager_v1_interface,
            static_cast<int>(version), id);
        if (!resource) {
          wl_client_post_no_memory(client);
          return;
        }
        wl_resource_set_implementation(resource, &kManager, nullptr, nullptr);
      });
  return manager->global_ ? std::move(manager) : nullptr;
}

FractionalScaleManager::~FractionalScaleManager() {
  wl_global_destroy(global_);
}

} // namespace kwx::wayland
