#include "WaylandClient.hpp"

#include "krakenwx/wayland/seat/PointerProtocols.hpp"
#include "krakenwx/wayland/seat/Seat.hpp"
#include "krakenwx/wayland/server/protocols/Idle.hpp"

#include "ext-idle-notify-v1-client-protocol.h"
#include "idle-inhibit-unstable-v1-client-protocol.h"
#include "keyboard-shortcuts-inhibit-unstable-v1-client-protocol.h"
#include "pointer-constraints-unstable-v1-client-protocol.h"
#include "pointer-gestures-unstable-v1-client-protocol.h"
#include "relative-pointer-unstable-v1-client-protocol.h"

#include <drm_fourcc.h>

using namespace kwx;
using namespace kwx::wayland;
using kwx::test::Client;

namespace {

struct Seen {
  double dx = 0, rawDx = 0;
  std::uint32_t usecLow = 0;
  std::uint32_t swipeFingers = 0;
  double swipeDx = 0;
  double pinchScale = 0;
  int holdCancelled = -1;
  int gestureEnds = 0;
  int locked = 0, unlocked = 0;
  int inhibitActive = 0;
  int idled = 0, resumed = 0;
};

Seen *seen(void *data) { return static_cast<Seen *>(data); }

const zwp_relative_pointer_v1_listener kRelative = {
    .relative_motion =
        [](void *data, zwp_relative_pointer_v1 *, std::uint32_t,
           std::uint32_t low, wl_fixed_t dx, wl_fixed_t, wl_fixed_t rawDx,
           wl_fixed_t) {
          seen(data)->usecLow = low;
          seen(data)->dx = wl_fixed_to_double(dx);
          seen(data)->rawDx = wl_fixed_to_double(rawDx);
        },
};
const zwp_pointer_gesture_swipe_v1_listener kSwipe = {
    .begin = [](void *data, zwp_pointer_gesture_swipe_v1 *, std::uint32_t,
                std::uint32_t, wl_surface *,
                std::uint32_t fingers) { seen(data)->swipeFingers = fingers; },
    .update = [](void *data, zwp_pointer_gesture_swipe_v1 *, std::uint32_t,
                 wl_fixed_t dx,
                 wl_fixed_t) { seen(data)->swipeDx = wl_fixed_to_double(dx); },
    .end = [](void *data, zwp_pointer_gesture_swipe_v1 *, std::uint32_t,
              std::uint32_t, std::int32_t) { ++seen(data)->gestureEnds; },
};
const zwp_pointer_gesture_pinch_v1_listener kPinch = {
    .begin = [](void *, zwp_pointer_gesture_pinch_v1 *, std::uint32_t,
                std::uint32_t, wl_surface *, std::uint32_t) {},
    .update =
        [](void *data, zwp_pointer_gesture_pinch_v1 *, std::uint32_t,
           wl_fixed_t, wl_fixed_t, wl_fixed_t scale,
           wl_fixed_t) { seen(data)->pinchScale = wl_fixed_to_double(scale); },
    .end = [](void *data, zwp_pointer_gesture_pinch_v1 *, std::uint32_t,
              std::uint32_t, std::int32_t) { ++seen(data)->gestureEnds; },
};
const zwp_pointer_gesture_hold_v1_listener kHold = {
    .begin = [](void *, zwp_pointer_gesture_hold_v1 *, std::uint32_t,
                std::uint32_t, wl_surface *, std::uint32_t) {},
    .end =
        [](void *data, zwp_pointer_gesture_hold_v1 *, std::uint32_t,
           std::uint32_t, std::int32_t cancelled) {
          seen(data)->holdCancelled = cancelled;
          ++seen(data)->gestureEnds;
        },
};
const zwp_locked_pointer_v1_listener kLocked = {
    .locked = [](void *data, zwp_locked_pointer_v1 *) { ++seen(data)->locked; },
    .unlocked = [](void *data,
                   zwp_locked_pointer_v1 *) { ++seen(data)->unlocked; },
};
const zwp_keyboard_shortcuts_inhibitor_v1_listener kInhibitor = {
    .active =
        [](void *data, zwp_keyboard_shortcuts_inhibitor_v1 *) {
          ++seen(data)->inhibitActive;
        },
    .inactive = [](void *, zwp_keyboard_shortcuts_inhibitor_v1 *) {},
};
const ext_idle_notification_v1_listener kIdle = {
    .idled = [](void *data,
                ext_idle_notification_v1 *) { ++seen(data)->idled; },
    .resumed = [](void *data,
                  ext_idle_notification_v1 *) { ++seen(data)->resumed; },
};

} // namespace

int main() {
  auto loop = EventLoop::create();
  auto display = Display::create(*loop);
  auto compositor = Compositor::create(*display, {DRM_FORMAT_ARGB8888});
  auto seat = Seat::create(*display, "seat0");
  auto relative = RelativePointerManager::create(*display);
  auto gestures = PointerGestures::create(*display);
  auto constraints = PointerConstraints::create(*display);
  auto shortcuts = ShortcutsInhibitManager::create(*display);
  auto idle = IdleNotifier::create(*display);
  auto idleInhibit = IdleInhibitManager::create(*display);
  KWX_CHECK(compositor && seat && relative && gestures && constraints &&
            shortcuts && idle && idleInhibit);
  seat->setCapabilities(Seat::Pointer);
  const auto socket = display->addSocket();

  std::vector<Surface *> surfaces;
  auto added = compositor->newSurface.connect(
      [&](Surface &surface) { surfaces.push_back(&surface); });
  int constraintCommits = 0;
  Signal<>::Connection constraintCommitted;
  auto newConstraint =
      constraints->newConstraint.connect([&](PointerConstraint &c) {
        constraintCommitted = c.committed.connect([&] { ++constraintCommits; });
      });

  test::Steps steps;
  Seen s;
  std::thread clientThread([&] {
    Client client(socket);
    auto *wlSeat = client.bind<wl_seat>(wl_seat_interface, 9);
    auto *relativeManager = client.bind<zwp_relative_pointer_manager_v1>(
        zwp_relative_pointer_manager_v1_interface, 1);
    auto *gestureManager = client.bind<zwp_pointer_gestures_v1>(
        zwp_pointer_gestures_v1_interface, 3);
    auto *constraintManager = client.bind<zwp_pointer_constraints_v1>(
        zwp_pointer_constraints_v1_interface, 1);
    auto *shortcutManager =
        client.bind<zwp_keyboard_shortcuts_inhibit_manager_v1>(
            zwp_keyboard_shortcuts_inhibit_manager_v1_interface, 1);
    auto *notifier =
        client.bind<ext_idle_notifier_v1>(ext_idle_notifier_v1_interface, 1);
    auto *inhibitManager = client.bind<zwp_idle_inhibit_manager_v1>(
        zwp_idle_inhibit_manager_v1_interface, 1);
    wl_pointer *pointer = client.keep(wl_seat_get_pointer(wlSeat));
    wl_surface *surface =
        client.keep(wl_compositor_create_surface(client.compositor));

    zwp_relative_pointer_v1_add_listener(
        client.keep(zwp_relative_pointer_manager_v1_get_relative_pointer(
            relativeManager, pointer)),
        &kRelative, &s);
    zwp_pointer_gesture_swipe_v1_add_listener(
        client.keep(
            zwp_pointer_gestures_v1_get_swipe_gesture(gestureManager, pointer)),
        &kSwipe, &s);
    zwp_pointer_gesture_pinch_v1_add_listener(
        client.keep(
            zwp_pointer_gestures_v1_get_pinch_gesture(gestureManager, pointer)),
        &kPinch, &s);
    zwp_pointer_gesture_hold_v1_add_listener(
        client.keep(
            zwp_pointer_gestures_v1_get_hold_gesture(gestureManager, pointer)),
        &kHold, &s);
    auto *lock = client.keep(zwp_pointer_constraints_v1_lock_pointer(
        constraintManager, surface, pointer, nullptr,
        ZWP_POINTER_CONSTRAINTS_V1_LIFETIME_PERSISTENT));
    zwp_locked_pointer_v1_add_listener(lock, &kLocked, &s);
    zwp_keyboard_shortcuts_inhibitor_v1_add_listener(
        client.keep(zwp_keyboard_shortcuts_inhibit_manager_v1_inhibit_shortcuts(
            shortcutManager, surface, wlSeat)),
        &kInhibitor, &s);
    ext_idle_notification_v1_add_listener(
        client.keep(
            ext_idle_notifier_v1_get_idle_notification(notifier, 30, wlSeat)),
        &kIdle, &s);
    client.keep(
        zwp_idle_inhibit_manager_v1_create_inhibitor(inhibitManager, surface));
    client.roundtrip();
    steps.reached(1);

    client.roundtrip();
    KWX_CHECK(s.dx == 1 && s.rawDx == 3 && s.usecLow == 5000007);
    KWX_CHECK(s.swipeFingers == 3 && s.swipeDx == 2 && s.pinchScale == 1.5);
    KWX_CHECK(s.holdCancelled == 1 && s.gestureEnds == 3);
    KWX_CHECK(s.locked == 1 && s.inhibitActive == 1);
    zwp_locked_pointer_v1_set_cursor_position_hint(lock, wl_fixed_from_int(5),
                                                   wl_fixed_from_int(6));
    wl_surface_commit(surface);
    for (int i = 0; i < 100 && !s.idled; ++i) {
      client.roundtrip();
      usleep(5000);
    }
    KWX_CHECK(s.idled == 1);
    steps.reached(2);

    client.roundtrip();
    KWX_CHECK(s.unlocked == 1 && s.resumed == 1);
    steps.reached(3);

    client.roundtrip();
    client.disconnect();
    steps.finished = true;
  });

  steps.serve(*loop, [&](int step) {
    switch (step) {
    case 1: {
      KWX_CHECK(surfaces.size() == 1);
      Surface &surface = *surfaces[0];
      seat->setPointerFocus(&surface, 1, 1);
      relative->sendMotion(*seat, 5000007, 1, 2, 3, 4);
      using Kind = PointerGestures::Kind;
      gestures->begin(*seat, Kind::Swipe, 1, 3);
      gestures->update(*seat, Kind::Swipe, 2, 2, 0);
      gestures->end(*seat, Kind::Swipe, 3, false);
      gestures->begin(*seat, Kind::Pinch, 4, 2);
      gestures->update(*seat, Kind::Pinch, 5, 0, 0, 1.5, 10);
      gestures->end(*seat, Kind::Pinch, 6, false);
      gestures->begin(*seat, Kind::Hold, 7, 2);
      gestures->end(*seat, Kind::Hold, 8, true);
      PointerConstraint *constraint = constraints->constraint(*seat, surface);
      KWX_CHECK(constraint &&
                constraint->type() == PointerConstraint::Type::Lock &&
                !constraint->region());
      constraint->activate();
      ShortcutsInhibitor *inhibitor = shortcuts->inhibitor(*seat, surface);
      KWX_CHECK(inhibitor);
      inhibitor->activate();
      KWX_CHECK(idleInhibit->inhibitors().size() == 1 &&
                &idleInhibit->inhibitors()[0]->surface() == &surface);
      break;
    }
    case 2: {
      PointerConstraint *constraint =
          constraints->constraint(*seat, *surfaces[0]);
      KWX_CHECK(constraintCommits == 1 &&
                constraint->cursorHint() == std::pair(5.0, 6.0));
      constraint->deactivate();
      KWX_CHECK(!constraint->defunct());
      idle->activity(*seat);
      idle->setInhibited(true);
      break;
    }
    case 3:
      break;
    }
  });
  clientThread.join();
}
