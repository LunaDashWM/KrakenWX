#pragma once

#include "krakenwx/core/Geometry.hpp"
#include "krakenwx/core/Signal.hpp"
#include "krakenwx/wayland/server/Display.hpp"
#include "krakenwx/wayland/server/Surface.hpp"

#include <memory>
#include <optional>
#include <vector>

namespace kwx::wayland {

class OutputGlobal;
class SessionLock;
struct SessionLockProtocol;

// A lock screen's surface on one output.
class SessionLockSurface final : public SurfaceRole {
public:
  ~SessionLockSurface() override;
  const char *name() const override { return "ext_session_lock_surface_v1"; }

  Surface &surface() const { return surface_; }
  SessionLock &lock() const { return lock_; }
  OutputGlobal *output() const { return output_; }
  bool mapped() const { return mapped_; }
  // The output's size; the client must commit a buffer of exactly this.
  std::uint32_t configure(int width, int height);

  Signal<> mapping;
  Signal<> committed;
  Signal<> destroying;

private:
  friend SessionLockProtocol;
  SessionLockSurface(SessionLock &lock, Surface &surface, wl_resource *resource,
                     OutputGlobal *output);
  bool precommit(const SurfaceState &pending) override;
  void applied() override;

  SessionLock &lock_;
  Surface &surface_;
  wl_resource *resource_;
  OutputGlobal *output_;
  Signal<>::Connection outputDestroying_;
  std::vector<std::pair<std::uint32_t, Size>> sent_;
  std::optional<Size> acked_;
  bool mapped_ = false;
};

// One client's request to lock the session (ext_session_lock_v1). The
// compositor hides everything, then calls sendLocked() once each output
// shows a lock surface or is blank; or deny()s it. When the client goes
// without unlocking, `destroying` comes without `unlocked`: stay locked.
class SessionLock {
public:
  ~SessionLock();
  SessionLock(const SessionLock &) = delete;
  SessionLock &operator=(const SessionLock &) = delete;

  wl_client *client() const;
  bool locked() const { return locked_; }
  const std::vector<SessionLockSurface *> &surfaces() const {
    return surfaces_;
  }
  void sendLocked();
  void deny();

  Signal<SessionLockSurface &> newSurface;
  Signal<> unlocked;
  Signal<> destroying;

private:
  friend SessionLockProtocol;
  friend SessionLockSurface;
  explicit SessionLock(wl_resource *resource) : resource_(resource) {}

  wl_resource *resource_;
  std::vector<SessionLockSurface *> surfaces_;
  bool locked_ = false;
  bool denied_ = false;
};

// ext_session_lock_manager_v1.
class SessionLockManager {
public:
  static std::unique_ptr<SessionLockManager> create(Display &display);
  ~SessionLockManager();
  SessionLockManager(const SessionLockManager &) = delete;
  SessionLockManager &operator=(const SessionLockManager &) = delete;

  Signal<SessionLock &> newLock;

private:
  friend SessionLockProtocol;
  explicit SessionLockManager(wl_display *display);

  wl_global *global_ = nullptr;
  wl_list resources_;
};

} // namespace kwx::wayland
