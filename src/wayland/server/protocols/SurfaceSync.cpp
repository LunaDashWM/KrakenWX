#include "krakenwx/wayland/server/protocols/SurfaceSync.hpp"

#include "krakenwx/gfx/SyncTimeline.hpp"

#include "wayland/Resources.hpp"
#include "wayland/server/protocols/SurfaceExtension.hpp"

#include "commit-timing-v1-protocol.h"
#include "fifo-v1-protocol.h"
#include "linux-drm-syncobj-v1-protocol.h"

#include <algorithm>
#include <chrono>
#include <deque>
#include <list>
#include <optional>
#include <tuple>
#include <unordered_map>

namespace kwx::wayland {

namespace {

using Timeline = std::shared_ptr<gfx::SyncTimeline>;

struct Point {
  Timeline timeline;
  std::uint64_t point = 0;
};

Point point(wl_resource *timeline, std::uint32_t hi, std::uint32_t lo) {
  return {*static_cast<Timeline *>(wl_resource_get_user_data(timeline)),
          static_cast<std::uint64_t>(hi) << 32 | lo};
}

// Signals a release point once the last consumer lets go of the buffer.
void releaseWhenFree(gfx::BufferLock lock, Point release) {
  struct Release {
    Point point;
    Signal<>::Connection released;
  };
  auto *pending = new Release{std::move(release), {}};
  pending->released = lock->released.connect([pending] {
    pending->point.timeline->signal(pending->point.point);
    delete pending;
  });
}

struct SyncSurface : SurfaceExtension<SyncSurface> {
  SyncSurface(Surface &surface, wl_resource *resource, EventLoop &loop)
      : SurfaceExtension(surface, resource), loop(loop) {
    validating = surface.validating.connect(
        [this](const SurfaceState &state, bool &valid) {
          valid = valid && validate(state);
        });
    committed = surface.committed.connect([this] { retire(); });
  }
  ~SyncSurface() {
    for (const auto &[id, waiter] : waiters)
      if (surface_)
        surface_->unlock(id);
    for (Held &held : holds)
      releaseWhenFree(std::move(held.lock), std::move(held.release));
  }
  void surfaceGone() {
    waiters.clear();
    for (Held &held : holds)
      releaseWhenFree(std::move(held.lock), std::move(held.release));
    holds.clear();
  }

  bool fail(std::uint32_t error, const char *message) {
    wl_resource_post_error(resource_, error, "%s", message);
    return false;
  }

  bool validate(const SurfaceState &state) {
    const bool attaching = state.fields & SurfaceState::BufferField;
    const auto &buffer = state.buffer;
    Point a = std::exchange(acquire, {});
    Point r = std::exchange(release, {});
    if (!attaching || !buffer) {
      if (a.timeline || r.timeline)
        return fail(WP_LINUX_DRM_SYNCOBJ_SURFACE_V1_ERROR_NO_BUFFER,
                    "sync points without a buffer");
      return true;
    }
    if (!a.timeline)
      return fail(WP_LINUX_DRM_SYNCOBJ_SURFACE_V1_ERROR_NO_ACQUIRE_POINT,
                  "no acquire point");
    if (!r.timeline)
      return fail(WP_LINUX_DRM_SYNCOBJ_SURFACE_V1_ERROR_NO_RELEASE_POINT,
                  "no release point");
    if (a.timeline == r.timeline && a.point >= r.point)
      return fail(WP_LINUX_DRM_SYNCOBJ_SURFACE_V1_ERROR_CONFLICTING_POINTS,
                  "the release point is not after the acquire point");
    if (!buffer->dmabuf())
      return fail(WP_LINUX_DRM_SYNCOBJ_SURFACE_V1_ERROR_UNSUPPORTED_BUFFER,
                  "not a dmabuf");
    const std::uint64_t id = surface_->lockPending();
    holds.push_back({id, gfx::BufferLock(buffer), std::move(r)});
    auto waiter = a.timeline->wait(loop, a.point, false, [this, id] {
      // The callback goes with its waiter.
      SyncSurface *self = this;
      const std::uint64_t lock = id;
      self->waiters.erase(lock);
      self->surface_->unlock(lock);
    });
    if (waiter)
      waiters.emplace(id, std::move(waiter));
    else
      surface_->unlock(id);
    return true;
  }

  // Commits that left the queue and whose buffer is not shown any more.
  void retire() {
    const SurfaceState &current = surface_->current();
    if (!(current.fields & SurfaceState::BufferField))
      return;
    const std::uint64_t applied = surface_->commitId();
    std::erase_if(holds, [&](Held &held) {
      if (held.id > applied || held.lock.get() == current.buffer.get())
        return false;
      releaseWhenFree(std::move(held.lock), std::move(held.release));
      return true;
    });
  }

  struct Held {
    std::uint64_t id;
    gfx::BufferLock lock;
    Point release;
  };
  EventLoop &loop;
  Point acquire, release;
  std::list<Held> holds;
  std::unordered_map<std::uint64_t, std::unique_ptr<gfx::SyncTimeline::Waiter>>
      waiters;
  Signal<const SurfaceState &, bool &>::Connection validating;
  Signal<>::Connection committed;
};

SyncSurface *syncSurface(wl_resource *resource) {
  SyncSurface *s = SyncSurface::from(resource);
  if (s && !s->surface()) {
    wl_resource_post_error(resource,
                           WP_LINUX_DRM_SYNCOBJ_SURFACE_V1_ERROR_NO_SURFACE,
                           "the surface is gone");
    return nullptr;
  }
  return s;
}

// How often barriers clear on a surface no output shows: the spec lets a
// hidden surface's queue drain slowly, never stop.
constexpr std::chrono::seconds kHiddenRefresh(1);

// A barrier set by a commit holds back the next waiting commit until the
// surface refreshes: an output showing it paints a frame, or the slow timer
// fires while it is hidden.
struct Fifo : SurfaceExtension<Fifo> {
  Fifo(Surface &surface, wl_resource *resource, EventLoop &loop)
      : SurfaceExtension(surface, resource),
        slow(loop.timer([this] { refreshed(); })) {
    validating =
        surface.validating.connect([this](const SurfaceState &, bool &valid) {
          if (valid)
            take();
        });
    refreshes = surface.refreshed.connect([this] { refreshed(); });
  }
  ~Fifo() {
    if (surface_)
      for (const Waiting &w : waiting)
        surface_->unlock(w.lock);
  }
  void surfaceGone() {
    waiting.clear();
    slow.reset();
  }

  void take() {
    const bool wait = std::exchange(pendingWait, false);
    const bool set = std::exchange(pendingSet, false);
    if (wait && (barrier || !waiting.empty())) {
      waiting.push_back({surface_->lockPending(), set});
      if (slow && !slow->armed())
        slow->armAfter(kHiddenRefresh);
      surface_->refreshNeeded.emit();
    } else if (set) {
      barrier = true;
    }
  }

  void refreshed() {
    barrier = false;
    while (surface_ && !waiting.empty() && !barrier) {
      const Waiting w = waiting.front();
      waiting.pop_front();
      barrier = w.sets;
      surface_->unlock(w.lock);
    }
    if (!slow)
      return;
    if (waiting.empty())
      slow->disarm();
    else
      slow->armAfter(kHiddenRefresh);
  }

  struct Waiting {
    std::uint64_t lock;
    bool sets;
  };
  bool pendingSet = false;
  bool pendingWait = false;
  bool barrier = false;
  std::deque<Waiting> waiting;
  std::unique_ptr<EventLoop::Timer> slow;
  Signal<const SurfaceState &, bool &>::Connection validating;
  Signal<>::Connection refreshes;
};

Fifo *fifo(wl_resource *resource) {
  Fifo *f = Fifo::from(resource);
  if (!f->surface()) {
    wl_resource_post_error(resource, WP_FIFO_V1_ERROR_SURFACE_DESTROYED,
                           "the surface is gone");
    return nullptr;
  }
  return f;
}

// Holds commits back until their timestamps.
struct CommitTimer : SurfaceExtension<CommitTimer> {
  CommitTimer(Surface &surface, wl_resource *resource, EventLoop &loop)
      : SurfaceExtension(surface, resource), loop(loop) {
    validating =
        surface.validating.connect([this](const SurfaceState &, bool &valid) {
          if (valid && target)
            hold(*std::exchange(target, std::nullopt));
        });
  }
  ~CommitTimer() {
    if (surface_)
      for (const auto &[id, timer] : timers)
        surface_->unlock(id);
  }
  void surfaceGone() { timers.clear(); }

  void hold(const timespec &when) {
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (std::tie(when.tv_sec, when.tv_nsec) <=
        std::tie(now.tv_sec, now.tv_nsec))
      return;
    const std::uint64_t id = surface_->lockPending();
    auto timer = loop.timer([this, id] {
      CommitTimer *self = this;
      const std::uint64_t lock = id;
      self->timers.erase(lock);
      self->surface_->unlock(lock);
    });
    if (!timer) {
      surface_->unlock(id);
      return;
    }
    timer->armAt(std::chrono::seconds(when.tv_sec) +
                 std::chrono::nanoseconds(when.tv_nsec));
    timers[id] = std::move(timer);
  }

  EventLoop &loop;
  std::optional<timespec> target;
  std::unordered_map<std::uint64_t, std::unique_ptr<EventLoop::Timer>> timers;
  Signal<const SurfaceState &, bool &>::Connection validating;
};

} // namespace

struct SyncProtocol {
  static constexpr struct wp_linux_drm_syncobj_timeline_v1_interface kTimeline =
      {.destroy = destroyResource};

  static constexpr struct wp_linux_drm_syncobj_surface_v1_interface kSurface = {
      .destroy = destroyResource,
      .set_acquire_point =
          [](wl_client *, wl_resource *resource, wl_resource *timeline,
             std::uint32_t hi, std::uint32_t lo) {
            if (SyncSurface *s = syncSurface(resource))
              s->acquire = point(timeline, hi, lo);
          },
      .set_release_point =
          [](wl_client *, wl_resource *resource, wl_resource *timeline,
             std::uint32_t hi, std::uint32_t lo) {
            if (SyncSurface *s = syncSurface(resource))
              s->release = point(timeline, hi, lo);
          },
  };

  static constexpr struct wp_linux_drm_syncobj_manager_v1_interface
      kSyncManager = {
          .destroy = destroyResource,
          .get_surface =
              [](wl_client *client, wl_resource *resource, std::uint32_t id,
                 wl_resource *surface) {
                auto *manager = static_cast<DrmSyncobjManager *>(
                    wl_resource_get_user_data(resource));
                if (!manager) {
                  wl_resource *r = wl_resource_create(
                      client, &wp_linux_drm_syncobj_surface_v1_interface,
                      wl_resource_get_version(resource), id);
                  if (r)
                    wl_resource_set_implementation(r, &kSurface, nullptr,
                                                   nullptr);
                  return;
                }
                SyncSurface::create(
                    client, resource,
                    &wp_linux_drm_syncobj_surface_v1_interface, &kSurface, id,
                    surface,
                    WP_LINUX_DRM_SYNCOBJ_MANAGER_V1_ERROR_SURFACE_EXISTS,
                    manager->display_.loop());
              },
          .import_timeline =
              [](wl_client *client, wl_resource *resource, std::uint32_t id,
                 std::int32_t fd) {
                UniqueFd owned(fd);
                auto *manager = static_cast<DrmSyncobjManager *>(
                    wl_resource_get_user_data(resource));
                wl_resource *r = wl_resource_create(
                    client, &wp_linux_drm_syncobj_timeline_v1_interface,
                    wl_resource_get_version(resource), id);
                if (!r) {
                  wl_client_post_no_memory(client);
                  return;
                }
                Timeline timeline =
                    manager ? gfx::SyncTimeline::import(manager->drmFd_,
                                                        std::move(owned))
                            : nullptr;
                if (!timeline) {
                  wl_resource_post_error(
                      resource,
                      WP_LINUX_DRM_SYNCOBJ_MANAGER_V1_ERROR_INVALID_TIMELINE,
                      "cannot import the timeline");
                  return;
                }
                wl_resource_set_implementation(
                    r, &kTimeline, new Timeline(std::move(timeline)),
                    [](wl_resource *t) {
                      delete static_cast<Timeline *>(
                          wl_resource_get_user_data(t));
                    });
              },
  };

  static constexpr struct wp_fifo_v1_interface kFifo = {
      .set_barrier =
          [](wl_client *, wl_resource *resource) {
            if (Fifo *f = fifo(resource))
              f->pendingSet = true;
          },
      .wait_barrier =
          [](wl_client *, wl_resource *resource) {
            if (Fifo *f = fifo(resource))
              f->pendingWait = true;
          },
      .destroy = destroyResource,
  };

  static constexpr struct wp_fifo_manager_v1_interface kFifoManager = {
      .destroy = destroyResource,
      .get_fifo =
          [](wl_client *client, wl_resource *resource, std::uint32_t id,
             wl_resource *surface) {
            auto *manager =
                static_cast<FifoManager *>(wl_resource_get_user_data(resource));
            if (!manager) {
              wl_resource *r =
                  wl_resource_create(client, &wp_fifo_v1_interface,
                                     wl_resource_get_version(resource), id);
              if (r)
                wl_resource_set_implementation(r, &kFifo, nullptr, nullptr);
              return;
            }
            Fifo::create(client, resource, &wp_fifo_v1_interface, &kFifo, id,
                         surface, WP_FIFO_MANAGER_V1_ERROR_ALREADY_EXISTS,
                         manager->display_.loop());
          },
  };

  static constexpr struct wp_commit_timer_v1_interface kTimer = {
      .set_timestamp =
          [](wl_client *, wl_resource *resource, std::uint32_t hi,
             std::uint32_t lo, std::uint32_t nsec) {
            CommitTimer *t = CommitTimer::from(resource);
            if (!t)
              return;
            if (!t->surface()) {
              wl_resource_post_error(resource,
                                     WP_COMMIT_TIMER_V1_ERROR_SURFACE_DESTROYED,
                                     "the surface is gone");
            } else if (nsec >= 1'000'000'000) {
              wl_resource_post_error(resource,
                                     WP_COMMIT_TIMER_V1_ERROR_INVALID_TIMESTAMP,
                                     "nanoseconds out of range");
            } else if (t->target) {
              wl_resource_post_error(resource,
                                     WP_COMMIT_TIMER_V1_ERROR_TIMESTAMP_EXISTS,
                                     "the commit has a timestamp");
            } else {
              t->target =
                  timespec{static_cast<time_t>(
                               static_cast<std::uint64_t>(hi) << 32 | lo),
                           static_cast<long>(nsec)};
            }
          },
      .destroy = destroyResource,
  };

  static constexpr struct wp_commit_timing_manager_v1_interface kTimingManager =
      {
          .destroy = destroyResource,
          .get_timer =
              [](wl_client *client, wl_resource *resource, std::uint32_t id,
                 wl_resource *surface) {
                auto *manager = static_cast<CommitTimingManager *>(
                    wl_resource_get_user_data(resource));
                if (!manager) {
                  wl_resource *r =
                      wl_resource_create(client, &wp_commit_timer_v1_interface,
                                         wl_resource_get_version(resource), id);
                  if (r)
                    wl_resource_set_implementation(r, &kTimer, nullptr,
                                                   nullptr);
                  return;
                }
                CommitTimer::create(
                    client, resource, &wp_commit_timer_v1_interface, &kTimer,
                    id, surface,
                    WP_COMMIT_TIMING_MANAGER_V1_ERROR_COMMIT_TIMER_EXISTS,
                    manager->display_.loop());
              },
  };

  template <typename Manager>
  static void bind(wl_client *client, Manager *manager,
                   const wl_interface *iface, const void *impl,
                   std::uint32_t version, std::uint32_t id) {
    wl_resource *resource =
        wl_resource_create(client, iface, static_cast<int>(version), id);
    if (!resource) {
      wl_client_post_no_memory(client);
      return;
    }
    wl_resource_set_implementation(resource, impl, manager, unlink);
    wl_list_insert(&manager->resources_, wl_resource_get_link(resource));
  }
};

std::unique_ptr<DrmSyncobjManager> DrmSyncobjManager::create(Display &display,
                                                             int drmFd) {
  std::unique_ptr<DrmSyncobjManager> self(
      new DrmSyncobjManager(display, drmFd));
  wl_list_init(&self->resources_);
  self->global_ = wl_global_create(
      display.native(), &wp_linux_drm_syncobj_manager_v1_interface, 1,
      self.get(),
      [](wl_client *client, void *data, std::uint32_t version,
         std::uint32_t id) {
        SyncProtocol::bind(client, static_cast<DrmSyncobjManager *>(data),
                           &wp_linux_drm_syncobj_manager_v1_interface,
                           &SyncProtocol::kSyncManager, version, id);
      });
  return self->global_ ? std::move(self) : nullptr;
}

DrmSyncobjManager::~DrmSyncobjManager() {
  detach(&resources_);
  wl_global_destroy(global_);
}

std::unique_ptr<FifoManager> FifoManager::create(Display &display) {
  std::unique_ptr<FifoManager> self(new FifoManager(display));
  wl_list_init(&self->resources_);
  self->global_ = wl_global_create(
      display.native(), &wp_fifo_manager_v1_interface, 1, self.get(),
      [](wl_client *client, void *data, std::uint32_t version,
         std::uint32_t id) {
        SyncProtocol::bind(client, static_cast<FifoManager *>(data),
                           &wp_fifo_manager_v1_interface,
                           &SyncProtocol::kFifoManager, version, id);
      });
  return self->global_ ? std::move(self) : nullptr;
}

FifoManager::~FifoManager() {
  detach(&resources_);
  wl_global_destroy(global_);
}

std::unique_ptr<CommitTimingManager>
CommitTimingManager::create(Display &display) {
  std::unique_ptr<CommitTimingManager> self(new CommitTimingManager(display));
  wl_list_init(&self->resources_);
  self->global_ = wl_global_create(
      display.native(), &wp_commit_timing_manager_v1_interface, 1, self.get(),
      [](wl_client *client, void *data, std::uint32_t version,
         std::uint32_t id) {
        SyncProtocol::bind(client, static_cast<CommitTimingManager *>(data),
                           &wp_commit_timing_manager_v1_interface,
                           &SyncProtocol::kTimingManager, version, id);
      });
  return self->global_ ? std::move(self) : nullptr;
}

CommitTimingManager::~CommitTimingManager() {
  detach(&resources_);
  wl_global_destroy(global_);
}

} // namespace kwx::wayland
