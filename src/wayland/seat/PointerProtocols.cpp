#include "krakenwx/wayland/seat/PointerProtocols.hpp"

#include "SeatResources.hpp"

#include "krakenwx/wayland/seat/Seat.hpp"

#include "keyboard-shortcuts-inhibit-unstable-v1-protocol.h"
#include "pointer-constraints-unstable-v1-protocol.h"
#include "pointer-gestures-unstable-v1-protocol.h"
#include "relative-pointer-unstable-v1-protocol.h"

#include <algorithm>

namespace kwx::wayland {

namespace {

template <typename T> T *data(wl_resource *resource) {
  return static_cast<T *>(wl_resource_get_user_data(resource));
}

// Binds a manager global, keeping the resource in `list`.
void bindManager(wl_client *client, void *manager, const wl_interface *iface,
                 const void *impl, std::uint32_t version, std::uint32_t id,
                 wl_list *list) {
  wl_resource *resource =
      wl_resource_create(client, iface, static_cast<int>(version), id);
  if (!resource) {
    wl_client_post_no_memory(client);
    return;
  }
  wl_resource_set_implementation(resource, impl, manager, unlink);
  wl_list_insert(list, wl_resource_get_link(resource));
}

// A resource for a seat's wl_pointer, kept in that seat's list of `seats`.
wl_resource *seatResource(wl_client *client, wl_resource *parent,
                          const wl_interface *iface, const void *impl,
                          std::uint32_t id, wl_resource *pointer,
                          SeatResources *seats) {
  wl_resource *resource =
      wl_resource_create(client, iface, wl_resource_get_version(parent), id);
  if (!resource) {
    wl_client_post_no_memory(client);
    return nullptr;
  }
  Seat *seat = Seat::fromPointer(pointer);
  SeatResources::Entry *entry = seat && seats ? &(*seats)[*seat] : nullptr;
  wl_resource_set_implementation(resource, impl, entry, unlink);
  if (entry)
    wl_list_insert(&entry->devices, wl_resource_get_link(resource));
  else
    wl_list_init(wl_resource_get_link(resource));
  return resource;
}

} // namespace

struct RelativePointerManager::Protocol {
  static constexpr struct zwp_relative_pointer_v1_interface kPointer = {
      .destroy = destroyResource,
  };
  static constexpr struct zwp_relative_pointer_manager_v1_interface kManager = {
      .destroy = destroyResource,
      .get_relative_pointer =
          [](wl_client *client, wl_resource *resource, std::uint32_t id,
             wl_resource *pointer) {
            auto *self = data<RelativePointerManager>(resource);
            seatResource(client, resource, &zwp_relative_pointer_v1_interface,
                         &kPointer, id, pointer,
                         self ? self->seats_.get() : nullptr);
          },
  };
};

RelativePointerManager::RelativePointerManager(wl_display *display)
    : seats_(std::make_unique<SeatResources>([](SeatResources::Entry &) {})) {
  wl_list_init(&resources_);
  global_ = wl_global_create(
      display, &zwp_relative_pointer_manager_v1_interface, 1, this,
      [](wl_client *client, void *data, std::uint32_t version,
         std::uint32_t id) {
        bindManager(client, data, &zwp_relative_pointer_manager_v1_interface,
                    &Protocol::kManager, version, id,
                    &static_cast<RelativePointerManager *>(data)->resources_);
      });
}

std::unique_ptr<RelativePointerManager>
RelativePointerManager::create(Display &display) {
  std::unique_ptr<RelativePointerManager> self(
      new RelativePointerManager(display.native()));
  return self->global_ ? std::move(self) : nullptr;
}

RelativePointerManager::~RelativePointerManager() {
  seats_.reset();
  detach(&resources_);
  wl_global_destroy(global_);
}

void RelativePointerManager::sendMotion(Seat &seat, std::uint64_t usec,
                                        double dx, double dy, double rawDx,
                                        double rawDy) {
  Surface *focus = seat.pointerFocus();
  if (!focus)
    return;
  forClient(&(*seats_)[seat].devices, focus->client(), [&](wl_resource *r) {
    zwp_relative_pointer_v1_send_relative_motion(
        r, static_cast<std::uint32_t>(usec >> 32),
        static_cast<std::uint32_t>(usec), wl_fixed_from_double(dx),
        wl_fixed_from_double(dy), wl_fixed_from_double(rawDx),
        wl_fixed_from_double(rawDy));
  });
}

// The surface each kind of gesture began on, per seat.
struct PointerGestures::Active {
  Surface *surface[3] = {};
  Signal<>::Connection destroying[3];
};

struct PointerGestures::Protocol {
  static constexpr struct zwp_pointer_gesture_swipe_v1_interface kSwipe = {
      .destroy = destroyResource,
  };
  static constexpr struct zwp_pointer_gesture_pinch_v1_interface kPinch = {
      .destroy = destroyResource,
  };
  static constexpr struct zwp_pointer_gesture_hold_v1_interface kHold = {
      .destroy = destroyResource,
  };

  static void get(wl_client *client, wl_resource *resource, std::uint32_t id,
                  wl_resource *pointer, Kind kind) {
    static constexpr const wl_interface *kInterfaces[] = {
        &zwp_pointer_gesture_swipe_v1_interface,
        &zwp_pointer_gesture_pinch_v1_interface,
        &zwp_pointer_gesture_hold_v1_interface};
    static constexpr const void *kImpls[] = {&kSwipe, &kPinch, &kHold};
    auto *self = data<PointerGestures>(resource);
    seatResource(client, resource, kInterfaces[int(kind)], kImpls[int(kind)],
                 id, pointer, self ? &self->resources(kind) : nullptr);
  }

  static constexpr struct zwp_pointer_gestures_v1_interface kManager = {
      .get_swipe_gesture =
          [](wl_client *client, wl_resource *resource, std::uint32_t id,
             wl_resource *pointer) {
            get(client, resource, id, pointer, Kind::Swipe);
          },
      .get_pinch_gesture =
          [](wl_client *client, wl_resource *resource, std::uint32_t id,
             wl_resource *pointer) {
            get(client, resource, id, pointer, Kind::Pinch);
          },
      .release = destroyResource,
      .get_hold_gesture =
          [](wl_client *client, wl_resource *resource, std::uint32_t id,
             wl_resource *pointer) {
            get(client, resource, id, pointer, Kind::Hold);
          },
  };
};

PointerGestures::PointerGestures(wl_display *display) : display_(display) {
  for (auto &seats : seats_)
    seats = std::make_unique<SeatResources>([](SeatResources::Entry &) {});
  wl_list_init(&resources_);
  global_ = wl_global_create(
      display, &zwp_pointer_gestures_v1_interface, 3, this,
      [](wl_client *client, void *data, std::uint32_t version,
         std::uint32_t id) {
        bindManager(client, data, &zwp_pointer_gestures_v1_interface,
                    &Protocol::kManager, version, id,
                    &static_cast<PointerGestures *>(data)->resources_);
      });
}

std::unique_ptr<PointerGestures> PointerGestures::create(Display &display) {
  std::unique_ptr<PointerGestures> self(new PointerGestures(display.native()));
  return self->global_ ? std::move(self) : nullptr;
}

PointerGestures::~PointerGestures() {
  active_.clear();
  for (auto &seats : seats_)
    seats.reset();
  detach(&resources_);
  wl_global_destroy(global_);
}

void PointerGestures::begin(Seat &seat, Kind kind, std::uint32_t timeMs,
                            int fingers) {
  Surface *focus = seat.pointerFocus();
  if (!focus)
    return;
  auto &active = active_[&seat];
  if (!active)
    active = std::make_unique<Active>();
  const int k = int(kind);
  active->surface[k] = focus;
  active->destroying[k] = focus->destroying.connect([a = active.get(), k] {
    a->surface[k] = nullptr;
    a->destroying[k].disconnect();
  });
  const std::uint32_t serial = wl_display_next_serial(display_);
  const auto n = static_cast<std::uint32_t>(fingers);
  forClient(&resources(kind)[seat].devices, focus->client(),
            [&](wl_resource *r) {
              switch (kind) {
              case Kind::Swipe:
                zwp_pointer_gesture_swipe_v1_send_begin(r, serial, timeMs,
                                                        focus->resource(), n);
                break;
              case Kind::Pinch:
                zwp_pointer_gesture_pinch_v1_send_begin(r, serial, timeMs,
                                                        focus->resource(), n);
                break;
              case Kind::Hold:
                zwp_pointer_gesture_hold_v1_send_begin(r, serial, timeMs,
                                                       focus->resource(), n);
                break;
              }
            });
}

void PointerGestures::update(Seat &seat, Kind kind, std::uint32_t timeMs,
                             double dx, double dy, double scale,
                             double rotation) {
  const auto it = active_.find(&seat);
  Surface *surface =
      it == active_.end() ? nullptr : it->second->surface[int(kind)];
  if (!surface || kind == Kind::Hold)
    return;
  forClient(
      &resources(kind)[seat].devices, surface->client(), [&](wl_resource *r) {
        if (kind == Kind::Swipe)
          zwp_pointer_gesture_swipe_v1_send_update(
              r, timeMs, wl_fixed_from_double(dx), wl_fixed_from_double(dy));
        else
          zwp_pointer_gesture_pinch_v1_send_update(
              r, timeMs, wl_fixed_from_double(dx), wl_fixed_from_double(dy),
              wl_fixed_from_double(scale), wl_fixed_from_double(rotation));
      });
}

void PointerGestures::end(Seat &seat, Kind kind, std::uint32_t timeMs,
                          bool cancelled) {
  const auto it = active_.find(&seat);
  if (it == active_.end())
    return;
  const int k = int(kind);
  Surface *surface = it->second->surface[k];
  it->second->surface[k] = nullptr;
  it->second->destroying[k].disconnect();
  if (!surface)
    return;
  const std::uint32_t serial = wl_display_next_serial(display_);
  const std::int32_t c = cancelled;
  forClient(&resources(kind)[seat].devices, surface->client(),
            [&](wl_resource *r) {
              switch (kind) {
              case Kind::Swipe:
                zwp_pointer_gesture_swipe_v1_send_end(r, serial, timeMs, c);
                break;
              case Kind::Pinch:
                zwp_pointer_gesture_pinch_v1_send_end(r, serial, timeMs, c);
                break;
              case Kind::Hold:
                zwp_pointer_gesture_hold_v1_send_end(r, serial, timeMs, c);
                break;
              }
            });
}

struct PointerConstraints::Protocol {
  static PointerConstraint *self(wl_resource *resource) {
    return data<PointerConstraint>(resource);
  }

  static void setRegion(wl_resource *resource, wl_resource *region) {
    if (PointerConstraint *c = self(resource)) {
      const Region *r = region ? regionFromResource(region) : nullptr;
      c->pendingRegion_ = r ? std::optional<Region>(*r) : std::nullopt;
      c->regionPending_ = true;
    }
  }

  static constexpr struct zwp_locked_pointer_v1_interface kLocked = {
      .destroy = destroyResource,
      .set_cursor_position_hint =
          [](wl_client *, wl_resource *resource, wl_fixed_t x, wl_fixed_t y) {
            if (PointerConstraint *c = self(resource))
              c->pendingHint_ = {wl_fixed_to_double(x), wl_fixed_to_double(y)};
          },
      .set_region = [](wl_client *, wl_resource *resource,
                       wl_resource *region) { setRegion(resource, region); },
  };
  static constexpr struct zwp_confined_pointer_v1_interface kConfined = {
      .destroy = destroyResource,
      .set_region = [](wl_client *, wl_resource *resource,
                       wl_resource *region) { setRegion(resource, region); },
  };

  static void constrain(wl_client *client, wl_resource *resource,
                        std::uint32_t id, wl_resource *surfaceResource,
                        wl_resource *pointer, wl_resource *region,
                        std::uint32_t lifetime, PointerConstraint::Type type) {
    auto *owner = data<PointerConstraints>(resource);
    Surface *surface = Surface::from(surfaceResource);
    Seat *seat = Seat::fromPointer(pointer);
    if (owner && seat && owner->constraint(*seat, *surface)) {
      wl_resource_post_error(
          resource, ZWP_POINTER_CONSTRAINTS_V1_ERROR_ALREADY_CONSTRAINED,
          "the surface already has a constraint on this seat");
      return;
    }
    const bool lock = type == PointerConstraint::Type::Lock;
    wl_resource *constraint =
        wl_resource_create(client,
                           lock ? &zwp_locked_pointer_v1_interface
                                : &zwp_confined_pointer_v1_interface,
                           wl_resource_get_version(resource), id);
    if (!constraint) {
      wl_client_post_no_memory(client);
      return;
    }
    if (!owner || !seat) {
      wl_resource_set_implementation(
          constraint, lock ? static_cast<const void *>(&kLocked) : &kConfined,
          nullptr, nullptr);
      return;
    }
    auto *c = new PointerConstraint(
        *owner, type, *surface, *seat, constraint,
        lifetime == ZWP_POINTER_CONSTRAINTS_V1_LIFETIME_PERSISTENT);
    if (const Region *r = region ? regionFromResource(region) : nullptr)
      c->region_ = *r;
    owner->newConstraint.emit(*c);
  }

  static constexpr struct zwp_pointer_constraints_v1_interface kManager = {
      .destroy = destroyResource,
      .lock_pointer =
          [](wl_client *client, wl_resource *resource, std::uint32_t id,
             wl_resource *surface, wl_resource *pointer, wl_resource *region,
             std::uint32_t lifetime) {
            constrain(client, resource, id, surface, pointer, region, lifetime,
                      PointerConstraint::Type::Lock);
          },
      .confine_pointer =
          [](wl_client *client, wl_resource *resource, std::uint32_t id,
             wl_resource *surface, wl_resource *pointer, wl_resource *region,
             std::uint32_t lifetime) {
            constrain(client, resource, id, surface, pointer, region, lifetime,
                      PointerConstraint::Type::Confine);
          },
  };
};

PointerConstraint::PointerConstraint(PointerConstraints &owner, Type type,
                                     Surface &surface, Seat &seat,
                                     wl_resource *resource, bool persistent)
    : owner_(&owner), type_(type), surface_(surface), seat_(seat),
      resource_(resource), persistent_(persistent) {
  owner.constraints_.push_back(this);
  wl_resource_set_implementation(
      resource,
      type == Type::Lock
          ? static_cast<const void *>(&PointerConstraints::Protocol::kLocked)
          : &PointerConstraints::Protocol::kConfined,
      this, [](wl_resource *r) { delete data<PointerConstraint>(r); });
  surfaceCommitted_ = surface.committed.connect([this] {
    const bool changed = regionPending_ || pendingHint_;
    if (regionPending_) {
      region_ = std::move(pendingRegion_);
      pendingRegion_.reset();
      regionPending_ = false;
    }
    if (pendingHint_) {
      cursorHint_ = pendingHint_;
      pendingHint_.reset();
    }
    if (changed)
      committed.emit();
  });
  // Either going makes the constraint inert.
  auto gone = [this] {
    wl_resource_set_user_data(resource_, nullptr);
    delete this;
  };
  surfaceDestroying_ = surface.destroying.connect(gone);
  seatDestroying_ = seat.destroying.connect(gone);
}

PointerConstraint::~PointerConstraint() {
  destroying.emit();
  if (owner_)
    std::erase(owner_->constraints_, this);
}

void PointerConstraint::activate() {
  if (active_ || defunct_)
    return;
  active_ = true;
  if (type_ == Type::Lock)
    zwp_locked_pointer_v1_send_locked(resource_);
  else
    zwp_confined_pointer_v1_send_confined(resource_);
}

void PointerConstraint::deactivate() {
  if (!active_)
    return;
  active_ = false;
  defunct_ = !persistent_;
  if (type_ == Type::Lock)
    zwp_locked_pointer_v1_send_unlocked(resource_);
  else
    zwp_confined_pointer_v1_send_unconfined(resource_);
}

PointerConstraints::PointerConstraints(wl_display *display) {
  wl_list_init(&resources_);
  global_ = wl_global_create(
      display, &zwp_pointer_constraints_v1_interface, 1, this,
      [](wl_client *client, void *data, std::uint32_t version,
         std::uint32_t id) {
        bindManager(client, data, &zwp_pointer_constraints_v1_interface,
                    &Protocol::kManager, version, id,
                    &static_cast<PointerConstraints *>(data)->resources_);
      });
}

std::unique_ptr<PointerConstraints>
PointerConstraints::create(Display &display) {
  std::unique_ptr<PointerConstraints> self(
      new PointerConstraints(display.native()));
  return self->global_ ? std::move(self) : nullptr;
}

PointerConstraints::~PointerConstraints() {
  for (PointerConstraint *c : constraints_)
    c->owner_ = nullptr;
  detach(&resources_);
  wl_global_destroy(global_);
}

PointerConstraint *PointerConstraints::constraint(Seat &seat,
                                                  Surface &surface) const {
  const auto it = std::ranges::find_if(constraints_, [&](auto *c) {
    return &c->seat() == &seat && &c->surface() == &surface;
  });
  return it == constraints_.end() ? nullptr : *it;
}

struct ShortcutsInhibitManager::Protocol {
  static constexpr struct zwp_keyboard_shortcuts_inhibitor_v1_interface
      kInhibitor = {
          .destroy = destroyResource,
  };

  static constexpr struct zwp_keyboard_shortcuts_inhibit_manager_v1_interface
      kManager = {
          .destroy = destroyResource,
          .inhibit_shortcuts =
              [](wl_client *client, wl_resource *resource, std::uint32_t id,
                 wl_resource *surfaceResource, wl_resource *seatResource) {
                auto *owner = data<ShortcutsInhibitManager>(resource);
                Surface *surface = Surface::from(surfaceResource);
                Seat *seat = Seat::from(seatResource);
                if (owner && seat && owner->inhibitor(*seat, *surface)) {
                  wl_resource_post_error(
                      resource,
                      ZWP_KEYBOARD_SHORTCUTS_INHIBIT_MANAGER_V1_ERROR_ALREADY_INHIBITED,
                      "the surface already inhibits shortcuts on this seat");
                  return;
                }
                wl_resource *inhibitor = wl_resource_create(
                    client, &zwp_keyboard_shortcuts_inhibitor_v1_interface,
                    wl_resource_get_version(resource), id);
                if (!inhibitor) {
                  wl_client_post_no_memory(client);
                  return;
                }
                if (!owner || !seat) {
                  wl_resource_set_implementation(inhibitor, &kInhibitor,
                                                 nullptr, nullptr);
                  return;
                }
                auto *i =
                    new ShortcutsInhibitor(*owner, *surface, *seat, inhibitor);
                owner->newInhibitor.emit(*i);
              },
  };
};

ShortcutsInhibitor::ShortcutsInhibitor(ShortcutsInhibitManager &owner,
                                       Surface &surface, Seat &seat,
                                       wl_resource *resource)
    : owner_(&owner), surface_(surface), seat_(seat), resource_(resource) {
  owner.inhibitors_.push_back(this);
  wl_resource_set_implementation(
      resource, &ShortcutsInhibitManager::Protocol::kInhibitor, this,
      [](wl_resource *r) { delete data<ShortcutsInhibitor>(r); });
  auto gone = [this] {
    wl_resource_set_user_data(resource_, nullptr);
    delete this;
  };
  surfaceDestroying_ = surface.destroying.connect(gone);
  seatDestroying_ = seat.destroying.connect(gone);
}

ShortcutsInhibitor::~ShortcutsInhibitor() {
  destroying.emit();
  if (owner_)
    std::erase(owner_->inhibitors_, this);
}

void ShortcutsInhibitor::activate() {
  if (active_)
    return;
  active_ = true;
  zwp_keyboard_shortcuts_inhibitor_v1_send_active(resource_);
}

void ShortcutsInhibitor::deactivate() {
  if (!active_)
    return;
  active_ = false;
  zwp_keyboard_shortcuts_inhibitor_v1_send_inactive(resource_);
}

ShortcutsInhibitManager::ShortcutsInhibitManager(wl_display *display) {
  wl_list_init(&resources_);
  global_ = wl_global_create(
      display, &zwp_keyboard_shortcuts_inhibit_manager_v1_interface, 1, this,
      [](wl_client *client, void *data, std::uint32_t version,
         std::uint32_t id) {
        bindManager(client, data,
                    &zwp_keyboard_shortcuts_inhibit_manager_v1_interface,
                    &Protocol::kManager, version, id,
                    &static_cast<ShortcutsInhibitManager *>(data)->resources_);
      });
}

std::unique_ptr<ShortcutsInhibitManager>
ShortcutsInhibitManager::create(Display &display) {
  std::unique_ptr<ShortcutsInhibitManager> self(
      new ShortcutsInhibitManager(display.native()));
  return self->global_ ? std::move(self) : nullptr;
}

ShortcutsInhibitManager::~ShortcutsInhibitManager() {
  for (ShortcutsInhibitor *i : inhibitors_)
    i->owner_ = nullptr;
  detach(&resources_);
  wl_global_destroy(global_);
}

ShortcutsInhibitor *ShortcutsInhibitManager::inhibitor(Seat &seat,
                                                       Surface &surface) const {
  const auto it = std::ranges::find_if(inhibitors_, [&](auto *i) {
    return &i->seat() == &seat && &i->surface() == &surface;
  });
  return it == inhibitors_.end() ? nullptr : *it;
}

} // namespace kwx::wayland
