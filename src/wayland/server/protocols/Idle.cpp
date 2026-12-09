#include "krakenwx/wayland/server/protocols/Idle.hpp"

#include "wayland/Resources.hpp"

#include "krakenwx/wayland/seat/Seat.hpp"

#include "ext-idle-notify-v1-protocol.h"
#include "idle-inhibit-unstable-v1-protocol.h"

#include <algorithm>

namespace kwx::wayland {

struct IdleNotifier::Notification {
  Notification(IdleNotifier *o, wl_resource *r, Seat *s, std::uint32_t t,
               bool input)
      : owner(o), resource(r), seat(s), timeoutMs(t), inputOnly(input) {}
  IdleNotifier *owner;
  wl_resource *resource;
  Seat *seat;
  std::uint32_t timeoutMs;
  // Input-only notifications ignore inhibitors.
  bool inputOnly;
  bool idle = false;
  wl_event_source *timer = nullptr;
  Signal<>::Connection seatDestroying;

  ~Notification() {
    if (timer)
      wl_event_source_remove(timer);
    if (owner)
      std::erase(owner->notifications_, this);
  }
  bool held() const { return owner && owner->inhibited_ && !inputOnly; }
  void restart() {
    if (timer)
      wl_event_source_timer_update(
          timer, held() ? 0 : static_cast<int>(std::max(timeoutMs, 1u)));
  }
  void resume() {
    if (idle) {
      idle = false;
      ext_idle_notification_v1_send_resumed(resource);
    }
    restart();
  }
};

struct IdleProtocol {
  using Notification = IdleNotifier::Notification;

  static constexpr struct ext_idle_notification_v1_interface kNotification = {
      .destroy = destroyResource,
  };

  static void notification(wl_client *client, wl_resource *resource,
                           std::uint32_t id, std::uint32_t timeout,
                           wl_resource *seatResource, bool inputOnly) {
    auto *owner =
        static_cast<IdleNotifier *>(wl_resource_get_user_data(resource));
    wl_resource *r =
        wl_resource_create(client, &ext_idle_notification_v1_interface,
                           wl_resource_get_version(resource), id);
    if (!r) {
      wl_client_post_no_memory(client);
      return;
    }
    Seat *seat = Seat::from(seatResource);
    if (!owner || !seat) {
      wl_resource_set_implementation(r, &kNotification, nullptr, nullptr);
      return;
    }
    auto *n = new Notification(owner, r, seat, timeout, inputOnly);
    owner->notifications_.push_back(n);
    wl_resource_set_implementation(r, &kNotification, n, [](wl_resource *res) {
      delete static_cast<Notification *>(wl_resource_get_user_data(res));
    });
    n->timer = wl_event_loop_add_timer(
        owner->loop_,
        [](void *data) {
          auto *self = static_cast<Notification *>(data);
          if (!self->idle && !self->held()) {
            self->idle = true;
            ext_idle_notification_v1_send_idled(self->resource);
          }
          return 0;
        },
        n);
    n->seatDestroying = seat->destroying.connect([n] {
      wl_resource_set_user_data(n->resource, nullptr);
      delete n;
    });
    n->restart();
  }

  static constexpr struct ext_idle_notifier_v1_interface kNotifier = {
      .destroy = destroyResource,
      .get_idle_notification =
          [](wl_client *client, wl_resource *resource, std::uint32_t id,
             std::uint32_t timeout, wl_resource *seat) {
            notification(client, resource, id, timeout, seat, false);
          },
#ifdef EXT_IDLE_NOTIFIER_V1_GET_INPUT_IDLE_NOTIFICATION_SINCE_VERSION
      .get_input_idle_notification =
          [](wl_client *client, wl_resource *resource, std::uint32_t id,
             std::uint32_t timeout, wl_resource *seat) {
            notification(client, resource, id, timeout, seat, true);
          },
#endif
  };

  static constexpr struct zwp_idle_inhibitor_v1_interface kInhibitor = {
      .destroy = destroyResource,
  };

  static constexpr struct zwp_idle_inhibit_manager_v1_interface
      kInhibitManager = {
          .destroy = destroyResource,
          .create_inhibitor =
              [](wl_client *client, wl_resource *resource, std::uint32_t id,
                 wl_resource *surface) {
                auto *owner = static_cast<IdleInhibitManager *>(
                    wl_resource_get_user_data(resource));
                wl_resource *r =
                    wl_resource_create(client, &zwp_idle_inhibitor_v1_interface,
                                       wl_resource_get_version(resource), id);
                if (!r) {
                  wl_client_post_no_memory(client);
                  return;
                }
                if (!owner) {
                  wl_resource_set_implementation(r, &kInhibitor, nullptr,
                                                 nullptr);
                  return;
                }
                auto *inhibitor =
                    new IdleInhibitor(*owner, *Surface::from(surface), r);
                owner->newInhibitor.emit(*inhibitor);
              },
  };

  static void bind(wl_client *client, void *data, const wl_interface *iface,
                   const void *impl, std::uint32_t version, std::uint32_t id,
                   wl_list *list) {
    wl_resource *resource =
        wl_resource_create(client, iface, static_cast<int>(version), id);
    if (!resource) {
      wl_client_post_no_memory(client);
      return;
    }
    wl_resource_set_implementation(resource, impl, data, unlink);
    wl_list_insert(list, wl_resource_get_link(resource));
  }
};

IdleNotifier::IdleNotifier(wl_display *display)
    : loop_(wl_display_get_event_loop(display)) {
  wl_list_init(&resources_);
#ifdef EXT_IDLE_NOTIFIER_V1_GET_INPUT_IDLE_NOTIFICATION_SINCE_VERSION
  constexpr int kVersion = 2;
#else
  constexpr int kVersion = 1;
#endif
  global_ = wl_global_create(
      display, &ext_idle_notifier_v1_interface, kVersion, this,
      [](wl_client *client, void *data, std::uint32_t version,
         std::uint32_t id) {
        IdleProtocol::bind(client, data, &ext_idle_notifier_v1_interface,
                           &IdleProtocol::kNotifier, version, id,
                           &static_cast<IdleNotifier *>(data)->resources_);
      });
}

std::unique_ptr<IdleNotifier> IdleNotifier::create(Display &display) {
  std::unique_ptr<IdleNotifier> self(new IdleNotifier(display.native()));
  return self->global_ ? std::move(self) : nullptr;
}

IdleNotifier::~IdleNotifier() {
  for (Notification *n : notifications_) {
    n->owner = nullptr;
    wl_event_source_remove(n->timer);
    n->timer = nullptr;
  }
  detach(&resources_);
  wl_global_destroy(global_);
}

void IdleNotifier::activity(Seat &seat) {
  for (Notification *n : notifications_)
    if (n->seat == &seat)
      n->resume();
}

void IdleNotifier::setInhibited(bool inhibited) {
  if (inhibited == inhibited_)
    return;
  inhibited_ = inhibited;
  for (Notification *n : notifications_)
    if (!n->inputOnly)
      n->resume();
}

IdleInhibitor::IdleInhibitor(IdleInhibitManager &owner, Surface &surface,
                             wl_resource *resource)
    : owner_(&owner), surface_(surface), resource_(resource) {
  owner.inhibitors_.push_back(this);
  wl_resource_set_implementation(
      resource, &IdleProtocol::kInhibitor, this, [](wl_resource *r) {
        delete static_cast<IdleInhibitor *>(wl_resource_get_user_data(r));
      });
  surfaceDestroying_ = surface.destroying.connect([this] {
    wl_resource_set_user_data(resource_, nullptr);
    delete this;
  });
}

IdleInhibitor::~IdleInhibitor() {
  destroying.emit();
  if (owner_)
    std::erase(owner_->inhibitors_, this);
}

IdleInhibitManager::IdleInhibitManager(wl_display *display) {
  wl_list_init(&resources_);
  global_ = wl_global_create(
      display, &zwp_idle_inhibit_manager_v1_interface, 1, this,
      [](wl_client *client, void *data, std::uint32_t version,
         std::uint32_t id) {
        IdleProtocol::bind(
            client, data, &zwp_idle_inhibit_manager_v1_interface,
            &IdleProtocol::kInhibitManager, version, id,
            &static_cast<IdleInhibitManager *>(data)->resources_);
      });
}

std::unique_ptr<IdleInhibitManager>
IdleInhibitManager::create(Display &display) {
  std::unique_ptr<IdleInhibitManager> self(
      new IdleInhibitManager(display.native()));
  return self->global_ ? std::move(self) : nullptr;
}

IdleInhibitManager::~IdleInhibitManager() {
  for (IdleInhibitor *i : inhibitors_)
    i->owner_ = nullptr;
  detach(&resources_);
  wl_global_destroy(global_);
}

} // namespace kwx::wayland
