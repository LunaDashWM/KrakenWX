#include "krakenwx/wayland/server/protocols/LayerShell.hpp"

#include "wayland/Resources.hpp"

#include "krakenwx/wayland/server/OutputGlobal.hpp"
#include "krakenwx/wayland/server/XdgShell.hpp"

// The generated header names an argument `namespace`.
#define namespace namespace_
#include "wlr-layer-shell-unstable-v1-protocol.h"
#undef namespace

#include <algorithm>

namespace kwx::wayland {

namespace {

constexpr std::uint32_t kVersion = 4;
constexpr std::uint32_t kHorizontal = LayerState::Left | LayerState::Right;
constexpr std::uint32_t kVertical = LayerState::Top | LayerState::Bottom;

// One axis: where a surface of `size` (0: fill) goes in [start, start +
// length) given which of its two edges are anchored.
std::pair<int, int> place(int start, int length, int size, bool low, bool high,
                          int marginLow, int marginHigh) {
  if (low && high) {
    const int available = length - marginLow - marginHigh;
    const int extent = size ? std::min(size, available) : available;
    return {start + marginLow + (available - extent) / 2, extent};
  }
  if (low)
    return {start + marginLow, size};
  if (high)
    return {start + length - size - marginHigh, size};
  return {start + (length - size) / 2, size};
}

} // namespace

Rect LayerSurface::place(const Rect &outputBox, Rect &usable) const {
  const LayerState &s = current_;
  const Rect bounds = s.exclusiveZone == -1 ? outputBox : usable;
  const auto [x, w] = wayland::place(
      bounds.x(), bounds.width(), s.width, s.anchor & LayerState::Left,
      s.anchor & LayerState::Right, s.marginLeft, s.marginRight);
  const auto [y, h] = wayland::place(
      bounds.y(), bounds.height(), s.height, s.anchor & LayerState::Top,
      s.anchor & LayerState::Bottom, s.marginTop, s.marginBottom);
  if (s.exclusiveZone > 0) {
    // The zone is on the one edge anchored alone or with both of its
    // neighbours.
    const std::uint32_t a = s.anchor;
    int left = usable.x(), top = usable.y();
    int right = usable.x() + usable.width();
    int bottom = usable.y() + usable.height();
    if (a == LayerState::Top || a == (LayerState::Top | kHorizontal))
      top += s.exclusiveZone + s.marginTop;
    else if (a == LayerState::Bottom || a == (LayerState::Bottom | kHorizontal))
      bottom -= s.exclusiveZone + s.marginBottom;
    else if (a == LayerState::Left || a == (LayerState::Left | kVertical))
      left += s.exclusiveZone + s.marginLeft;
    else if (a == LayerState::Right || a == (LayerState::Right | kVertical))
      right -= s.exclusiveZone + s.marginRight;
    usable =
        Rect(left, top, std::max(0, right - left), std::max(0, bottom - top));
  }
  return Rect(x, y, w, h);
}

struct LayerShellProtocol {
  static LayerSurface *self(wl_resource *resource) {
    return static_cast<LayerSurface *>(wl_resource_get_user_data(resource));
  }

  static bool validLayer(std::uint32_t layer) {
    return layer <= ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY;
  }

  static constexpr struct zwlr_layer_surface_v1_interface kSurface = {
      .set_size =
          [](wl_client *, wl_resource *resource, std::uint32_t width,
             std::uint32_t height) {
            if (auto *s = self(resource)) {
              s->pending_.width = static_cast<int>(width);
              s->pending_.height = static_cast<int>(height);
            }
          },
      .set_anchor =
          [](wl_client *, wl_resource *resource, std::uint32_t anchor) {
            if (anchor > (kHorizontal | kVertical)) {
              wl_resource_post_error(resource,
                                     ZWLR_LAYER_SURFACE_V1_ERROR_INVALID_ANCHOR,
                                     "invalid anchor %u", anchor);
              return;
            }
            if (auto *s = self(resource))
              s->pending_.anchor = anchor;
          },
      .set_exclusive_zone =
          [](wl_client *, wl_resource *resource, std::int32_t zone) {
            if (auto *s = self(resource))
              s->pending_.exclusiveZone = std::max(zone, -1);
          },
      .set_margin =
          [](wl_client *, wl_resource *resource, std::int32_t top,
             std::int32_t right, std::int32_t bottom, std::int32_t left) {
            if (auto *s = self(resource)) {
              s->pending_.marginTop = top;
              s->pending_.marginRight = right;
              s->pending_.marginBottom = bottom;
              s->pending_.marginLeft = left;
            }
          },
      .set_keyboard_interactivity =
          [](wl_client *, wl_resource *resource, std::uint32_t keyboard) {
            const std::uint32_t last =
                wl_resource_get_version(resource) >= 4
                    ? ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND
                    : ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE;
            if (keyboard > last) {
              wl_resource_post_error(
                  resource,
                  ZWLR_LAYER_SURFACE_V1_ERROR_INVALID_KEYBOARD_INTERACTIVITY,
                  "invalid keyboard interactivity %u", keyboard);
              return;
            }
            if (auto *s = self(resource))
              s->pending_.keyboard =
                  static_cast<LayerState::Keyboard>(keyboard);
          },
      .get_popup =
          [](wl_client *, wl_resource *resource, wl_resource *popupResource) {
            auto *s = self(resource);
            XdgPopup *popup = XdgPopup::from(popupResource);
            if (!s || !popup)
              return;
            popup->setParent(s->surface_);
            s->newPopup.emit(*popup);
          },
      .ack_configure =
          [](wl_client *, wl_resource *resource, std::uint32_t serial) {
            auto *s = self(resource);
            if (!s)
              return;
            const auto it = std::ranges::find(
                s->sent_, serial, &std::pair<std::uint32_t, Size>::first);
            if (it == s->sent_.end()) {
              wl_resource_post_error(
                  resource, ZWLR_LAYER_SURFACE_V1_ERROR_INVALID_SURFACE_STATE,
                  "wrong configure serial %u", serial);
              return;
            }
            s->acked_ = it->second;
            s->sent_.erase(s->sent_.begin(), it + 1);
            s->configured_ = true;
          },
      .destroy = destroyResource,
      .set_layer =
          [](wl_client *, wl_resource *resource, std::uint32_t layer) {
            if (!validLayer(layer)) {
              wl_resource_post_error(resource,
                                     ZWLR_LAYER_SHELL_V1_ERROR_INVALID_LAYER,
                                     "invalid layer %u", layer);
              return;
            }
            if (auto *s = self(resource))
              s->pending_.layer = static_cast<LayerState::Layer>(layer);
          },
  };

  static constexpr struct zwlr_layer_shell_v1_interface kShell = {
      .get_layer_surface =
          [](wl_client *client, wl_resource *resource, std::uint32_t id,
             wl_resource *surfaceResource, wl_resource *outputResource,
             std::uint32_t layer, const char *nameSpace) {
            auto *shell =
                static_cast<LayerShell *>(wl_resource_get_user_data(resource));
            Surface *surface = Surface::from(surfaceResource);
            if (!validLayer(layer)) {
              wl_resource_post_error(resource,
                                     ZWLR_LAYER_SHELL_V1_ERROR_INVALID_LAYER,
                                     "invalid layer %u", layer);
              return;
            }
            if (surface->hasBuffer()) {
              wl_resource_post_error(
                  resource, ZWLR_LAYER_SHELL_V1_ERROR_ALREADY_CONSTRUCTED,
                  "the surface has a buffer");
              return;
            }
            wl_resource *layerResource =
                wl_resource_create(client, &zwlr_layer_surface_v1_interface,
                                   wl_resource_get_version(resource), id);
            if (!layerResource) {
              wl_client_post_no_memory(client);
              return;
            }
            std::unique_ptr<LayerSurface> role(new LayerSurface(
                *surface, layerResource,
                outputResource ? OutputGlobal::from(outputResource) : nullptr,
                static_cast<LayerState::Layer>(layer), nameSpace));
            LayerSurface *layerSurface = role.get();
            if (!surface->setRole(std::move(role), resource,
                                  ZWLR_LAYER_SHELL_V1_ERROR_ROLE))
              return;
            if (shell)
              shell->newSurface.emit(*layerSurface);
          },
      .destroy = destroyResource,
  };
};

LayerSurface::LayerSurface(Surface &surface, wl_resource *resource,
                           OutputGlobal *output, LayerState::Layer layer,
                           std::string nameSpace)
    : surface_(surface), resource_(resource), output_(output),
      namespace_(std::move(nameSpace)) {
  pending_.layer = current_.layer = layer;
  if (output)
    outputDestroying_ = output->destroying.connect([this] {
      output_ = nullptr;
      outputDestroying_.disconnect();
    });
  wl_resource_set_implementation(
      resource, &LayerShellProtocol::kSurface, this, [](wl_resource *r) {
        if (LayerSurface *s = LayerShellProtocol::self(r)) {
          s->resource_ = nullptr;
          s->surface_.resetRole();
        }
      });
}

LayerSurface::~LayerSurface() {
  if (mapped_)
    unmapping.emit();
  destroying.emit();
  if (resource_)
    wl_resource_set_user_data(resource_, nullptr);
}

bool LayerSurface::precommit(const SurfaceState &pending) {
  if (!resource_)
    return true;
  if (!configured_ && (pending.fields & SurfaceState::BufferField) &&
      pending.buffer) {
    wl_resource_post_error(resource_,
                           ZWLR_LAYER_SURFACE_V1_ERROR_INVALID_SURFACE_STATE,
                           "a buffer before the first configure");
    return false;
  }
  if ((pending_.width == 0 && (pending_.anchor & kHorizontal) != kHorizontal) ||
      (pending_.height == 0 && (pending_.anchor & kVertical) != kVertical)) {
    wl_resource_post_error(resource_, ZWLR_LAYER_SURFACE_V1_ERROR_INVALID_SIZE,
                           "a size of 0 needs both opposite anchors");
    return false;
  }
  return true;
}

void LayerSurface::applied() {
  current_ = pending_;
  if (acked_) {
    size_ = *acked_;
    acked_.reset();
  }
  if (!surface_.hasBuffer()) {
    if (mapped_)
      unmap();
    if (!initialCommitted_) {
      initialCommitted_ = true;
      initialCommit.emit();
    }
    return;
  }
  if (configured_ && !mapped_) {
    mapped_ = true;
    mapping.emit();
  }
  if (mapped_)
    committed.emit();
}

void LayerSurface::unmap() {
  mapped_ = false;
  configured_ = false;
  initialCommitted_ = false;
  sent_.clear();
  unmapping.emit();
}

std::uint32_t LayerSurface::configure(int width, int height) {
  if (!resource_)
    return 0;
  const std::uint32_t serial = wl_display_next_serial(
      wl_client_get_display(wl_resource_get_client(resource_)));
  zwlr_layer_surface_v1_send_configure(resource_, serial,
                                       static_cast<std::uint32_t>(width),
                                       static_cast<std::uint32_t>(height));
  sent_.emplace_back(serial, Size{width, height});
  return serial;
}

void LayerSurface::close() {
  if (resource_)
    zwlr_layer_surface_v1_send_closed(resource_);
}

LayerShell::LayerShell(wl_display *display) {
  wl_list_init(&resources_);
  global_ = wl_global_create(
      display, &zwlr_layer_shell_v1_interface, kVersion, this,
      [](wl_client *client, void *data, std::uint32_t version,
         std::uint32_t id) {
        wl_resource *resource =
            wl_resource_create(client, &zwlr_layer_shell_v1_interface,
                               static_cast<int>(version), id);
        if (!resource) {
          wl_client_post_no_memory(client);
          return;
        }
        wl_resource_set_implementation(resource, &LayerShellProtocol::kShell,
                                       data, unlink);
        wl_list_insert(&static_cast<LayerShell *>(data)->resources_,
                       wl_resource_get_link(resource));
      });
}

std::unique_ptr<LayerShell> LayerShell::create(Display &display) {
  std::unique_ptr<LayerShell> shell(new LayerShell(display.native()));
  return shell->global_ ? std::move(shell) : nullptr;
}

LayerShell::~LayerShell() {
  detach(&resources_);
  wl_global_destroy(global_);
}

} // namespace kwx::wayland
