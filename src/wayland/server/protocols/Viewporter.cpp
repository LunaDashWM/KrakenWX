#include "krakenwx/wayland/server/protocols/Viewporter.hpp"

#include "krakenwx/wayland/server/Surface.hpp"

#include "viewporter-protocol.h"

#include <cmath>
#include <unordered_set>

namespace kwx::wayland {

namespace {

// Surfaces with a wp_viewport.
std::unordered_set<const Surface *> viewed;

struct Viewport {
  Surface *surface;
  wl_resource *resource;
  Signal<>::Connection destroying;
  Signal<const SurfaceState &, bool &>::Connection validating;

  Viewport(Surface &surface, wl_resource *resource)
      : surface(&surface), resource(resource) {
    viewed.insert(&surface);
    destroying = surface.destroying.connect([this] { forget(); });
    validating = surface.validating.connect(
        [this](const SurfaceState &state, bool &valid) {
          valid = valid && validate(state);
        });
  }
  ~Viewport() {
    if (!surface)
      return;
    // Without a viewport the next commit shows the plain buffer.
    SurfaceState &pending = surface->pending();
    pending.viewportSource.reset();
    pending.viewportWidth = pending.viewportHeight = 0;
    pending.fields |= SurfaceState::ViewportSourceField |
                      SurfaceState::ViewportDestinationField;
    forget();
  }

  void forget() {
    viewed.erase(surface);
    surface = nullptr;
    destroying.disconnect();
    validating.disconnect();
  }

  bool validate(const SurfaceState &pending) const {
    const SurfaceState &current = surface->current();
    using S = SurfaceState;
    const auto &buffer =
        pending.fields & S::BufferField ? pending.buffer : current.buffer;
    if (!buffer)
      return true;
    const auto &source = pending.fields & S::ViewportSourceField
                             ? pending.viewportSource
                             : current.viewportSource;
    const int width = pending.fields & S::ViewportDestinationField
                          ? pending.viewportWidth
                          : current.viewportWidth;
    if (!source)
      return true;
    const Transform transform = pending.fields & S::TransformField
                                    ? pending.transform
                                    : current.transform;
    const int scale =
        pending.fields & S::ScaleField ? pending.scale : current.scale;
    float w = static_cast<float>(buffer->width()) / static_cast<float>(scale);
    float h = static_cast<float>(buffer->height()) / static_cast<float>(scale);
    if (swapsAxes(transform))
      std::swap(w, h);
    if (source->x + source->width > w || source->y + source->height > h) {
      wl_resource_post_error(resource, WP_VIEWPORT_ERROR_OUT_OF_BUFFER,
                             "source outside the buffer");
      return false;
    }
    if (width == 0 && (std::trunc(source->width) != source->width ||
                       std::trunc(source->height) != source->height)) {
      wl_resource_post_error(resource, WP_VIEWPORT_ERROR_BAD_SIZE,
                             "fractional source size without destination");
      return false;
    }
    return true;
  }
};

Viewport *viewport(wl_resource *resource) {
  auto *viewport = static_cast<Viewport *>(wl_resource_get_user_data(resource));
  if (!viewport->surface) {
    wl_resource_post_error(resource, WP_VIEWPORT_ERROR_NO_SURFACE,
                           "the surface is gone");
    return nullptr;
  }
  return viewport;
}

const struct wp_viewport_interface kViewport = {
    .destroy = [](wl_client *,
                  wl_resource *resource) { wl_resource_destroy(resource); },
    .set_source =
        [](wl_client *, wl_resource *resource, wl_fixed_t x, wl_fixed_t y,
           wl_fixed_t width, wl_fixed_t height) {
          Viewport *v = viewport(resource);
          if (!v)
            return;
          SurfaceState &pending = v->surface->pending();
          const double fx = wl_fixed_to_double(x), fy = wl_fixed_to_double(y);
          const double fw = wl_fixed_to_double(width),
                       fh = wl_fixed_to_double(height);
          if (fx == -1 && fy == -1 && fw == -1 && fh == -1) {
            pending.viewportSource.reset();
          } else if (fx < 0 || fy < 0 || fw <= 0 || fh <= 0) {
            wl_resource_post_error(resource, WP_VIEWPORT_ERROR_BAD_VALUE,
                                   "invalid source");
            return;
          } else {
            pending.viewportSource =
                render::Box{static_cast<float>(fx), static_cast<float>(fy),
                            static_cast<float>(fw), static_cast<float>(fh)};
          }
          pending.fields |= SurfaceState::ViewportSourceField;
        },
    .set_destination =
        [](wl_client *, wl_resource *resource, std::int32_t width,
           std::int32_t height) {
          Viewport *v = viewport(resource);
          if (!v)
            return;
          if (!(width == -1 && height == -1) && (width <= 0 || height <= 0)) {
            wl_resource_post_error(resource, WP_VIEWPORT_ERROR_BAD_VALUE,
                                   "invalid destination");
            return;
          }
          SurfaceState &pending = v->surface->pending();
          pending.viewportWidth = width > 0 ? width : 0;
          pending.viewportHeight = height > 0 ? height : 0;
          pending.fields |= SurfaceState::ViewportDestinationField;
        },
};

const struct wp_viewporter_interface kViewporter = {
    .destroy = [](wl_client *,
                  wl_resource *resource) { wl_resource_destroy(resource); },
    .get_viewport =
        [](wl_client *client, wl_resource *resource, std::uint32_t id,
           wl_resource *surfaceResource) {
          Surface *surface = Surface::from(surfaceResource);
          if (viewed.contains(surface)) {
            wl_resource_post_error(resource,
                                   WP_VIEWPORTER_ERROR_VIEWPORT_EXISTS,
                                   "the surface has a viewport");
            return;
          }
          wl_resource *viewport =
              wl_resource_create(client, &wp_viewport_interface, 1, id);
          if (!viewport) {
            wl_client_post_no_memory(client);
            return;
          }
          wl_resource_set_implementation(
              viewport, &kViewport, new Viewport(*surface, viewport),
              [](wl_resource *r) {
                delete static_cast<Viewport *>(wl_resource_get_user_data(r));
              });
        },
};

} // namespace

std::unique_ptr<Viewporter> Viewporter::create(Display &display) {
  std::unique_ptr<Viewporter> viewporter(new Viewporter);
  viewporter->global_ = wl_global_create(
      display.native(), &wp_viewporter_interface, 1, nullptr,
      [](wl_client *client, void *, std::uint32_t version, std::uint32_t id) {
        wl_resource *resource = wl_resource_create(
            client, &wp_viewporter_interface, static_cast<int>(version), id);
        if (!resource) {
          wl_client_post_no_memory(client);
          return;
        }
        wl_resource_set_implementation(resource, &kViewporter, nullptr,
                                       nullptr);
      });
  return viewporter->global_ ? std::move(viewporter) : nullptr;
}

Viewporter::~Viewporter() { wl_global_destroy(global_); }

} // namespace kwx::wayland
