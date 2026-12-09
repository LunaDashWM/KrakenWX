#include "krakenwx/wayland/server/protocols/SessionLock.hpp"

#include "wayland/Resources.hpp"

#include "krakenwx/wayland/server/OutputGlobal.hpp"

#include "ext-session-lock-v1-protocol.h"

#include <algorithm>

namespace kwx::wayland {

struct SessionLockProtocol {
  template <typename T> static T *self(wl_resource *resource) {
    return static_cast<T *>(wl_resource_get_user_data(resource));
  }

  static constexpr struct ext_session_lock_surface_v1_interface kSurface = {
      .destroy = destroyResource,
      .ack_configure =
          [](wl_client *, wl_resource *resource, std::uint32_t serial) {
            auto *s = self<SessionLockSurface>(resource);
            if (!s)
              return;
            const auto it = std::ranges::find(
                s->sent_, serial, &std::pair<std::uint32_t, Size>::first);
            if (it == s->sent_.end()) {
              wl_resource_post_error(
                  resource, EXT_SESSION_LOCK_SURFACE_V1_ERROR_INVALID_SERIAL,
                  "wrong configure serial %u", serial);
              return;
            }
            s->acked_ = it->second;
            s->sent_.erase(s->sent_.begin(), it + 1);
          },
  };

  static constexpr struct ext_session_lock_v1_interface kLock = {
      .destroy =
          [](wl_client *, wl_resource *resource) {
            auto *lock = self<SessionLock>(resource);
            if (lock && lock->locked_) {
              wl_resource_post_error(resource,
                                     EXT_SESSION_LOCK_V1_ERROR_INVALID_DESTROY,
                                     "locked: use unlock_and_destroy");
              return;
            }
            wl_resource_destroy(resource);
          },
      .get_lock_surface =
          [](wl_client *client, wl_resource *resource, std::uint32_t id,
             wl_resource *surfaceResource, wl_resource *outputResource) {
            auto *lock = self<SessionLock>(resource);
            Surface *surface = Surface::from(surfaceResource);
            OutputGlobal *output = OutputGlobal::from(outputResource);
            if (surface->hasBuffer()) {
              wl_resource_post_error(
                  resource, EXT_SESSION_LOCK_V1_ERROR_ALREADY_CONSTRUCTED,
                  "the surface has a buffer");
              return;
            }
            if (lock && output &&
                std::ranges::any_of(lock->surfaces_, [&](auto *s) {
                  return s->output_ == output;
                })) {
              wl_resource_post_error(resource,
                                     EXT_SESSION_LOCK_V1_ERROR_DUPLICATE_OUTPUT,
                                     "the output has a lock surface");
              return;
            }
            wl_resource *surfaceLock = wl_resource_create(
                client, &ext_session_lock_surface_v1_interface,
                wl_resource_get_version(resource), id);
            if (!surfaceLock) {
              wl_client_post_no_memory(client);
              return;
            }
            if (!lock) {
              wl_resource_set_implementation(surfaceLock, &kSurface, nullptr,
                                             nullptr);
              return;
            }
            std::unique_ptr<SessionLockSurface> role(
                new SessionLockSurface(*lock, *surface, surfaceLock, output));
            SessionLockSurface *s = role.get();
            if (!surface->setRole(std::move(role), resource,
                                  EXT_SESSION_LOCK_V1_ERROR_ROLE))
              return;
            lock->surfaces_.push_back(s);
            lock->newSurface.emit(*s);
          },
      .unlock_and_destroy =
          [](wl_client *, wl_resource *resource) {
            auto *lock = self<SessionLock>(resource);
            if (lock && !lock->locked_) {
              wl_resource_post_error(resource,
                                     EXT_SESSION_LOCK_V1_ERROR_INVALID_UNLOCK,
                                     "not locked");
              return;
            }
            if (lock) {
              lock->locked_ = false;
              lock->unlocked.emit();
            }
            wl_resource_destroy(resource);
          },
  };

  static constexpr struct ext_session_lock_manager_v1_interface kManager = {
      .destroy = destroyResource,
      .lock =
          [](wl_client *client, wl_resource *resource, std::uint32_t id) {
            auto *manager = self<SessionLockManager>(resource);
            wl_resource *lockResource =
                wl_resource_create(client, &ext_session_lock_v1_interface,
                                   wl_resource_get_version(resource), id);
            if (!lockResource) {
              wl_client_post_no_memory(client);
              return;
            }
            auto *lock = new SessionLock(lockResource);
            wl_resource_set_implementation(
                lockResource, &kLock, lock,
                [](wl_resource *r) { delete self<SessionLock>(r); });
            if (manager)
              manager->newLock.emit(*lock);
            else
              lock->deny();
          },
  };
};

SessionLockSurface::SessionLockSurface(SessionLock &lock, Surface &surface,
                                       wl_resource *resource,
                                       OutputGlobal *output)
    : lock_(lock), surface_(surface), resource_(resource), output_(output) {
  if (output)
    outputDestroying_ = output->destroying.connect([this] {
      output_ = nullptr;
      outputDestroying_.disconnect();
    });
  wl_resource_set_implementation(
      resource, &SessionLockProtocol::kSurface, this, [](wl_resource *r) {
        if (auto *s = SessionLockProtocol::self<SessionLockSurface>(r)) {
          s->resource_ = nullptr;
          s->surface_.resetRole();
        }
      });
}

SessionLockSurface::~SessionLockSurface() {
  destroying.emit();
  std::erase(lock_.surfaces_, this);
  if (resource_)
    wl_resource_set_user_data(resource_, nullptr);
}

bool SessionLockSurface::precommit(const SurfaceState &pending) {
  if (!resource_)
    return true;
  if (!acked_ && !mapped_) {
    wl_resource_post_error(
        resource_, EXT_SESSION_LOCK_SURFACE_V1_ERROR_COMMIT_BEFORE_FIRST_ACK,
        "commit before the first ack_configure");
    return false;
  }
  if ((pending.fields & SurfaceState::BufferField) && !pending.buffer) {
    wl_resource_post_error(resource_,
                           EXT_SESSION_LOCK_SURFACE_V1_ERROR_NULL_BUFFER,
                           "a lock surface cannot unmap");
    return false;
  }
  return true;
}

void SessionLockSurface::applied() {
  if (!resource_ || !surface_.hasBuffer())
    return;
  if (acked_ && (surface_.width() != acked_->width() ||
                 surface_.height() != acked_->height())) {
    wl_resource_post_error(
        resource_, EXT_SESSION_LOCK_SURFACE_V1_ERROR_DIMENSIONS_MISMATCH,
        "the buffer is not the configured size");
    return;
  }
  if (!mapped_) {
    mapped_ = true;
    mapping.emit();
  }
  committed.emit();
}

std::uint32_t SessionLockSurface::configure(int width, int height) {
  if (!resource_)
    return 0;
  const std::uint32_t serial = wl_display_next_serial(
      wl_client_get_display(wl_resource_get_client(resource_)));
  ext_session_lock_surface_v1_send_configure(
      resource_, serial, static_cast<std::uint32_t>(width),
      static_cast<std::uint32_t>(height));
  sent_.emplace_back(serial, Size{width, height});
  return serial;
}

SessionLock::~SessionLock() {
  destroying.emit();
  while (!surfaces_.empty())
    surfaces_.back()->surface().resetRole();
}

wl_client *SessionLock::client() const {
  return wl_resource_get_client(resource_);
}

void SessionLock::sendLocked() {
  if (locked_ || denied_)
    return;
  locked_ = true;
  ext_session_lock_v1_send_locked(resource_);
}

void SessionLock::deny() {
  if (locked_ || denied_)
    return;
  denied_ = true;
  ext_session_lock_v1_send_finished(resource_);
}

SessionLockManager::SessionLockManager(wl_display *display) {
  wl_list_init(&resources_);
  global_ = wl_global_create(
      display, &ext_session_lock_manager_v1_interface, 1, this,
      [](wl_client *client, void *data, std::uint32_t version,
         std::uint32_t id) {
        wl_resource *resource =
            wl_resource_create(client, &ext_session_lock_manager_v1_interface,
                               static_cast<int>(version), id);
        if (!resource) {
          wl_client_post_no_memory(client);
          return;
        }
        wl_resource_set_implementation(resource, &SessionLockProtocol::kManager,
                                       data, unlink);
        wl_list_insert(&static_cast<SessionLockManager *>(data)->resources_,
                       wl_resource_get_link(resource));
      });
}

std::unique_ptr<SessionLockManager>
SessionLockManager::create(Display &display) {
  std::unique_ptr<SessionLockManager> manager(
      new SessionLockManager(display.native()));
  return manager->global_ ? std::move(manager) : nullptr;
}

SessionLockManager::~SessionLockManager() {
  detach(&resources_);
  wl_global_destroy(global_);
}

} // namespace kwx::wayland
