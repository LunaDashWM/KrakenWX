#pragma once

#include "krakenwx/core/EventLoop.hpp"
#include "krakenwx/core/Signal.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

struct libinput;
struct libinput_device;
struct libinput_event;
struct udev;

namespace kwx::wayland {

class Session;
class SessionDevice;

enum class AccelProfile { Flat, Adaptive };
enum class ClickMethod { None, ButtonAreas, Clickfinger };
enum class ScrollMethod { None, TwoFinger, Edge, OnButtonDown };

// Settings for one device. An unset field takes the device's default, so a
// config can be applied again after the user clears a preference.
struct DeviceConfig {
  std::optional<bool> enabled;
  std::optional<AccelProfile> accelProfile;
  std::optional<double> accelSpeed; // -1 to 1
  std::optional<bool> naturalScroll;
  std::optional<bool> leftHanded;
  std::optional<bool> middleEmulation;
  std::optional<ScrollMethod> scrollMethod;
  std::optional<std::uint32_t> scrollButton;
  std::optional<ClickMethod> clickMethod;
  std::optional<bool> tap;
  std::optional<bool> tapDrag;
  std::optional<bool> tapDragLock;
  std::optional<bool> disableWhileTyping;
  std::optional<std::array<float, 6>> calibration;
};

class InputDevice {
public:
  enum Capability : std::uint32_t {
    Keyboard = 1 << 0,
    Pointer = 1 << 1,
    Touch = 1 << 2,
    TabletTool = 1 << 3,
    TabletPad = 1 << 4,
    Gesture = 1 << 5,
    Switch = 1 << 6,
  };
  enum Led : std::uint32_t { NumLock = 1, CapsLock = 2, ScrollLock = 4 };

  ~InputDevice();
  InputDevice(const InputDevice &) = delete;
  InputDevice &operator=(const InputDevice &) = delete;

  libinput_device *handle() const { return device_; }
  const std::string &name() const { return name_; }
  std::uint32_t capabilities() const { return capabilities_; }
  bool has(Capability capability) const {
    return (capabilities_ & capability) != 0;
  }
  // A touchpad: a pointer that can tap.
  bool touchpad() const { return touchpad_; }
  unsigned vendor() const;
  unsigned product() const;
  // The udev sysname, e.g. "event4".
  std::string sysname() const;
  // Physical size in mm; 0 when unknown.
  double width() const;
  double height() const;

  void configure(const DeviceConfig &config);
  void setLeds(std::uint32_t leds);

  // Free for the compositor (its own device record).
  void *data = nullptr;

private:
  friend class Input;
  explicit InputDevice(libinput_device *device);

  libinput_device *device_;
  std::string name_;
  std::uint32_t capabilities_ = 0;
  bool touchpad_ = false;
};

// Times are in microseconds (CLOCK_MONOTONIC); `ms` gives the wl time.
struct InputEvent {
  InputDevice &device;
  std::uint64_t usec;
  std::uint32_t ms() const { return static_cast<std::uint32_t>(usec / 1000); }
};

struct KeyEvent : InputEvent {
  std::uint32_t key;
  bool pressed;
};
struct PointerMotionEvent : InputEvent {
  double dx, dy;
  double unacceleratedDx, unacceleratedDy;
};
// Absolute position, 0 to 1 across the device (or its mapped area).
struct PointerAbsoluteEvent : InputEvent {
  double x, y;
};
struct PointerButtonEvent : InputEvent {
  std::uint32_t button;
  bool pressed;
};
enum class ScrollSource { Wheel, Finger, Continuous };
struct PointerScrollEvent : InputEvent {
  ScrollSource source;
  bool vertical;
  double value;    // in pointer-motion units
  double value120; // wheel steps in 120ths, 0 otherwise
  // A finger or continuous scroll on this axis ended (value is 0).
  bool stop;
};
struct TouchEvent : InputEvent {
  std::int32_t id;
  double x, y; // 0 to 1 (down and motion only)
};
enum class GestureKind { Swipe, Pinch, Hold };
struct GestureEvent : InputEvent {
  GestureKind kind;
  int fingers;
  double dx = 0, dy = 0;          // update
  double scale = 1, rotation = 0; // pinch update; rotation in degrees
  bool cancelled = false;         // end
};
enum class SwitchKind { Lid, TabletMode };
struct SwitchEvent : InputEvent {
  SwitchKind kind;
  bool on;
};
struct TabletToolEvent : InputEvent {
  enum class Kind { Proximity, Tip, Axis, Button } kind;
  std::uint64_t serial; // the physical tool
  std::uint32_t toolType;
  double x, y; // 0 to 1
  double pressure, distance, tiltX, tiltY, rotation, slider, wheel;
  bool in; // in proximity / tip down / button pressed
  std::uint32_t button;
};
struct TabletPadEvent : InputEvent {
  enum class Kind { Button, Ring, Strip } kind;
  std::uint32_t number; // button, ring or strip
  bool pressed;
  double position; // ring degrees or strip 0 to 1; -1 when lifted
  bool finger;
};

// libinput on a udev seat: devices come and go, events are translated and
// emitted. Suspends with the session. Nothing is opened before start(), so
// the compositor can connect first and see every device arrive.
class Input {
public:
  // How devices are opened: through the session, or anything else (tests).
  struct Access {
    std::function<int(const char *path, int flags)> open;
    std::function<void(int fd)> close;
  };

  static std::unique_ptr<Input> create(EventLoop &loop, Session &session);
  static std::unique_ptr<Input> create(EventLoop &loop, udev *udev,
                                       const std::string &seat, Access access);
  ~Input();
  Input(const Input &) = delete;
  Input &operator=(const Input &) = delete;

  bool start();

  const std::vector<std::unique_ptr<InputDevice>> &devices() const {
    return devices_;
  }
  void suspend();
  void resume();

  Signal<InputDevice &> deviceAdded;
  Signal<InputDevice &> deviceRemoved;

  Signal<const KeyEvent &> key;
  Signal<const PointerMotionEvent &> pointerMotion;
  Signal<const PointerAbsoluteEvent &> pointerAbsolute;
  Signal<const PointerButtonEvent &> pointerButton;
  Signal<const PointerScrollEvent &> pointerScroll;
  // The end of one hardware frame of pointer events.
  Signal<InputDevice &> pointerFrame;
  Signal<const TouchEvent &> touchDown;
  Signal<const TouchEvent &> touchMotion;
  Signal<const TouchEvent &> touchUp;
  Signal<const TouchEvent &> touchCancel;
  Signal<InputDevice &> touchFrame;
  Signal<const GestureEvent &> gestureBegin;
  Signal<const GestureEvent &> gestureUpdate;
  Signal<const GestureEvent &> gestureEnd;
  Signal<const SwitchEvent &> switchToggled;
  Signal<const TabletToolEvent &> tabletTool;
  Signal<const TabletPadEvent &> tabletPad;

private:
  struct Interface;
  Input(EventLoop &loop, std::string seat);
  void dispatch();
  void handle(libinput_event *event);
  void scroll(libinput_event *event, ScrollSource source);

  EventLoop &loop_;
  std::string seat_;
  Access access_;
  libinput *context_ = nullptr;
  std::unique_ptr<EventLoop::Source> source_;
  std::vector<std::unique_ptr<InputDevice>> devices_;
  std::unordered_map<int, std::unique_ptr<SessionDevice>> sessionDevices_;
  Signal<bool>::Connection activeChanged_;
};

} // namespace kwx::wayland
