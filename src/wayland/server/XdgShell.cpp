#include "krakenwx/wayland/server/XdgShell.hpp"

#include "wayland/Resources.hpp"

#include "krakenwx/wayland/server/protocols/LayerShell.hpp"

#include "xdg-shell-protocol.h"

#include <algorithm>

namespace kwx::wayland {

// One xdg_wm_base resource. Its xdg_surfaces must go first, except when the
// client disconnects: then this outlives the resource until they are gone.
struct XdgBase {
  XdgShell *shell;
  int surfaces = 0;
  bool resource = true;

  void release() {
    if (!resource && surfaces == 0)
      delete this;
  }
};

namespace {

constexpr std::uint32_t kVersion = 7;

std::uint32_t edges(std::uint32_t value) {
  using P = XdgPositioner;
  switch (value) {
  case XDG_POSITIONER_ANCHOR_TOP:
    return P::Top;
  case XDG_POSITIONER_ANCHOR_BOTTOM:
    return P::Bottom;
  case XDG_POSITIONER_ANCHOR_LEFT:
    return P::Left;
  case XDG_POSITIONER_ANCHOR_RIGHT:
    return P::Right;
  case XDG_POSITIONER_ANCHOR_TOP_LEFT:
    return P::Top | P::Left;
  case XDG_POSITIONER_ANCHOR_BOTTOM_LEFT:
    return P::Bottom | P::Left;
  case XDG_POSITIONER_ANCHOR_TOP_RIGHT:
    return P::Top | P::Right;
  case XDG_POSITIONER_ANCHOR_BOTTOM_RIGHT:
    return P::Bottom | P::Right;
  default:
    return P::None;
  }
}

std::uint32_t flipX(std::uint32_t edges) {
  using P = XdgPositioner;
  const std::uint32_t x = edges & (P::Left | P::Right);
  return (edges & ~(P::Left | P::Right)) | (x == P::Left    ? P::Right
                                            : x == P::Right ? P::Left
                                                            : x);
}

std::uint32_t flipY(std::uint32_t edges) {
  using P = XdgPositioner;
  const std::uint32_t y = edges & (P::Top | P::Bottom);
  return (edges & ~(P::Top | P::Bottom)) | (y == P::Top      ? P::Bottom
                                            : y == P::Bottom ? P::Top
                                                             : y);
}

} // namespace

Rect XdgPositioner::place() const {
  int x = anchor & Left    ? anchorRect.x()
          : anchor & Right ? anchorRect.x() + anchorRect.width()
                           : anchorRect.x() + anchorRect.width() / 2;
  int y = anchor & Top      ? anchorRect.y()
          : anchor & Bottom ? anchorRect.y() + anchorRect.height()
                            : anchorRect.y() + anchorRect.height() / 2;
  if (gravity & Left)
    x -= width;
  else if (!(gravity & Right))
    x -= width / 2;
  if (gravity & Top)
    y -= height;
  else if (!(gravity & Bottom))
    y -= height / 2;
  return {x + offsetX, y + offsetY, width, height};
}

Rect XdgPositioner::unconstrain(const Rect &bounds) const {
  Rect box = place();
  const int left = bounds.x(), right = bounds.x() + bounds.width();
  const int top = bounds.y(), bottom = bounds.y() + bounds.height();
  auto fitsX = [&](const Rect &b) {
    return b.x() >= left && b.x() + b.width() <= right;
  };
  auto fitsY = [&](const Rect &b) {
    return b.y() >= top && b.y() + b.height() <= bottom;
  };
  if (!fitsX(box) && (adjust & FlipX)) {
    XdgPositioner flipped = *this;
    flipped.anchor = flipX(anchor);
    flipped.gravity = flipX(gravity);
    flipped.offsetX = -offsetX;
    if (const Rect f = flipped.place(); fitsX(f))
      box = {f.x(), box.y(), box.width(), box.height()};
  }
  if (!fitsY(box) && (adjust & FlipY)) {
    XdgPositioner flipped = *this;
    flipped.anchor = flipY(anchor);
    flipped.gravity = flipY(gravity);
    flipped.offsetY = -offsetY;
    if (const Rect f = flipped.place(); fitsY(f))
      box = {box.x(), f.y(), box.width(), box.height()};
  }
  if (!fitsX(box) && (adjust & SlideX)) {
    int x = std::min(box.x(), right - box.width());
    box = {std::max(x, left), box.y(), box.width(), box.height()};
  }
  if (!fitsY(box) && (adjust & SlideY)) {
    int y = std::min(box.y(), bottom - box.height());
    box = {box.x(), std::max(y, top), box.width(), box.height()};
  }
  if (!fitsX(box) && (adjust & ResizeX)) {
    const int x = std::max(box.x(), left);
    const int w = std::min(box.x() + box.width(), right) - x;
    if (w > 0)
      box = {x, box.y(), w, box.height()};
  }
  if (!fitsY(box) && (adjust & ResizeY)) {
    const int y = std::max(box.y(), top);
    const int h = std::min(box.y() + box.height(), bottom) - y;
    if (h > 0)
      box = {box.x(), y, box.width(), h};
  }
  return box;
}

// Requests of every xdg-shell interface.
struct XdgProtocol {
  template <typename T> static T *self(wl_resource *resource) {
    return static_cast<T *>(wl_resource_get_user_data(resource));
  }

  // xdg_positioner.
  static constexpr struct xdg_positioner_interface kPositioner = {
      .destroy = destroyResource,
      .set_size =
          [](wl_client *, wl_resource *resource, std::int32_t width,
             std::int32_t height) {
            if (width <= 0 || height <= 0) {
              wl_resource_post_error(resource,
                                     XDG_POSITIONER_ERROR_INVALID_INPUT,
                                     "size must be positive");
              return;
            }
            auto *p = self<XdgPositioner>(resource);
            p->width = width;
            p->height = height;
          },
      .set_anchor_rect =
          [](wl_client *, wl_resource *resource, std::int32_t x, std::int32_t y,
             std::int32_t width, std::int32_t height) {
            if (width < 0 || height < 0) {
              wl_resource_post_error(resource,
                                     XDG_POSITIONER_ERROR_INVALID_INPUT,
                                     "negative anchor rectangle");
              return;
            }
            self<XdgPositioner>(resource)->anchorRect = {x, y, width, height};
          },
      .set_anchor =
          [](wl_client *, wl_resource *resource, std::uint32_t anchor) {
            self<XdgPositioner>(resource)->anchor = edges(anchor);
          },
      .set_gravity =
          [](wl_client *, wl_resource *resource, std::uint32_t gravity) {
            self<XdgPositioner>(resource)->gravity = edges(gravity);
          },
      .set_constraint_adjustment =
          [](wl_client *, wl_resource *resource, std::uint32_t adjust) {
            self<XdgPositioner>(resource)->adjust = adjust & 63;
          },
      .set_offset =
          [](wl_client *, wl_resource *resource, std::int32_t x,
             std::int32_t y) {
            auto *p = self<XdgPositioner>(resource);
            p->offsetX = x;
            p->offsetY = y;
          },
      .set_reactive =
          [](wl_client *, wl_resource *resource) {
            self<XdgPositioner>(resource)->reactive = true;
          },
      .set_parent_size = [](wl_client *, wl_resource *, std::int32_t,
                            std::int32_t) {},
      .set_parent_configure = [](wl_client *, wl_resource *, std::uint32_t) {},
  };

  static const XdgPositioner *positioner(wl_resource *resource) {
    const auto *p = self<XdgPositioner>(resource);
    if (p->width <= 0 || p->anchorRect.width() < 0) {
      wl_resource_post_error(resource, XDG_WM_BASE_ERROR_INVALID_POSITIONER,
                             "positioner without size or anchor rectangle");
      return nullptr;
    }
    return p;
  }

  // xdg_toplevel.
  static void setSize(wl_resource *resource, std::int32_t width,
                      std::int32_t height, bool max) {
    auto *toplevel = self<XdgToplevel>(resource);
    if (!toplevel)
      return;
    if (width < 0 || height < 0) {
      wl_resource_post_error(resource, XDG_TOPLEVEL_ERROR_INVALID_SIZE,
                             "negative size");
      return;
    }
    (max ? toplevel->pendingMaxSize_ : toplevel->pendingMinSize_) =
        Size(width, height);
  }

  static constexpr struct xdg_toplevel_interface kToplevel = {
      .destroy = destroyResource,
      .set_parent =
          [](wl_client *, wl_resource *resource, wl_resource *parentResource) {
            auto *toplevel = self<XdgToplevel>(resource);
            if (!toplevel)
              return;
            if (!toplevel->setParent(parentResource
                                         ? self<XdgToplevel>(parentResource)
                                         : nullptr))
              wl_resource_post_error(
                  resource, XDG_TOPLEVEL_ERROR_INVALID_PARENT, "parent loop");
          },
      .set_title =
          [](wl_client *, wl_resource *resource, const char *title) {
            if (auto *toplevel = self<XdgToplevel>(resource);
                toplevel && toplevel->title_ != title) {
              toplevel->title_ = title;
              toplevel->titleChanged.emit();
            }
          },
      .set_app_id =
          [](wl_client *, wl_resource *resource, const char *appId) {
            if (auto *toplevel = self<XdgToplevel>(resource);
                toplevel && toplevel->appId_ != appId) {
              toplevel->appId_ = appId;
              toplevel->appIdChanged.emit();
            }
          },
      .show_window_menu =
          [](wl_client *, wl_resource *resource, wl_resource *seat,
             std::uint32_t serial, std::int32_t x, std::int32_t y) {
            if (auto *toplevel = self<XdgToplevel>(resource))
              toplevel->requestWindowMenu.emit(seat, serial, x, y);
          },
      .move =
          [](wl_client *, wl_resource *resource, wl_resource *seat,
             std::uint32_t serial) {
            if (auto *toplevel = self<XdgToplevel>(resource))
              toplevel->requestMove.emit(seat, serial);
          },
      .resize =
          [](wl_client *, wl_resource *resource, wl_resource *seat,
             std::uint32_t serial, std::uint32_t edges) {
            auto *toplevel = self<XdgToplevel>(resource);
            if (!toplevel)
              return;
            if (edges == XDG_TOPLEVEL_RESIZE_EDGE_NONE ||
                edges > XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM_RIGHT ||
                (edges & 3) == 3 || (edges & 12) == 12) {
              wl_resource_post_error(resource,
                                     XDG_TOPLEVEL_ERROR_INVALID_RESIZE_EDGE,
                                     "invalid edges %u", edges);
              return;
            }
            toplevel->requestResize.emit(seat, serial, edges);
          },
      .set_max_size =
          [](wl_client *, wl_resource *resource, std::int32_t width,
             std::int32_t height) { setSize(resource, width, height, true); },
      .set_min_size =
          [](wl_client *, wl_resource *resource, std::int32_t width,
             std::int32_t height) { setSize(resource, width, height, false); },
      .set_maximized =
          [](wl_client *, wl_resource *resource) {
            if (auto *toplevel = self<XdgToplevel>(resource))
              toplevel->requestMaximize.emit(true);
          },
      .unset_maximized =
          [](wl_client *, wl_resource *resource) {
            if (auto *toplevel = self<XdgToplevel>(resource))
              toplevel->requestMaximize.emit(false);
          },
      .set_fullscreen =
          [](wl_client *, wl_resource *resource, wl_resource *output) {
            if (auto *toplevel = self<XdgToplevel>(resource))
              toplevel->requestFullscreen.emit(true, output);
          },
      .unset_fullscreen =
          [](wl_client *, wl_resource *resource) {
            if (auto *toplevel = self<XdgToplevel>(resource))
              toplevel->requestFullscreen.emit(false, nullptr);
          },
      .set_minimized =
          [](wl_client *, wl_resource *resource) {
            if (auto *toplevel = self<XdgToplevel>(resource))
              toplevel->requestMinimize.emit();
          },
  };

  // xdg_popup.
  static constexpr struct xdg_popup_interface kPopup = {
      .destroy = destroyResource,
      .grab =
          [](wl_client *, wl_resource *resource, wl_resource *seat,
             std::uint32_t serial) {
            if (auto *popup = self<XdgPopup>(resource))
              popup->requestGrab.emit(seat, serial);
          },
      .reposition =
          [](wl_client *, wl_resource *resource, wl_resource *positioner,
             std::uint32_t token) {
            auto *popup = self<XdgPopup>(resource);
            const XdgPositioner *rules = XdgProtocol::positioner(positioner);
            if (!popup || !rules)
              return;
            popup->positioner_ = *rules;
            popup->repositionToken_ = token;
            popup->repositionPending_ = true;
            if (popup->repositioned.empty())
              popup->configure(rules->place());
            else
              popup->repositioned.emit();
          },
  };

  // xdg_surface.
  static constexpr struct xdg_surface_interface kSurface = {
      .destroy =
          [](wl_client *, wl_resource *resource) {
            auto *xdg = self<XdgSurface>(resource);
            if (xdg && (xdg->toplevel_ || xdg->popup_)) {
              wl_resource_post_error(resource,
                                     XDG_SURFACE_ERROR_DEFUNCT_ROLE_OBJECT,
                                     "the role object still exists");
              return;
            }
            wl_resource_destroy(resource);
          },
      .get_toplevel =
          [](wl_client *client, wl_resource *resource, std::uint32_t id) {
            auto *xdg = self<XdgSurface>(resource);
            if (!xdg)
              return;
            if (xdg->toplevel_ || xdg->popup_) {
              wl_resource_post_error(resource,
                                     XDG_SURFACE_ERROR_ALREADY_CONSTRUCTED,
                                     "the surface already has a role");
              return;
            }
            wl_resource *toplevelResource =
                wl_resource_create(client, &xdg_toplevel_interface,
                                   wl_resource_get_version(resource), id);
            if (!toplevelResource) {
              wl_client_post_no_memory(client);
              return;
            }
            xdg->toplevel_.reset(new XdgToplevel(*xdg, toplevelResource));
            xdg->shell_.newToplevel.emit(*xdg->toplevel_);
          },
      .get_popup =
          [](wl_client *client, wl_resource *resource, std::uint32_t id,
             wl_resource *parentResource, wl_resource *positionerResource) {
            auto *xdg = self<XdgSurface>(resource);
            const XdgPositioner *rules = positioner(positionerResource);
            if (!xdg || !rules)
              return;
            if (xdg->toplevel_ || xdg->popup_) {
              wl_resource_post_error(resource,
                                     XDG_SURFACE_ERROR_ALREADY_CONSTRUCTED,
                                     "the surface already has a role");
              return;
            }
            wl_resource *popupResource =
                wl_resource_create(client, &xdg_popup_interface,
                                   wl_resource_get_version(resource), id);
            if (!popupResource) {
              wl_client_post_no_memory(client);
              return;
            }
            XdgSurface *parent =
                parentResource ? self<XdgSurface>(parentResource) : nullptr;
            xdg->popup_.reset(
                new XdgPopup(*xdg, parent, popupResource, *rules));
            xdg->shell_.newPopup.emit(*xdg->popup_);
            if (parent)
              parent->newPopup.emit(*xdg->popup_);
          },
      .set_window_geometry =
          [](wl_client *, wl_resource *resource, std::int32_t x, std::int32_t y,
             std::int32_t width, std::int32_t height) {
            auto *xdg = self<XdgSurface>(resource);
            if (!xdg)
              return;
            if (width <= 0 || height <= 0) {
              wl_resource_post_error(resource, XDG_SURFACE_ERROR_INVALID_SIZE,
                                     "geometry must have a size");
              return;
            }
            xdg->pendingGeometry_ = Rect(x, y, width, height);
          },
      .ack_configure =
          [](wl_client *, wl_resource *resource, std::uint32_t serial) {
            auto *xdg = self<XdgSurface>(resource);
            if (!xdg)
              return;
            auto it = std::ranges::find(xdg->configures_, serial);
            if (it == xdg->configures_.end()) {
              wl_resource_post_error(resource, XDG_SURFACE_ERROR_INVALID_SERIAL,
                                     "unknown serial %u", serial);
              return;
            }
            xdg->configures_.erase(xdg->configures_.begin(), it + 1);
            xdg->ack(serial);
          },
  };

  // xdg_wm_base.
  static constexpr struct xdg_wm_base_interface kBase = {
      .destroy =
          [](wl_client *, wl_resource *resource) {
            if (self<XdgBase>(resource)->surfaces > 0) {
              wl_resource_post_error(resource,
                                     XDG_WM_BASE_ERROR_DEFUNCT_SURFACES,
                                     "xdg_surfaces still exist");
              return;
            }
            wl_resource_destroy(resource);
          },
      .create_positioner =
          [](wl_client *client, wl_resource *resource, std::uint32_t id) {
            wl_resource *positioner =
                wl_resource_create(client, &xdg_positioner_interface,
                                   wl_resource_get_version(resource), id);
            if (!positioner) {
              wl_client_post_no_memory(client);
              return;
            }
            wl_resource_set_implementation(
                positioner, &kPositioner, new XdgPositioner,
                [](wl_resource *r) { delete self<XdgPositioner>(r); });
          },
      .get_xdg_surface =
          [](wl_client *client, wl_resource *resource, std::uint32_t id,
             wl_resource *surfaceResource) {
            XdgBase *base = self<XdgBase>(resource);
            Surface *surface = Surface::from(surfaceResource);
            if (!base->shell)
              return;
            if (surface->hasBuffer()) {
              wl_resource_post_error(resource,
                                     XDG_WM_BASE_ERROR_INVALID_SURFACE_STATE,
                                     "the surface already has a buffer");
              return;
            }
            wl_resource *xdgResource =
                wl_resource_create(client, &xdg_surface_interface,
                                   wl_resource_get_version(resource), id);
            if (!xdgResource) {
              wl_client_post_no_memory(client);
              return;
            }
            auto role = std::unique_ptr<XdgSurface>(
                new XdgSurface(*base->shell, *surface, xdgResource, base));
            XdgSurface &xdg = *role;
            if (!surface->setRole(std::move(role), resource,
                                  XDG_WM_BASE_ERROR_ROLE))
              return;
            base->shell->newSurface.emit(xdg);
          },
      .pong =
          [](wl_client *client, wl_resource *resource, std::uint32_t) {
            if (XdgShell *shell = self<XdgBase>(resource)->shell)
              shell->pong.emit(client);
          },
  };
};

XdgSurface::XdgSurface(XdgShell &shell, Surface &surface, wl_resource *resource,
                       XdgBase *base)
    : shell_(shell), surface_(surface), resource_(resource), base_(base) {
  ++base->surfaces;
  wl_resource_set_implementation(
      resource, &XdgProtocol::kSurface, this, [](wl_resource *r) {
        if (auto *xdg = XdgProtocol::self<XdgSurface>(r)) {
          xdg->resource_ = nullptr;
          xdg->surface_.resetRole();
        }
      });
}

XdgSurface::~XdgSurface() {
  if (mapped_) {
    mapped_ = false;
    unmapping.emit();
  }
  toplevel_.reset();
  popup_.reset();
  destroying.emit();
  if (resource_)
    wl_resource_set_user_data(resource_, nullptr);
  --base_->surfaces;
  base_->release();
}

Rect XdgSurface::geometry() const {
  return geometry_ ? *geometry_
                   : Rect(0, 0, surface_.width(), surface_.height());
}

std::uint32_t XdgSurface::sendConfigure() {
  const std::uint32_t serial = wl_display_next_serial(shell_.display_);
  configures_.push_back(serial);
  xdg_surface_send_configure(resource_, serial);
  return serial;
}

void XdgSurface::ack(std::uint32_t serial) {
  configured_ = true;
  if (toplevel_)
    toplevel_->acked(serial);
  if (popup_)
    popup_->acked(serial);
  acked.emit(serial);
}

bool XdgSurface::precommit(const SurfaceState &state) {
  if (!toplevel_ && !popup_) {
    wl_resource_post_error(resource_, XDG_SURFACE_ERROR_NOT_CONSTRUCTED,
                           "commit without a role");
    return false;
  }
  if ((state.fields & SurfaceState::BufferField) && state.buffer &&
      !configured_) {
    wl_resource_post_error(resource_, XDG_SURFACE_ERROR_UNCONFIGURED_BUFFER,
                           "buffer before the first configure");
    return false;
  }
  return true;
}

void XdgSurface::applied() {
  if (!initialCommitted_) {
    initialCommitted_ = true;
    initialCommit.emit();
    // Nobody configured it: tell the client to pick its own size.
    if (configures_.empty() && !configured_ && resource_) {
      if (toplevel_)
        toplevel_->configure({});
      else if (popup_)
        popup_->configure(popup_->positioner_.place());
    }
    return;
  }
  if (pendingGeometry_)
    geometry_ = pendingGeometry_;
  if (toplevel_)
    toplevel_->applied();
  if (popup_)
    popup_->applied();
  if (!mapped_ && configured_ && surface_.hasBuffer()) {
    mapped_ = true;
    mapping.emit();
  } else if (mapped_ && !surface_.hasBuffer()) {
    reset();
    return;
  }
  if (mapped_)
    committed.emit();
}

void XdgSurface::reset() {
  if (mapped_) {
    mapped_ = false;
    unmapping.emit();
  }
  configured_ = initialCommitted_ = false;
  configures_.clear();
  geometry_.reset();
  pendingGeometry_.reset();
  if (toplevel_) {
    toplevel_->current_ = {};
    toplevel_->acked_.reset();
    toplevel_->sent_.clear();
  }
  if (popup_) {
    popup_->acked_.reset();
    popup_->sent_.clear();
  }
}

XdgToplevel *XdgToplevel::from(wl_resource *resource) {
  return wl_resource_instance_of(resource, &xdg_toplevel_interface,
                                 &XdgProtocol::kToplevel)
             ? XdgProtocol::self<XdgToplevel>(resource)
             : nullptr;
}

XdgPopup *XdgPopup::from(wl_resource *resource) {
  return wl_resource_instance_of(resource, &xdg_popup_interface,
                                 &XdgProtocol::kPopup)
             ? XdgProtocol::self<XdgPopup>(resource)
             : nullptr;
}

XdgToplevel::XdgToplevel(XdgSurface &xdg, wl_resource *resource)
    : xdg_(xdg), resource_(resource) {
  wl_resource_set_implementation(
      resource, &XdgProtocol::kToplevel, this, [](wl_resource *r) {
        if (auto *toplevel = XdgProtocol::self<XdgToplevel>(r)) {
          toplevel->resource_ = nullptr;
          XdgSurface &xdg = toplevel->xdg_;
          xdg.reset();
          xdg.toplevel_.reset();
        }
      });
  if (wl_resource_get_version(resource) >=
      XDG_TOPLEVEL_WM_CAPABILITIES_SINCE_VERSION) {
    wl_array capabilities;
    wl_array_init(&capabilities);
    for (const std::uint32_t capability :
         {XDG_TOPLEVEL_WM_CAPABILITIES_WINDOW_MENU,
          XDG_TOPLEVEL_WM_CAPABILITIES_MAXIMIZE,
          XDG_TOPLEVEL_WM_CAPABILITIES_FULLSCREEN,
          XDG_TOPLEVEL_WM_CAPABILITIES_MINIMIZE})
      *static_cast<std::uint32_t *>(
          wl_array_add(&capabilities, sizeof capability)) = capability;
    xdg_toplevel_send_wm_capabilities(resource, &capabilities);
    wl_array_release(&capabilities);
  }
}

XdgToplevel::~XdgToplevel() {
  destroying.emit();
  if (resource_)
    wl_resource_set_user_data(resource_, nullptr);
}

bool XdgToplevel::setParent(XdgToplevel *parent) {
  for (XdgToplevel *p = parent; p; p = p->parent_)
    if (p == this)
      return false;
  parent_ = parent;
  layerParent_ = nullptr;
  parentDestroying_ = parent ? parent->destroying.connect([this] {
    parent_ = nullptr;
    parentDestroying_.disconnect();
    parentChanged.emit();
  })
                             : Signal<>::Connection();
  parentChanged.emit();
  return true;
}

void XdgToplevel::setLayerParent(LayerSurface *parent) {
  parent_ = nullptr;
  layerParent_ = parent;
  parentDestroying_ = parent ? parent->destroying.connect([this] {
    layerParent_ = nullptr;
    parentDestroying_.disconnect();
    parentChanged.emit();
  })
                             : Signal<>::Connection();
  parentChanged.emit();
}

std::uint32_t XdgToplevel::configure(const XdgToplevelConfigure &state) {
  if (!resource_ || !xdg_.resource_)
    return 0;
  const std::uint32_t version =
      static_cast<std::uint32_t>(wl_resource_get_version(resource_));
  wl_array states;
  wl_array_init(&states);
  auto add = [&](bool on, std::uint32_t value, std::uint32_t since) {
    if (on && version >= since)
      *static_cast<std::uint32_t *>(wl_array_add(&states, sizeof value)) =
          value;
  };
  using P = XdgPositioner;
  add(state.maximized, XDG_TOPLEVEL_STATE_MAXIMIZED, 1);
  add(state.fullscreen, XDG_TOPLEVEL_STATE_FULLSCREEN, 1);
  add(state.resizing, XDG_TOPLEVEL_STATE_RESIZING, 1);
  add(state.activated, XDG_TOPLEVEL_STATE_ACTIVATED, 1);
  add(state.tiled & P::Left, XDG_TOPLEVEL_STATE_TILED_LEFT, 2);
  add(state.tiled & P::Right, XDG_TOPLEVEL_STATE_TILED_RIGHT, 2);
  add(state.tiled & P::Top, XDG_TOPLEVEL_STATE_TILED_TOP, 2);
  add(state.tiled & P::Bottom, XDG_TOPLEVEL_STATE_TILED_BOTTOM, 2);
  add(state.suspended, XDG_TOPLEVEL_STATE_SUSPENDED, 6);
  add(state.constrained & P::Left, XDG_TOPLEVEL_STATE_CONSTRAINED_LEFT, 7);
  add(state.constrained & P::Right, XDG_TOPLEVEL_STATE_CONSTRAINED_RIGHT, 7);
  add(state.constrained & P::Top, XDG_TOPLEVEL_STATE_CONSTRAINED_TOP, 7);
  add(state.constrained & P::Bottom, XDG_TOPLEVEL_STATE_CONSTRAINED_BOTTOM, 7);
  if (state.bounds && version >= XDG_TOPLEVEL_CONFIGURE_BOUNDS_SINCE_VERSION)
    xdg_toplevel_send_configure_bounds(resource_, state.bounds->width(),
                                       state.bounds->height());
  xdg_toplevel_send_configure(resource_, state.width, state.height, &states);
  wl_array_release(&states);
  const std::uint32_t serial = xdg_.sendConfigure();
  sent_.emplace_back(serial, state);
  return serial;
}

void XdgToplevel::close() {
  if (resource_)
    xdg_toplevel_send_close(resource_);
}

void XdgToplevel::acked(std::uint32_t serial) {
  auto it = std::ranges::find(
      sent_, serial, &std::pair<std::uint32_t, XdgToplevelConfigure>::first);
  if (it == sent_.end())
    return;
  acked_ = it->second;
  sent_.erase(sent_.begin(), it + 1);
}

void XdgToplevel::applied() {
  if (acked_) {
    current_ = *acked_;
    acked_.reset();
  }
  minSize_ = pendingMinSize_;
  maxSize_ = pendingMaxSize_;
  if (maxSize_.width() > 0 && minSize_.width() > maxSize_.width())
    wl_resource_post_error(resource_, XDG_TOPLEVEL_ERROR_INVALID_SIZE,
                           "minimum width above the maximum");
  else if (maxSize_.height() > 0 && minSize_.height() > maxSize_.height())
    wl_resource_post_error(resource_, XDG_TOPLEVEL_ERROR_INVALID_SIZE,
                           "minimum height above the maximum");
}

XdgPopup::XdgPopup(XdgSurface &xdg, XdgSurface *parent, wl_resource *resource,
                   const XdgPositioner &positioner)
    : xdg_(xdg), parent_(parent),
      parentSurface_(parent ? &parent->surface() : nullptr),
      resource_(resource), positioner_(positioner),
      geometry_(positioner.place()) {
  wl_resource_set_implementation(
      resource, &XdgProtocol::kPopup, this, [](wl_resource *r) {
        if (auto *popup = XdgProtocol::self<XdgPopup>(r)) {
          popup->resource_ = nullptr;
          XdgSurface &xdg = popup->xdg_;
          xdg.reset();
          xdg.popup_.reset();
        }
      });
  if (parent)
    parentDestroying_ = parent->destroying.connect([this] {
      parent_ = nullptr;
      parentSurface_ = nullptr;
      parentDestroying_.disconnect();
      dismiss();
    });
}

XdgPopup::~XdgPopup() {
  destroying.emit();
  if (resource_)
    wl_resource_set_user_data(resource_, nullptr);
}

void XdgPopup::setParent(Surface &surface) {
  parentSurface_ = &surface;
  parentDestroying_ = surface.destroying.connect([this] {
    parentSurface_ = nullptr;
    parentDestroying_.disconnect();
    dismiss();
  });
}

std::uint32_t XdgPopup::configure(const Rect &box) {
  if (!resource_ || !xdg_.resource_)
    return 0;
  if (repositionPending_) {
    repositionPending_ = false;
    xdg_popup_send_repositioned(resource_, repositionToken_);
  }
  xdg_popup_send_configure(resource_, box.x(), box.y(), box.width(),
                           box.height());
  const std::uint32_t serial = xdg_.sendConfigure();
  sent_.emplace_back(serial, box);
  return serial;
}

std::uint32_t XdgPopup::unconstrain(const Rect &bounds) {
  return configure(positioner_.unconstrain(bounds));
}

void XdgPopup::dismiss() {
  if (dismissed_ || !resource_)
    return;
  dismissed_ = true;
  xdg_popup_send_popup_done(resource_);
}

void XdgPopup::acked(std::uint32_t serial) {
  auto it =
      std::ranges::find(sent_, serial, &std::pair<std::uint32_t, Rect>::first);
  if (it == sent_.end())
    return;
  acked_ = it->second;
  sent_.erase(sent_.begin(), it + 1);
}

void XdgPopup::applied() {
  if (acked_) {
    geometry_ = *acked_;
    acked_.reset();
  }
}

XdgShell::XdgShell(wl_display *display) : display_(display) {
  wl_list_init(&resources_);
}

std::unique_ptr<XdgShell> XdgShell::create(Display &display) {
  std::unique_ptr<XdgShell> shell(new XdgShell(display.native()));
  shell->global_ = wl_global_create(
      display.native(), &xdg_wm_base_interface, kVersion, shell.get(),
      [](wl_client *client, void *data, std::uint32_t version,
         std::uint32_t id) {
        auto *self = static_cast<XdgShell *>(data);
        wl_resource *resource = wl_resource_create(
            client, &xdg_wm_base_interface, static_cast<int>(version), id);
        if (!resource) {
          wl_client_post_no_memory(client);
          return;
        }
        wl_resource_set_implementation(
            resource, &XdgProtocol::kBase, new XdgBase{self},
            [](wl_resource *r) {
              wl_list_remove(wl_resource_get_link(r));
              XdgBase *base = XdgProtocol::self<XdgBase>(r);
              base->resource = false;
              base->release();
            });
        wl_list_insert(&self->resources_, wl_resource_get_link(resource));
      });
  return shell->global_ ? std::move(shell) : nullptr;
}

XdgShell::~XdgShell() {
  wl_resource *resource;
  wl_resource_for_each(resource, &resources_)
      XdgProtocol::self<XdgBase>(resource)
          ->shell = nullptr;
  wl_global_destroy(global_);
}

void XdgShell::ping(XdgSurface &surface) {
  wl_resource *resource;
  wl_resource_for_each(resource, &resources_) {
    if (wl_resource_get_client(resource) == surface.surface().client()) {
      xdg_wm_base_send_ping(resource, wl_display_next_serial(display_));
      return;
    }
  }
}

} // namespace kwx::wayland
