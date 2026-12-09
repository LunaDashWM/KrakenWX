#pragma once

#include "krakenwx/core/Region.hpp"
#include "krakenwx/core/Signal.hpp"
#include "krakenwx/wayland/server/Display.hpp"

#include <wayland-server-core.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>

namespace kwx::wayland {

class Seat;
class SeatResources;
class Surface;

// zwp_relative_pointer_manager_v1: raw motion for games and 3D tools, sent
// to the seat's pointer focus.
class RelativePointerManager {
public:
  static std::unique_ptr<RelativePointerManager> create(Display &display);
  ~RelativePointerManager();
  RelativePointerManager(const RelativePointerManager &) = delete;
  RelativePointerManager &operator=(const RelativePointerManager &) = delete;

  void sendMotion(Seat &seat, std::uint64_t usec, double dx, double dy,
                  double unacceleratedDx, double unacceleratedDy);

private:
  struct Protocol;
  explicit RelativePointerManager(wl_display *display);

  wl_global *global_ = nullptr;
  wl_list resources_;
  std::unique_ptr<SeatResources> seats_;
};

// zwp_pointer_gestures_v1 v3. A gesture goes to the pointer focus it began
// on until it ends.
class PointerGestures {
public:
  enum class Kind { Swipe, Pinch, Hold };

  static std::unique_ptr<PointerGestures> create(Display &display);
  ~PointerGestures();
  PointerGestures(const PointerGestures &) = delete;
  PointerGestures &operator=(const PointerGestures &) = delete;

  void begin(Seat &seat, Kind kind, std::uint32_t timeMs, int fingers);
  // Swipe and pinch; scale and rotation (degrees) for pinch.
  void update(Seat &seat, Kind kind, std::uint32_t timeMs, double dx, double dy,
              double scale = 1, double rotation = 0);
  void end(Seat &seat, Kind kind, std::uint32_t timeMs, bool cancelled);

private:
  struct Protocol;
  struct Active;
  explicit PointerGestures(wl_display *display);
  SeatResources &resources(Kind kind) { return *seats_[int(kind)]; }

  wl_display *display_;
  wl_global *global_ = nullptr;
  wl_list resources_;
  std::unique_ptr<SeatResources> seats_[3];
  std::unordered_map<Seat *, std::unique_ptr<Active>> active_;
};

class PointerConstraints;
class ShortcutsInhibitManager;

// A lock (the pointer stays put) or confinement (it stays inside a region)
// a client asked for on one of its surfaces. The compositor activates it
// when the pointer is in the surface and the region.
class PointerConstraint {
public:
  enum class Type { Lock, Confine };

  ~PointerConstraint();
  PointerConstraint(const PointerConstraint &) = delete;
  PointerConstraint &operator=(const PointerConstraint &) = delete;

  Type type() const { return type_; }
  Surface &surface() const { return surface_; }
  Seat &seat() const { return seat_; }
  // Surface-local; nullopt: the whole input region.
  const std::optional<Region> &region() const { return region_; }
  // Where a lock wants the cursor shown when it ends, surface-local.
  std::optional<std::pair<double, double>> cursorHint() const {
    return cursorHint_;
  }
  bool active() const { return active_; }
  // A one-shot constraint never activates again after deactivating.
  bool defunct() const { return defunct_; }
  void activate();
  void deactivate();

  // Region or hint changed with a surface commit.
  Signal<> committed;
  Signal<> destroying;

private:
  friend PointerConstraints;
  PointerConstraint(PointerConstraints &owner, Type type, Surface &surface,
                    Seat &seat, wl_resource *resource, bool persistent);

  PointerConstraints *owner_;
  Type type_;
  Surface &surface_;
  Seat &seat_;
  wl_resource *resource_;
  bool persistent_;
  std::optional<Region> region_;
  std::optional<Region> pendingRegion_;
  bool regionPending_ = false;
  std::optional<std::pair<double, double>> cursorHint_;
  std::optional<std::pair<double, double>> pendingHint_;
  bool active_ = false;
  bool defunct_ = false;
  Signal<>::Connection surfaceCommitted_;
  Signal<>::Connection surfaceDestroying_;
  Signal<>::Connection seatDestroying_;
};

// zwp_pointer_constraints_v1.
class PointerConstraints {
public:
  static std::unique_ptr<PointerConstraints> create(Display &display);
  ~PointerConstraints();
  PointerConstraints(const PointerConstraints &) = delete;
  PointerConstraints &operator=(const PointerConstraints &) = delete;

  PointerConstraint *constraint(Seat &seat, Surface &surface) const;

  Signal<PointerConstraint &> newConstraint;

private:
  struct Protocol;
  friend PointerConstraint;
  explicit PointerConstraints(wl_display *display);

  wl_global *global_ = nullptr;
  wl_list resources_;
  std::vector<PointerConstraint *> constraints_;
};

// A surface asking that compositor shortcuts go to it instead
// (zwp_keyboard_shortcuts_inhibitor_v1); the compositor decides.
class ShortcutsInhibitor {
public:
  ~ShortcutsInhibitor();
  ShortcutsInhibitor(const ShortcutsInhibitor &) = delete;
  ShortcutsInhibitor &operator=(const ShortcutsInhibitor &) = delete;

  Surface &surface() const { return surface_; }
  Seat &seat() const { return seat_; }
  bool active() const { return active_; }
  void activate();
  void deactivate();

  Signal<> destroying;

private:
  friend class ShortcutsInhibitManager;
  ShortcutsInhibitor(ShortcutsInhibitManager &owner, Surface &surface,
                     Seat &seat, wl_resource *resource);

  ShortcutsInhibitManager *owner_;
  Surface &surface_;
  Seat &seat_;
  wl_resource *resource_;
  bool active_ = false;
  Signal<>::Connection surfaceDestroying_;
  Signal<>::Connection seatDestroying_;
};

// zwp_keyboard_shortcuts_inhibit_manager_v1.
class ShortcutsInhibitManager {
public:
  static std::unique_ptr<ShortcutsInhibitManager> create(Display &display);
  ~ShortcutsInhibitManager();
  ShortcutsInhibitManager(const ShortcutsInhibitManager &) = delete;
  ShortcutsInhibitManager &operator=(const ShortcutsInhibitManager &) = delete;

  ShortcutsInhibitor *inhibitor(Seat &seat, Surface &surface) const;

  Signal<ShortcutsInhibitor &> newInhibitor;

private:
  struct Protocol;
  friend ShortcutsInhibitor;
  explicit ShortcutsInhibitManager(wl_display *display);

  wl_global *global_ = nullptr;
  wl_list resources_;
  std::vector<ShortcutsInhibitor *> inhibitors_;
};

} // namespace kwx::wayland
