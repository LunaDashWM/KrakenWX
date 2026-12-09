#pragma once

#include "krakenwx/core/Signal.hpp"
#include "krakenwx/wayland/server/Display.hpp"

#include <wayland-server-core.h>

#include <memory>
#include <vector>

namespace kwx::wayland {

class Seat;
class Surface;
class IdleInhibitManager;
struct IdleProtocol;

// ext_idle_notifier_v1 v2: tells clients (screen lockers, power managers)
// when a seat has had no input for their timeout. The compositor reports
// input with activity() and, while something visible inhibits idling,
// setInhibited(true): that holds every notification except input-only ones.
class IdleNotifier {
public:
  static std::unique_ptr<IdleNotifier> create(Display &display);
  ~IdleNotifier();
  IdleNotifier(const IdleNotifier &) = delete;
  IdleNotifier &operator=(const IdleNotifier &) = delete;

  void activity(Seat &seat);
  void setInhibited(bool inhibited);
  bool inhibited() const { return inhibited_; }

private:
  friend IdleProtocol;
  struct Notification;
  explicit IdleNotifier(wl_display *display);

  wl_event_loop *loop_;
  wl_global *global_ = nullptr;
  wl_list resources_;
  std::vector<Notification *> notifications_;
  bool inhibited_ = false;
};

// A surface asking that the session not idle while it is visible
// (zwp_idle_inhibitor_v1). The compositor decides whether it counts.
class IdleInhibitor {
public:
  ~IdleInhibitor();
  IdleInhibitor(const IdleInhibitor &) = delete;
  IdleInhibitor &operator=(const IdleInhibitor &) = delete;

  Surface &surface() const { return surface_; }

  Signal<> destroying;

private:
  friend IdleProtocol;
  friend class IdleInhibitManager;
  IdleInhibitor(IdleInhibitManager &owner, Surface &surface,
                wl_resource *resource);

  IdleInhibitManager *owner_;
  Surface &surface_;
  wl_resource *resource_;
  Signal<>::Connection surfaceDestroying_;
};

// zwp_idle_inhibit_manager_v1.
class IdleInhibitManager {
public:
  static std::unique_ptr<IdleInhibitManager> create(Display &display);
  ~IdleInhibitManager();
  IdleInhibitManager(const IdleInhibitManager &) = delete;
  IdleInhibitManager &operator=(const IdleInhibitManager &) = delete;

  const std::vector<IdleInhibitor *> &inhibitors() const { return inhibitors_; }

  Signal<IdleInhibitor &> newInhibitor;

private:
  friend IdleProtocol;
  friend IdleInhibitor;
  explicit IdleInhibitManager(wl_display *display);

  wl_global *global_ = nullptr;
  wl_list resources_;
  std::vector<IdleInhibitor *> inhibitors_;
};

} // namespace kwx::wayland
