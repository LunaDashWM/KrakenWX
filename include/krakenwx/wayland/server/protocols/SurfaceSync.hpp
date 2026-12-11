#pragma once

#include "krakenwx/wayland/server/Display.hpp"

#include <wayland-server-core.h>

#include <memory>

namespace kwx::wayland {

// wp_linux_drm_syncobj_manager_v1: explicit sync. A commit waits for its
// acquire point before it applies; its release point signals once the
// buffer is replaced and no consumer holds it. `drmFd` (a render node with
// syncobj timelines) outlives the manager.
class DrmSyncobjManager {
public:
  static std::unique_ptr<DrmSyncobjManager> create(Display &display, int drmFd);
  ~DrmSyncobjManager();
  DrmSyncobjManager(const DrmSyncobjManager &) = delete;
  DrmSyncobjManager &operator=(const DrmSyncobjManager &) = delete;

private:
  friend struct SyncProtocol;
  DrmSyncobjManager(Display &display, int drmFd)
      : display_(display), drmFd_(drmFd) {}

  Display &display_;
  int drmFd_;
  wl_global *global_ = nullptr;
  wl_list resources_;
};

// wp_fifo_manager_v1: a commit that waits for a barrier applies after the
// surface's next refresh (Surface::refreshed: an output showing it painted a
// frame), or after a second while no output shows it.
class FifoManager {
public:
  static std::unique_ptr<FifoManager> create(Display &display);
  ~FifoManager();
  FifoManager(const FifoManager &) = delete;
  FifoManager &operator=(const FifoManager &) = delete;

private:
  friend struct SyncProtocol;
  explicit FifoManager(Display &display) : display_(display) {}

  Display &display_;
  wl_global *global_ = nullptr;
  wl_list resources_;
};

// wp_commit_timing_manager_v1: a commit with a timestamp applies no earlier
// than that CLOCK_MONOTONIC time.
class CommitTimingManager {
public:
  static std::unique_ptr<CommitTimingManager> create(Display &display);
  ~CommitTimingManager();
  CommitTimingManager(const CommitTimingManager &) = delete;
  CommitTimingManager &operator=(const CommitTimingManager &) = delete;

private:
  friend struct SyncProtocol;
  explicit CommitTimingManager(Display &display) : display_(display) {}

  Display &display_;
  wl_global *global_ = nullptr;
  wl_list resources_;
};

} // namespace kwx::wayland
