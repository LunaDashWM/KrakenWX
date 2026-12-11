#include "krakenwx/wayland/server/Surface.hpp"

#include "wayland/Resources.hpp"

#include "krakenwx/wayland/server/ClientBuffer.hpp"

#include <drm_fourcc.h>
#include <wayland-server-protocol.h>

#include <algorithm>
#include <climits>
#include <cmath>

namespace kwx::wayland {

namespace {

constexpr std::uint32_t kCompositorVersion = 6;

// Client rectangles may reach INT32_MAX ("everything"): keep them in range.
Rect clientRect(std::int32_t x, std::int32_t y, std::int32_t width,
                std::int32_t height) {
  if (width <= 0 || height <= 0)
    return {};
  const std::int64_t right =
      std::min<std::int64_t>(static_cast<std::int64_t>(x) + width, INT_MAX / 2);
  const std::int64_t bottom = std::min<std::int64_t>(
      static_cast<std::int64_t>(y) + height, INT_MAX / 2);
  const int left = std::max(x, INT_MIN / 2), top = std::max(y, INT_MIN / 2);
  return {left, top, static_cast<int>(right - left),
          static_cast<int>(bottom - top)};
}

// Moves the set fields of `from` into `to`. Offsets add up while a state is
// cached.
void move(SurfaceState &from, SurfaceState &to, bool accumulate) {
  using S = SurfaceState;
  if (from.fields & S::BufferField)
    to.buffer = std::move(from.buffer);
  if (from.fields & S::DamageField) {
    to.damage.add(from.damage);
    to.bufferDamage.add(from.bufferDamage);
  }
  if (from.fields & S::OpaqueField)
    to.opaque = from.opaque;
  if (from.fields & S::InputField)
    to.input = from.input;
  if (from.fields & S::TransformField)
    to.transform = from.transform;
  if (from.fields & S::ScaleField)
    to.scale = from.scale;
  if (from.fields & S::OffsetField) {
    to.dx =
        accumulate && (to.fields & S::OffsetField) ? to.dx + from.dx : from.dx;
    to.dy =
        accumulate && (to.fields & S::OffsetField) ? to.dy + from.dy : from.dy;
  }
  if (from.fields & S::ViewportSourceField)
    to.viewportSource = from.viewportSource;
  if (from.fields & S::ViewportDestinationField) {
    to.viewportWidth = from.viewportWidth;
    to.viewportHeight = from.viewportHeight;
  }
  if (from.fields & S::AlphaField)
    to.alpha = from.alpha;
  if (from.fields & S::TearingField)
    to.tearing = from.tearing;
  if (from.fields & S::ContentTypeField)
    to.contentType = from.contentType;
  if (from.fields & S::BlurField)
    to.blur = std::move(from.blur);
  wl_list_insert_list(to.frameCallbacks.prev, &from.frameCallbacks);
  wl_list_init(&from.frameCallbacks);
  to.fields |= from.fields;
  from.fields = 0;
  from.buffer.reset();
  from.damage.clear();
  from.bufferDamage.clear();
  from.dx = from.dy = 0;
}

const struct wl_region_interface kRegion = {
    .destroy = destroyResource,
    .add =
        [](wl_client *, wl_resource *resource, std::int32_t x, std::int32_t y,
           std::int32_t width, std::int32_t height) {
          static_cast<Region *>(wl_resource_get_user_data(resource))
              ->add(clientRect(x, y, width, height));
        },
    .subtract =
        [](wl_client *, wl_resource *resource, std::int32_t x, std::int32_t y,
           std::int32_t width, std::int32_t height) {
          static_cast<Region *>(wl_resource_get_user_data(resource))
              ->subtract(Region(clientRect(x, y, width, height)));
        },
};

} // namespace

const Region *regionFromResource(wl_resource *resource) {
  return resource
             ? static_cast<const Region *>(wl_resource_get_user_data(resource))
             : nullptr;
}

SurfaceState::SurfaceState() { wl_list_init(&frameCallbacks); }

SurfaceState::~SurfaceState() {
  wl_resource *callback, *next;
  wl_resource_for_each_safe(callback, next, &frameCallbacks)
      wl_resource_destroy(callback);
}

// wl_surface requests.
struct SurfaceProtocol {
  static Surface &surface(wl_resource *resource) {
    return *static_cast<Surface *>(wl_resource_get_user_data(resource));
  }
  static SurfaceState &pending(wl_resource *resource) {
    return surface(resource).pending_;
  }

  static void attach(wl_client *, wl_resource *resource, wl_resource *buffer,
                     std::int32_t x, std::int32_t y) {
    SurfaceState &state = pending(resource);
    if ((x || y) &&
        wl_resource_get_version(resource) >= WL_SURFACE_OFFSET_SINCE_VERSION) {
      wl_resource_post_error(resource, WL_SURFACE_ERROR_INVALID_OFFSET,
                             "attach with an offset");
      return;
    }
    state.buffer = buffer ? clientBuffer(buffer) : nullptr;
    if (buffer && !state.buffer) {
      wl_resource_post_error(resource, WL_DISPLAY_ERROR_INVALID_OBJECT,
                             "unknown buffer type");
      return;
    }
    state.fields |= SurfaceState::BufferField;
    if (x || y) {
      state.dx = x;
      state.dy = y;
      state.fields |= SurfaceState::OffsetField;
    }
  }

  static void damage(wl_client *, wl_resource *resource, std::int32_t x,
                     std::int32_t y, std::int32_t width, std::int32_t height) {
    SurfaceState &state = pending(resource);
    state.damage.add(clientRect(x, y, width, height));
    state.fields |= SurfaceState::DamageField;
  }

  static void damageBuffer(wl_client *, wl_resource *resource, std::int32_t x,
                           std::int32_t y, std::int32_t width,
                           std::int32_t height) {
    SurfaceState &state = pending(resource);
    state.bufferDamage.add(clientRect(x, y, width, height));
    state.fields |= SurfaceState::DamageField;
  }

  static void frame(wl_client *client, wl_resource *resource,
                    std::uint32_t id) {
    wl_resource *callback =
        wl_resource_create(client, &wl_callback_interface, 1, id);
    if (!callback) {
      wl_client_post_no_memory(client);
      return;
    }
    wl_resource_set_implementation(callback, nullptr, nullptr, unlink);
    wl_list_insert(pending(resource).frameCallbacks.prev,
                   wl_resource_get_link(callback));
  }

  static void setOpaqueRegion(wl_client *, wl_resource *resource,
                              wl_resource *region) {
    SurfaceState &state = pending(resource);
    state.opaque = region ? *regionFromResource(region) : Region();
    state.fields |= SurfaceState::OpaqueField;
  }

  static void setInputRegion(wl_client *, wl_resource *resource,
                             wl_resource *region) {
    SurfaceState &state = pending(resource);
    state.input =
        region ? std::optional(*regionFromResource(region)) : std::nullopt;
    state.fields |= SurfaceState::InputField;
  }

  static void commit(wl_client *, wl_resource *resource) {
    surface(resource).commit();
  }

  static void setBufferTransform(wl_client *, wl_resource *resource,
                                 std::int32_t transform) {
    if (transform < WL_OUTPUT_TRANSFORM_NORMAL ||
        transform > WL_OUTPUT_TRANSFORM_FLIPPED_270) {
      wl_resource_post_error(resource, WL_SURFACE_ERROR_INVALID_TRANSFORM,
                             "invalid transform %d", transform);
      return;
    }
    SurfaceState &state = pending(resource);
    state.transform = static_cast<Transform>(transform);
    state.fields |= SurfaceState::TransformField;
  }

  static void setBufferScale(wl_client *, wl_resource *resource,
                             std::int32_t scale) {
    if (scale <= 0) {
      wl_resource_post_error(resource, WL_SURFACE_ERROR_INVALID_SCALE,
                             "invalid scale %d", scale);
      return;
    }
    SurfaceState &state = pending(resource);
    state.scale = scale;
    state.fields |= SurfaceState::ScaleField;
  }

  static void offset(wl_client *, wl_resource *resource, std::int32_t x,
                     std::int32_t y) {
    SurfaceState &state = pending(resource);
    state.dx = x;
    state.dy = y;
    state.fields |= SurfaceState::OffsetField;
  }

  static constexpr struct wl_surface_interface kImplementation = {
      .destroy = destroyResource,
      .attach = attach,
      .damage = damage,
      .frame = frame,
      .set_opaque_region = setOpaqueRegion,
      .set_input_region = setInputRegion,
      .commit = commit,
      .set_buffer_transform = setBufferTransform,
      .set_buffer_scale = setBufferScale,
      .damage_buffer = damageBuffer,
      .offset = offset,
#ifdef WL_SURFACE_GET_RELEASE_SINCE_VERSION
      .get_release = nullptr,
#endif
  };
};

Surface::Surface(wl_client *client, std::uint32_t version, std::uint32_t id)
    : resource_(wl_resource_create(client, &wl_surface_interface,
                                   static_cast<int>(version), id)) {
  wl_resource_set_implementation(
      resource_, &SurfaceProtocol::kImplementation, this,
      [](wl_resource *resource) { delete Surface::from(resource); });
}

Surface *Surface::from(wl_resource *resource) {
  return static_cast<Surface *>(wl_resource_get_user_data(resource));
}

Surface::~Surface() {
  destroying.emit();
  role_.reset();
}

render::Box Surface::sourceBox() const {
  if (!current_.buffer)
    return {};
  if (current_.viewportSource) {
    const render::Box &s = *current_.viewportSource;
    const auto scale = static_cast<float>(current_.scale);
    return {s.x * scale, s.y * scale, s.width * scale, s.height * scale};
  }
  int w = current_.buffer->width(), h = current_.buffer->height();
  if (swapsAxes(current_.transform))
    std::swap(w, h);
  return {0, 0, static_cast<float>(w), static_cast<float>(h)};
}

bool Surface::setRole(std::unique_ptr<SurfaceRole> role,
                      wl_resource *errorResource, std::uint32_t error) {
  const char *name = role->name();
  if ((roleName_ && std::string_view(roleName_) != name) || role_) {
    wl_resource_post_error(errorResource, error,
                           "surface already has the role %s", roleName_);
    return false;
  }
  roleName_ = name;
  role_ = std::move(role);
  return true;
}

void Surface::resetRole() { role_.reset(); }

void Surface::commit() {
  bool valid = true;
  validating.emit(pending_, valid);
  if (!valid || (role_ && !role_->precommit(pending_))) {
    pendingLocks_ = 0;
    return;
  }
  const std::uint64_t id = ++commits_;
  if (pendingLocks_ || !queue_.empty()) {
    auto state = std::make_unique<SurfaceState>();
    move(pending_, *state, true);
    queue_.push_back(
        {id, std::exchange(pendingLocks_, 0), std::move(state), pendingStack_});
    return;
  }
  proceeded_ = id;
  proceed(pending_);
}

std::uint64_t Surface::lockPending() {
  ++pendingLocks_;
  return commits_ + 1;
}

void Surface::unlock(std::uint64_t lock) {
  const auto it = std::ranges::find(queue_, lock, &Queued::id);
  if (it == queue_.end() || it->locks == 0)
    return;
  --it->locks;
  while (!queue_.empty() && queue_.front().locks == 0) {
    Queued next = std::move(queue_.front());
    queue_.pop_front();
    // The commit's subsurface order, not what the client has set since.
    std::swap(pendingStack_, next.stack);
    proceeded_ = next.id;
    proceed(*next.state);
    std::swap(pendingStack_, next.stack);
  }
}

void Surface::proceed(SurfaceState &state) {
  if (subsurface_) {
    // Synchronized subsurfaces wait for their parent's commit.
    if (subsurface_->synchronized() || subsurface_->hasCached_) {
      move(state, subsurface_->cached_, true);
      subsurface_->hasCached_ = true;
      if (subsurface_->synchronized())
        return;
      subsurface_->hasCached_ = false;
      apply(subsurface_->cached_);
      return;
    }
  }
  apply(state);
}

void Surface::apply(SurfaceState &state) {
  current_.fields = 0;
  current_.damage.clear();
  current_.bufferDamage.clear();
  move(state, current_, false);

  width_ = height_ = 0;
  bufferDamage_.clear();
  if (const auto &buffer = current_.buffer) {
    int w = buffer->width(), h = buffer->height();
    if (swapsAxes(current_.transform))
      std::swap(w, h);
    if (current_.viewportWidth > 0) {
      width_ = current_.viewportWidth;
      height_ = current_.viewportHeight;
    } else if (current_.viewportSource) {
      width_ = static_cast<int>(std::lround(current_.viewportSource->width));
      height_ = static_cast<int>(std::lround(current_.viewportSource->height));
    } else {
      width_ = w / current_.scale;
      height_ = h / current_.scale;
    }
    bufferDamage_ = current_.bufferDamage;
    if (!current_.damage.empty()) {
      // Surface damage maps simply only without viewport and transform.
      if (current_.viewportSource || current_.viewportWidth > 0 ||
          current_.transform != Transform::Normal) {
        bufferDamage_.add(Rect(0, 0, buffer->width(), buffer->height()));
      } else {
        for (const pixman_box32_t &box : current_.damage.boxes())
          bufferDamage_.add(Rect(box.x1 * current_.scale,
                                 box.y1 * current_.scale,
                                 (box.x2 - box.x1) * current_.scale,
                                 (box.y2 - box.y1) * current_.scale));
      }
    }
    bufferDamage_.intersect(Rect(0, 0, buffer->width(), buffer->height()));
  }

  stack_ = pendingStack_;
  for (Subsurface *child : std::vector(stack_))
    if (child)
      child->parentCommitted();
  if (role_)
    role_->applied();
  committed.emit();
}

void Surface::sendFrameDone(std::uint32_t milliseconds) {
  wl_resource *callback, *next;
  wl_resource_for_each_safe(callback, next, &current_.frameCallbacks) {
    wl_callback_send_done(callback, milliseconds);
    wl_resource_destroy(callback);
  }
  refreshed.emit();
}

void Surface::sendEnter(wl_resource *output) {
  if (wl_resource_get_client(output) == client())
    wl_surface_send_enter(resource_, output);
}

void Surface::sendLeave(wl_resource *output) {
  if (wl_resource_get_client(output) == client())
    wl_surface_send_leave(resource_, output);
}

void Surface::setPreferredScale(double scale) {
  if (scale == preferredScale_)
    return;
  const auto rounded = [](double s) {
    return static_cast<std::int32_t>(std::ceil(s));
  };
  const bool integerChanged = rounded(scale) != rounded(preferredScale_);
  preferredScale_ = scale;
  if (integerChanged && wl_resource_get_version(resource_) >=
                            WL_SURFACE_PREFERRED_BUFFER_SCALE_SINCE_VERSION)
    wl_surface_send_preferred_buffer_scale(resource_, rounded(scale));
  preferredScaleChanged.emit();
}

struct SubsurfaceProtocol {
  static void placeRelative(wl_resource *resource, wl_resource *siblingResource,
                            bool above) {
    auto *subsurface =
        static_cast<Subsurface *>(wl_resource_get_user_data(resource));
    if (!subsurface || !subsurface->parent())
      return;
    Surface &parent = *subsurface->parent();
    Surface *sibling = Surface::from(siblingResource);
    Subsurface *anchor = nullptr;
    if (sibling != &parent) {
      anchor = sibling->subsurface();
      if (!anchor || anchor == subsurface || anchor->parent() != &parent) {
        wl_resource_post_error(resource, WL_SUBSURFACE_ERROR_BAD_SURFACE,
                               "not a sibling or the parent");
        return;
      }
    }
    subsurface->place(anchor, above);
  }

  static constexpr struct wl_subsurface_interface kImplementation = {
      .destroy = destroyResource,
      .set_position =
          [](wl_client *, wl_resource *resource, std::int32_t x,
             std::int32_t y) {
            if (auto *subsurface = static_cast<Subsurface *>(
                    wl_resource_get_user_data(resource)))
              subsurface->setPosition(x, y);
          },
      .place_above =
          [](wl_client *, wl_resource *resource, wl_resource *sibling) {
            placeRelative(resource, sibling, true);
          },
      .place_below =
          [](wl_client *, wl_resource *resource, wl_resource *sibling) {
            placeRelative(resource, sibling, false);
          },
      .set_sync =
          [](wl_client *, wl_resource *resource) {
            if (auto *subsurface = static_cast<Subsurface *>(
                    wl_resource_get_user_data(resource)))
              subsurface->setSync(true);
          },
      .set_desync =
          [](wl_client *, wl_resource *resource) {
            if (auto *subsurface = static_cast<Subsurface *>(
                    wl_resource_get_user_data(resource)))
              subsurface->setSync(false);
          },
  };
};

Subsurface::Subsurface(Surface &surface, Surface &parent, wl_resource *resource)
    : surface_(surface), parent_(&parent), resource_(resource) {
  wl_resource_set_implementation(
      resource, &SubsurfaceProtocol::kImplementation, this,
      [](wl_resource *resource) {
        if (auto *subsurface = static_cast<Subsurface *>(
                wl_resource_get_user_data(resource))) {
          subsurface->resource_ = nullptr;
          subsurface->surface_.resetRole();
        }
      });
  surface.subsurface_ = this;
  parent.pendingStack_.push_back(this);
  parentDestroying_ = parent.destroying.connect([this] {
    parent_ = nullptr;
    parentDestroying_.disconnect();
  });
}

Subsurface::~Subsurface() {
  destroying.emit();
  if (resource_)
    wl_resource_set_user_data(resource_, nullptr);
  surface_.subsurface_ = nullptr;
  if (parent_) {
    std::erase(parent_->stack_, this);
    std::erase(parent_->pendingStack_, this);
    for (auto &queued : parent_->queue_)
      std::erase(queued.stack, this);
  }
}

bool Subsurface::synchronized() const {
  for (const Subsurface *s = this; s;
       s = s->parent_ ? s->parent_->subsurface_ : nullptr)
    if (s->sync_)
      return true;
  return false;
}

bool Subsurface::mapped() const {
  if (!surface_.hasBuffer() || !parent_ ||
      std::ranges::find(parent_->stack_, this) == parent_->stack_.end())
    return false;
  return parent_->subsurface_ ? parent_->subsurface_->mapped()
                              : parent_->hasBuffer();
}

void Subsurface::setPosition(int x, int y) {
  pendingX_ = x;
  pendingY_ = y;
  positionPending_ = true;
}

void Subsurface::place(Subsurface *sibling, bool above) {
  auto &stack = parent_->pendingStack_;
  std::erase(stack, this);
  auto at = std::ranges::find(stack, sibling);
  stack.insert(above ? at + 1 : at, this);
}

void Subsurface::setSync(bool sync) {
  const bool was = synchronized();
  sync_ = sync;
  // Leaving synchronized mode applies what was cached.
  if (was && !synchronized() && hasCached_) {
    hasCached_ = false;
    surface_.apply(cached_);
  }
}

void Subsurface::parentCommitted() {
  if (positionPending_) {
    x_ = pendingX_;
    y_ = pendingY_;
    positionPending_ = false;
  }
  if (hasCached_) {
    hasCached_ = false;
    surface_.apply(cached_);
  }
}

Compositor::~Compositor() {
  detach(&resources_);
  wl_global_destroy(compositor_);
  wl_global_destroy(subcompositor_);
}

struct CompositorProtocol {
  static constexpr struct wl_compositor_interface kCompositor = {
      .create_surface =
          [](wl_client *client, wl_resource *resource, std::uint32_t id) {
            auto *compositor =
                static_cast<Compositor *>(wl_resource_get_user_data(resource));
            auto *surface = new Surface(
                client,
                static_cast<std::uint32_t>(wl_resource_get_version(resource)),
                id);
            if (!surface->resource()) {
              delete surface;
              wl_client_post_no_memory(client);
              return;
            }
            if (compositor)
              compositor->newSurface.emit(*surface);
          },
      .create_region =
          [](wl_client *client, wl_resource *, std::uint32_t id) {
            wl_resource *region =
                wl_resource_create(client, &wl_region_interface, 1, id);
            if (!region) {
              wl_client_post_no_memory(client);
              return;
            }
            wl_resource_set_implementation(
                region, &kRegion, new Region, [](wl_resource *resource) {
                  delete static_cast<Region *>(
                      wl_resource_get_user_data(resource));
                });
          },
#ifdef WL_COMPOSITOR_RELEASE_SINCE_VERSION
      .release = nullptr,
#endif
  };

  static constexpr struct wl_subcompositor_interface kSubcompositor = {
      .destroy = destroyResource,
      .get_subsurface =
          [](wl_client *client, wl_resource *resource, std::uint32_t id,
             wl_resource *surfaceResource, wl_resource *parentResource) {
            Surface *surface = Surface::from(surfaceResource);
            Surface *parent = Surface::from(parentResource);
            for (Surface *s = parent; s;
                 s = s->subsurface() ? s->subsurface()->parent() : nullptr)
              if (s == surface) {
                wl_resource_post_error(resource,
                                       WL_SUBCOMPOSITOR_ERROR_BAD_PARENT,
                                       "the parent is the surface or below it");
                return;
              }
            wl_resource *subsurfaceResource =
                wl_resource_create(client, &wl_subsurface_interface, 1, id);
            if (!subsurfaceResource) {
              wl_client_post_no_memory(client);
              return;
            }
            auto role = std::unique_ptr<Subsurface>(
                new Subsurface(*surface, *parent, subsurfaceResource));
            Subsurface &subsurface = *role;
            if (!surface->setRole(std::move(role), resource,
                                  WL_SUBCOMPOSITOR_ERROR_BAD_SURFACE))
              return;
            parent->newSubsurface.emit(subsurface);
          },
  };
};

std::unique_ptr<Compositor>
Compositor::create(Display &display,
                   const std::vector<std::uint32_t> &shmFormats) {
  std::unique_ptr<Compositor> compositor(new Compositor);
  wl_display *native = display.native();
  compositor->compositor_ = wl_global_create(
      native, &wl_compositor_interface, kCompositorVersion, compositor.get(),
      [](wl_client *client, void *data, std::uint32_t version,
         std::uint32_t id) {
        auto *self = static_cast<Compositor *>(data);
        wl_resource *resource = wl_resource_create(
            client, &wl_compositor_interface, static_cast<int>(version), id);
        if (!resource) {
          wl_client_post_no_memory(client);
          return;
        }
        wl_resource_set_implementation(
            resource, &CompositorProtocol::kCompositor, self, unlink);
        wl_list_insert(&self->resources_, wl_resource_get_link(resource));
      });
  compositor->subcompositor_ = wl_global_create(
      native, &wl_subcompositor_interface, 1, nullptr,
      [](wl_client *client, void *, std::uint32_t version, std::uint32_t id) {
        wl_resource *resource = wl_resource_create(
            client, &wl_subcompositor_interface, static_cast<int>(version), id);
        if (!resource) {
          wl_client_post_no_memory(client);
          return;
        }
        wl_resource_set_implementation(
            resource, &CompositorProtocol::kSubcompositor, nullptr, nullptr);
      });
  if (!compositor->compositor_ || !compositor->subcompositor_ ||
      wl_display_init_shm(native) != 0)
    return nullptr;
  for (const std::uint32_t format : shmFormats)
    if (format != 0 && format != 1 && format != DRM_FORMAT_ARGB8888 &&
        format != DRM_FORMAT_XRGB8888)
      wl_display_add_shm_format(native, format);
  return compositor;
}

} // namespace kwx::wayland
