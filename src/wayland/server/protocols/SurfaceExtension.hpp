#pragma once

#include "krakenwx/wayland/server/Surface.hpp"

#include <wayland-server-core.h>

#include <unordered_map>

namespace kwx::wayland {

// The one object of a protocol for a surface (a viewport, a FIFO...), owned
// by its resource. When the surface goes first, `surface_` becomes null and
// the derived class's surfaceGone() runs.
template <typename Self> class SurfaceExtension {
public:
  static Self *find(const Surface &surface) {
    const auto it = map_.find(&surface);
    return it == map_.end() ? nullptr : it->second;
  }

  // Creates the resource for `surface`; posts `existsError` on `parent` when
  // the surface has one.
  template <typename... Args>
  static Self *create(wl_client *client, wl_resource *parent,
                      const wl_interface *iface, const void *impl,
                      std::uint32_t id, wl_resource *surfaceResource,
                      std::uint32_t existsError, Args &&...args) {
    Surface *surface = Surface::from(surfaceResource);
    if (map_.contains(surface)) {
      wl_resource_post_error(parent, existsError,
                             "the surface already has a %s", iface->name);
      return nullptr;
    }
    wl_resource *resource =
        wl_resource_create(client, iface, wl_resource_get_version(parent), id);
    if (!resource) {
      wl_client_post_no_memory(client);
      return nullptr;
    }
    auto *self = new Self(*surface, resource, std::forward<Args>(args)...);
    wl_resource_set_implementation(resource, impl, self, [](wl_resource *r) {
      delete static_cast<Self *>(wl_resource_get_user_data(r));
    });
    return self;
  }

  static Self *from(wl_resource *resource) {
    return static_cast<Self *>(wl_resource_get_user_data(resource));
  }

  // Null once the surface is gone.
  Surface *surface() const { return surface_; }
  wl_resource *resource() const { return resource_; }

protected:
  SurfaceExtension(Surface &surface, wl_resource *resource)
      : surface_(&surface), resource_(resource) {
    map_[&surface] = static_cast<Self *>(this);
    destroying_ = surface.destroying.connect([this] {
      static_cast<Self *>(this)->surfaceGone();
      forget();
    });
  }
  ~SurfaceExtension() { forget(); }
  SurfaceExtension(const SurfaceExtension &) = delete;
  SurfaceExtension &operator=(const SurfaceExtension &) = delete;

  void surfaceGone() {}
  void forget() {
    if (!surface_)
      return;
    map_.erase(surface_);
    surface_ = nullptr;
    destroying_.disconnect();
  }

  Surface *surface_;
  wl_resource *resource_;

private:
  Signal<>::Connection destroying_;
  inline static std::unordered_map<const Surface *, Self *> map_;
};

// A global whose resources need no data of the global's owner.
struct GlobalImpl {
  const wl_interface *iface;
  const void *impl;
};

inline wl_global *createGlobal(Display &display, const GlobalImpl &global,
                               int version) {
  return wl_global_create(
      display.native(), global.iface, version,
      const_cast<GlobalImpl *>(&global),
      [](wl_client *client, void *data, std::uint32_t v, std::uint32_t id) {
        const auto *g = static_cast<const GlobalImpl *>(data);
        wl_resource *resource =
            wl_resource_create(client, g->iface, static_cast<int>(v), id);
        if (!resource) {
          wl_client_post_no_memory(client);
          return;
        }
        wl_resource_set_implementation(resource, g->impl, nullptr, nullptr);
      });
}

} // namespace kwx::wayland
