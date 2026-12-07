#pragma once

#include "krakenwx/core/EventLoop.hpp"
#include "krakenwx/core/UniqueFd.hpp"

#include <cstdint>
#include <functional>
#include <memory>

namespace kwx::gfx {

// A DRM syncobj timeline: client acquire/release points (linux-drm-syncobj)
// and the fences KrakenWX hands to renderers and KMS.
class SyncTimeline {
public:
  static std::unique_ptr<SyncTimeline> create(int drmFd);
  // Takes a syncobj fd (from a client).
  static std::unique_ptr<SyncTimeline> import(int drmFd, UniqueFd syncobj);
  ~SyncTimeline();
  SyncTimeline(const SyncTimeline &) = delete;
  SyncTimeline &operator=(const SyncTimeline &) = delete;

  std::uint32_t handle() const { return handle_; }

  bool signal(std::uint64_t point);
  // True once `point` has signalled.
  bool signalled(std::uint64_t point) const;
  // A sync file that signals with `point`; the point must have a fence.
  UniqueFd exportSyncFile(std::uint64_t point) const;
  // Makes `point` signal when `syncFile` does.
  bool importSyncFile(std::uint64_t point, int syncFile);

  // Runs `ready` on `loop` once `point` has a fence (`materialized`) or has
  // signalled. Destroying the waiter cancels it.
  class Waiter {
  public:
    ~Waiter() = default;

  private:
    friend SyncTimeline;
    Waiter() = default;
    UniqueFd event_;
    std::unique_ptr<EventLoop::Source> source_;
  };
  std::unique_ptr<Waiter> wait(EventLoop &loop, std::uint64_t point,
                               bool materialized, std::function<void()> ready);

private:
  SyncTimeline(int drmFd, std::uint32_t handle)
      : drmFd_(drmFd), handle_(handle) {}

  int drmFd_;
  std::uint32_t handle_;
};

} // namespace kwx::gfx
