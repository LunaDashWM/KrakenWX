#include "krakenwx/wayland/input/Input.hpp"

#include "krakenwx/core/Log.hpp"
#include "krakenwx/wayland/session/Session.hpp"

#include <libinput.h>

#include <algorithm>
#include <cerrno>
#include <cstring>

namespace kwx::wayland {

static_assert(unsigned(InputDevice::NumLock) == LIBINPUT_LED_NUM_LOCK &&
              unsigned(InputDevice::CapsLock) == LIBINPUT_LED_CAPS_LOCK &&
              unsigned(InputDevice::ScrollLock) == LIBINPUT_LED_SCROLL_LOCK);

namespace {

constexpr std::pair<libinput_device_capability, InputDevice::Capability>
    kCapabilities[] = {
        {LIBINPUT_DEVICE_CAP_KEYBOARD, InputDevice::Keyboard},
        {LIBINPUT_DEVICE_CAP_POINTER, InputDevice::Pointer},
        {LIBINPUT_DEVICE_CAP_TOUCH, InputDevice::Touch},
        {LIBINPUT_DEVICE_CAP_TABLET_TOOL, InputDevice::TabletTool},
        {LIBINPUT_DEVICE_CAP_TABLET_PAD, InputDevice::TabletPad},
        {LIBINPUT_DEVICE_CAP_GESTURE, InputDevice::Gesture},
        {LIBINPUT_DEVICE_CAP_SWITCH, InputDevice::Switch},
};

template <typename T> T pick(const std::optional<T> &value, T fallback) {
  return value ? *value : fallback;
}

} // namespace

InputDevice::InputDevice(libinput_device *device)
    : device_(libinput_device_ref(device)),
      name_(libinput_device_get_name(device)),
      touchpad_(libinput_device_config_tap_get_finger_count(device) > 0) {
  for (const auto &[cap, bit] : kCapabilities)
    if (libinput_device_has_capability(device, cap))
      capabilities_ |= bit;
}

InputDevice::~InputDevice() { libinput_device_unref(device_); }

unsigned InputDevice::vendor() const {
  return libinput_device_get_id_vendor(device_);
}
unsigned InputDevice::product() const {
  return libinput_device_get_id_product(device_);
}
std::string InputDevice::sysname() const {
  return libinput_device_get_sysname(device_);
}
double InputDevice::width() const {
  double w = 0, h = 0;
  return libinput_device_get_size(device_, &w, &h) == 0 ? w : 0;
}
double InputDevice::height() const {
  double w = 0, h = 0;
  return libinput_device_get_size(device_, &w, &h) == 0 ? h : 0;
}

void InputDevice::setLeds(std::uint32_t leds) {
  libinput_device_led_update(device_, static_cast<libinput_led>(leds));
}

void InputDevice::configure(const DeviceConfig &c) {
  libinput_device *d = device_;
  if (libinput_device_config_send_events_get_modes(d) &
      LIBINPUT_CONFIG_SEND_EVENTS_DISABLED) {
    std::uint32_t mode = libinput_device_config_send_events_get_default_mode(d);
    if (c.enabled)
      mode = *c.enabled ? LIBINPUT_CONFIG_SEND_EVENTS_ENABLED
                        : LIBINPUT_CONFIG_SEND_EVENTS_DISABLED;
    libinput_device_config_send_events_set_mode(d, mode);
  }

  if (libinput_device_config_accel_is_available(d)) {
    auto profile = libinput_device_config_accel_get_default_profile(d);
    if (c.accelProfile)
      profile = *c.accelProfile == AccelProfile::Flat
                    ? LIBINPUT_CONFIG_ACCEL_PROFILE_FLAT
                    : LIBINPUT_CONFIG_ACCEL_PROFILE_ADAPTIVE;
    if (libinput_device_config_accel_get_profiles(d) & profile)
      libinput_device_config_accel_set_profile(d, profile);
    libinput_device_config_accel_set_speed(
        d, std::clamp(pick(c.accelSpeed,
                           libinput_device_config_accel_get_default_speed(d)),
                      -1.0, 1.0));
  }

  if (libinput_device_config_scroll_has_natural_scroll(d))
    libinput_device_config_scroll_set_natural_scroll_enabled(
        d,
        pick(c.naturalScroll,
             libinput_device_config_scroll_get_default_natural_scroll_enabled(
                 d) != 0));
  if (libinput_device_config_left_handed_is_available(d))
    libinput_device_config_left_handed_set(
        d, pick(c.leftHanded,
                libinput_device_config_left_handed_get_default(d) != 0));
  if (libinput_device_config_middle_emulation_is_available(d))
    libinput_device_config_middle_emulation_set_enabled(
        d,
        c.middleEmulation
            ? (*c.middleEmulation ? LIBINPUT_CONFIG_MIDDLE_EMULATION_ENABLED
                                  : LIBINPUT_CONFIG_MIDDLE_EMULATION_DISABLED)
            : libinput_device_config_middle_emulation_get_default_enabled(d));

  if (const std::uint32_t methods =
          libinput_device_config_scroll_get_methods(d);
      methods != LIBINPUT_CONFIG_SCROLL_NO_SCROLL) {
    auto method = libinput_device_config_scroll_get_default_method(d);
    if (c.scrollMethod) {
      constexpr libinput_config_scroll_method kMethods[] = {
          LIBINPUT_CONFIG_SCROLL_NO_SCROLL, LIBINPUT_CONFIG_SCROLL_2FG,
          LIBINPUT_CONFIG_SCROLL_EDGE, LIBINPUT_CONFIG_SCROLL_ON_BUTTON_DOWN};
      const auto wanted = kMethods[static_cast<int>(*c.scrollMethod)];
      if (wanted == LIBINPUT_CONFIG_SCROLL_NO_SCROLL || (methods & wanted))
        method = wanted;
    }
    libinput_device_config_scroll_set_method(d, method);
    if (methods & LIBINPUT_CONFIG_SCROLL_ON_BUTTON_DOWN)
      libinput_device_config_scroll_set_button(
          d, pick(c.scrollButton,
                  libinput_device_config_scroll_get_default_button(d)));
  }

  if (const std::uint32_t methods = libinput_device_config_click_get_methods(d);
      methods != LIBINPUT_CONFIG_CLICK_METHOD_NONE) {
    auto method = libinput_device_config_click_get_default_method(d);
    if (c.clickMethod) {
      constexpr libinput_config_click_method kMethods[] = {
          LIBINPUT_CONFIG_CLICK_METHOD_NONE,
          LIBINPUT_CONFIG_CLICK_METHOD_BUTTON_AREAS,
          LIBINPUT_CONFIG_CLICK_METHOD_CLICKFINGER};
      const auto wanted = kMethods[static_cast<int>(*c.clickMethod)];
      if (wanted == LIBINPUT_CONFIG_CLICK_METHOD_NONE || (methods & wanted))
        method = wanted;
    }
    libinput_device_config_click_set_method(d, method);
  }

  if (touchpad_) {
    libinput_device_config_tap_set_enabled(
        d, c.tap ? (*c.tap ? LIBINPUT_CONFIG_TAP_ENABLED
                           : LIBINPUT_CONFIG_TAP_DISABLED)
                 : libinput_device_config_tap_get_default_enabled(d));
    libinput_device_config_tap_set_drag_enabled(
        d, c.tapDrag ? (*c.tapDrag ? LIBINPUT_CONFIG_DRAG_ENABLED
                                   : LIBINPUT_CONFIG_DRAG_DISABLED)
                     : libinput_device_config_tap_get_default_drag_enabled(d));
    libinput_device_config_tap_set_drag_lock_enabled(
        d, c.tapDragLock
               ? (*c.tapDragLock ? LIBINPUT_CONFIG_DRAG_LOCK_ENABLED_TIMEOUT
                                 : LIBINPUT_CONFIG_DRAG_LOCK_DISABLED)
               : libinput_device_config_tap_get_default_drag_lock_enabled(d));
  }
  if (libinput_device_config_dwt_is_available(d))
    libinput_device_config_dwt_set_enabled(
        d, c.disableWhileTyping
               ? (*c.disableWhileTyping ? LIBINPUT_CONFIG_DWT_ENABLED
                                        : LIBINPUT_CONFIG_DWT_DISABLED)
               : libinput_device_config_dwt_get_default_enabled(d));

  if (libinput_device_config_calibration_has_matrix(d)) {
    float matrix[6];
    if (c.calibration)
      std::copy(c.calibration->begin(), c.calibration->end(), matrix);
    else
      libinput_device_config_calibration_get_default_matrix(d, matrix);
    libinput_device_config_calibration_set_matrix(d, matrix);
  }
}

struct Input::Interface {
  static int open(const char *path, int flags, void *data) {
    const int fd = static_cast<Input *>(data)->access_.open(path, flags);
    return fd >= 0 ? fd : -errno;
  }
  static void close(int fd, void *data) {
    static_cast<Input *>(data)->access_.close(fd);
  }
  static constexpr libinput_interface kInterface = {open, close};
};

Input::Input(EventLoop &loop, std::string seat)
    : loop_(loop), seat_(std::move(seat)) {}

std::unique_ptr<Input> Input::create(EventLoop &loop, udev *udev,
                                     const std::string &seat, Access access) {
  std::unique_ptr<Input> input(new Input(loop, seat));
  input->access_ = std::move(access);
  input->context_ =
      libinput_udev_create_context(&Interface::kInterface, input.get(), udev);
  if (!input->context_) {
    logWarning("input: cannot create a libinput context");
    return nullptr;
  }
  return input;
}

std::unique_ptr<Input> Input::create(EventLoop &loop, Session &session) {
  auto input = create(loop, session.udevContext(), session.seat(), {});
  if (!input)
    return nullptr;
  Input *raw = input.get();
  raw->access_.open = [raw, &session](const char *path, int) {
    auto device = session.open(path);
    if (!device) {
      errno = EACCES;
      return -1;
    }
    const int fd = device->fd();
    raw->sessionDevices_[fd] = std::move(device);
    return fd;
  };
  raw->access_.close = [raw](int fd) { raw->sessionDevices_.erase(fd); };
  raw->activeChanged_ = session.activeChanged.connect(
      [raw](bool active) { active ? raw->resume() : raw->suspend(); });
  return input;
}

Input::~Input() {
  source_.reset();
  devices_.clear();
  if (context_)
    libinput_unref(context_);
}

bool Input::start() {
  if (source_)
    return true;
  if (libinput_udev_assign_seat(context_, seat_.c_str()) != 0) {
    logWarning("input: cannot assign seat %s", seat_.c_str());
    return false;
  }
  source_ = loop_.watch(libinput_get_fd(context_), EventLoop::Readable,
                        [this](std::uint32_t) { dispatch(); });
  dispatch();
  return true;
}

void Input::suspend() { libinput_suspend(context_); }

void Input::resume() {
  libinput_resume(context_);
  dispatch();
}

void Input::dispatch() {
  if (libinput_dispatch(context_) != 0) {
    logWarning("input: dispatch failed");
    return;
  }
  while (libinput_event *event = libinput_get_event(context_)) {
    handle(event);
    libinput_event_destroy(event);
  }
}

void Input::scroll(libinput_event *event, ScrollSource source) {
  auto *p = libinput_event_get_pointer_event(event);
  auto &device = *static_cast<InputDevice *>(
      libinput_device_get_user_data(libinput_event_get_device(event)));
  const std::uint64_t usec = libinput_event_pointer_get_time_usec(p);
  for (const auto axis : {LIBINPUT_POINTER_AXIS_SCROLL_VERTICAL,
                          LIBINPUT_POINTER_AXIS_SCROLL_HORIZONTAL}) {
    if (!libinput_event_pointer_has_axis(p, axis))
      continue;
    const double value = libinput_event_pointer_get_scroll_value(p, axis);
    pointerScroll.emit(
        {{device, usec},
         source,
         axis == LIBINPUT_POINTER_AXIS_SCROLL_VERTICAL,
         value,
         source == ScrollSource::Wheel
             ? libinput_event_pointer_get_scroll_value_v120(p, axis)
             : 0.0,
         source != ScrollSource::Wheel && value == 0});
  }
  pointerFrame.emit(device);
}

void Input::handle(libinput_event *event) {
  libinput_device *handle = libinput_event_get_device(event);
  const auto type = libinput_event_get_type(event);
  if (type == LIBINPUT_EVENT_DEVICE_ADDED) {
    auto device = std::unique_ptr<InputDevice>(new InputDevice(handle));
    libinput_device_set_user_data(handle, device.get());
    devices_.push_back(std::move(device));
    const InputDevice &added = *devices_.back();
    logInfo("input: %s: %s%s%s%s", added.sysname().c_str(),
            added.name().c_str(),
            added.has(InputDevice::Keyboard) ? ", keyboard" : "",
            added.has(InputDevice::Pointer) ? ", pointer" : "",
            added.has(InputDevice::Touch) ? ", touch" : "");
    deviceAdded.emit(*devices_.back());
    return;
  }
  auto *device =
      static_cast<InputDevice *>(libinput_device_get_user_data(handle));
  if (!device)
    return;
  if (type == LIBINPUT_EVENT_DEVICE_REMOVED) {
    deviceRemoved.emit(*device);
    libinput_device_set_user_data(handle, nullptr);
    std::erase_if(devices_, [&](const auto &d) { return d.get() == device; });
    return;
  }

  switch (type) {
  case LIBINPUT_EVENT_KEYBOARD_KEY: {
    auto *k = libinput_event_get_keyboard_event(event);
    const bool pressed =
        libinput_event_keyboard_get_key_state(k) == LIBINPUT_KEY_STATE_PRESSED;
    // Only the first press and the last release across keyboards count.
    if (libinput_event_keyboard_get_seat_key_count(k) != (pressed ? 1u : 0u))
      return;
    key.emit({{*device, libinput_event_keyboard_get_time_usec(k)},
              libinput_event_keyboard_get_key(k),
              pressed});
    return;
  }
  case LIBINPUT_EVENT_POINTER_MOTION: {
    auto *p = libinput_event_get_pointer_event(event);
    pointerMotion.emit({{*device, libinput_event_pointer_get_time_usec(p)},
                        libinput_event_pointer_get_dx(p),
                        libinput_event_pointer_get_dy(p),
                        libinput_event_pointer_get_dx_unaccelerated(p),
                        libinput_event_pointer_get_dy_unaccelerated(p)});
    pointerFrame.emit(*device);
    return;
  }
  case LIBINPUT_EVENT_POINTER_MOTION_ABSOLUTE: {
    auto *p = libinput_event_get_pointer_event(event);
    pointerAbsolute.emit(
        {{*device, libinput_event_pointer_get_time_usec(p)},
         libinput_event_pointer_get_absolute_x_transformed(p, 1),
         libinput_event_pointer_get_absolute_y_transformed(p, 1)});
    pointerFrame.emit(*device);
    return;
  }
  case LIBINPUT_EVENT_POINTER_BUTTON: {
    auto *p = libinput_event_get_pointer_event(event);
    const bool pressed = libinput_event_pointer_get_button_state(p) ==
                         LIBINPUT_BUTTON_STATE_PRESSED;
    if (libinput_event_pointer_get_seat_button_count(p) != (pressed ? 1u : 0u))
      return;
    pointerButton.emit({{*device, libinput_event_pointer_get_time_usec(p)},
                        libinput_event_pointer_get_button(p),
                        pressed});
    pointerFrame.emit(*device);
    return;
  }
  case LIBINPUT_EVENT_POINTER_SCROLL_WHEEL:
    return scroll(event, ScrollSource::Wheel);
  case LIBINPUT_EVENT_POINTER_SCROLL_FINGER:
    return scroll(event, ScrollSource::Finger);
  case LIBINPUT_EVENT_POINTER_SCROLL_CONTINUOUS:
    return scroll(event, ScrollSource::Continuous);

  case LIBINPUT_EVENT_TOUCH_DOWN:
  case LIBINPUT_EVENT_TOUCH_MOTION:
  case LIBINPUT_EVENT_TOUCH_UP:
  case LIBINPUT_EVENT_TOUCH_CANCEL: {
    auto *t = libinput_event_get_touch_event(event);
    TouchEvent e{{*device, libinput_event_touch_get_time_usec(t)},
                 libinput_event_touch_get_seat_slot(t),
                 0,
                 0};
    if (type == LIBINPUT_EVENT_TOUCH_DOWN ||
        type == LIBINPUT_EVENT_TOUCH_MOTION) {
      e.x = libinput_event_touch_get_x_transformed(t, 1);
      e.y = libinput_event_touch_get_y_transformed(t, 1);
    }
    (type == LIBINPUT_EVENT_TOUCH_DOWN     ? touchDown
     : type == LIBINPUT_EVENT_TOUCH_MOTION ? touchMotion
     : type == LIBINPUT_EVENT_TOUCH_UP     ? touchUp
                                           : touchCancel)
        .emit(e);
    return;
  }
  case LIBINPUT_EVENT_TOUCH_FRAME:
    touchFrame.emit(*device);
    return;

  case LIBINPUT_EVENT_GESTURE_SWIPE_BEGIN:
  case LIBINPUT_EVENT_GESTURE_SWIPE_UPDATE:
  case LIBINPUT_EVENT_GESTURE_SWIPE_END:
  case LIBINPUT_EVENT_GESTURE_PINCH_BEGIN:
  case LIBINPUT_EVENT_GESTURE_PINCH_UPDATE:
  case LIBINPUT_EVENT_GESTURE_PINCH_END:
  case LIBINPUT_EVENT_GESTURE_HOLD_BEGIN:
  case LIBINPUT_EVENT_GESTURE_HOLD_END: {
    auto *g = libinput_event_get_gesture_event(event);
    const GestureKind kind =
        type <= LIBINPUT_EVENT_GESTURE_SWIPE_END   ? GestureKind::Swipe
        : type <= LIBINPUT_EVENT_GESTURE_PINCH_END ? GestureKind::Pinch
                                                   : GestureKind::Hold;
    GestureEvent e{{*device, libinput_event_gesture_get_time_usec(g)},
                   kind,
                   libinput_event_gesture_get_finger_count(g)};
    if (type == LIBINPUT_EVENT_GESTURE_SWIPE_BEGIN ||
        type == LIBINPUT_EVENT_GESTURE_PINCH_BEGIN ||
        type == LIBINPUT_EVENT_GESTURE_HOLD_BEGIN) {
      gestureBegin.emit(e);
    } else if (type == LIBINPUT_EVENT_GESTURE_SWIPE_UPDATE ||
               type == LIBINPUT_EVENT_GESTURE_PINCH_UPDATE) {
      e.dx = libinput_event_gesture_get_dx(g);
      e.dy = libinput_event_gesture_get_dy(g);
      if (kind == GestureKind::Pinch) {
        e.scale = libinput_event_gesture_get_scale(g);
        e.rotation = libinput_event_gesture_get_angle_delta(g);
      }
      gestureUpdate.emit(e);
    } else {
      e.cancelled = libinput_event_gesture_get_cancelled(g) != 0;
      gestureEnd.emit(e);
    }
    return;
  }

  case LIBINPUT_EVENT_SWITCH_TOGGLE: {
    auto *s = libinput_event_get_switch_event(event);
    switchToggled.emit(
        {{*device, libinput_event_switch_get_time_usec(s)},
         libinput_event_switch_get_switch(s) == LIBINPUT_SWITCH_LID
             ? SwitchKind::Lid
             : SwitchKind::TabletMode,
         libinput_event_switch_get_switch_state(s) ==
             LIBINPUT_SWITCH_STATE_ON});
    return;
  }

  case LIBINPUT_EVENT_TABLET_TOOL_AXIS:
  case LIBINPUT_EVENT_TABLET_TOOL_PROXIMITY:
  case LIBINPUT_EVENT_TABLET_TOOL_TIP:
  case LIBINPUT_EVENT_TABLET_TOOL_BUTTON: {
    auto *t = libinput_event_get_tablet_tool_event(event);
    libinput_tablet_tool *tool = libinput_event_tablet_tool_get_tool(t);
    TabletToolEvent e{
        {*device, libinput_event_tablet_tool_get_time_usec(t)},
        type == LIBINPUT_EVENT_TABLET_TOOL_PROXIMITY
            ? TabletToolEvent::Kind::Proximity
        : type == LIBINPUT_EVENT_TABLET_TOOL_TIP ? TabletToolEvent::Kind::Tip
        : type == LIBINPUT_EVENT_TABLET_TOOL_BUTTON
            ? TabletToolEvent::Kind::Button
            : TabletToolEvent::Kind::Axis,
        libinput_tablet_tool_get_serial(tool),
        static_cast<std::uint32_t>(libinput_tablet_tool_get_type(tool)),
        libinput_event_tablet_tool_get_x_transformed(t, 1),
        libinput_event_tablet_tool_get_y_transformed(t, 1),
        libinput_event_tablet_tool_get_pressure(t),
        libinput_event_tablet_tool_get_distance(t),
        libinput_event_tablet_tool_get_tilt_x(t),
        libinput_event_tablet_tool_get_tilt_y(t),
        libinput_event_tablet_tool_get_rotation(t),
        libinput_event_tablet_tool_get_slider_position(t),
        libinput_event_tablet_tool_get_wheel_delta(t),
        false,
        0};
    if (type == LIBINPUT_EVENT_TABLET_TOOL_PROXIMITY) {
      e.in = libinput_event_tablet_tool_get_proximity_state(t) ==
             LIBINPUT_TABLET_TOOL_PROXIMITY_STATE_IN;
    } else if (type == LIBINPUT_EVENT_TABLET_TOOL_TIP) {
      e.in = libinput_event_tablet_tool_get_tip_state(t) ==
             LIBINPUT_TABLET_TOOL_TIP_DOWN;
    } else if (type == LIBINPUT_EVENT_TABLET_TOOL_BUTTON) {
      e.button = libinput_event_tablet_tool_get_button(t);
      e.in = libinput_event_tablet_tool_get_button_state(t) ==
             LIBINPUT_BUTTON_STATE_PRESSED;
    }
    tabletTool.emit(e);
    return;
  }

  case LIBINPUT_EVENT_TABLET_PAD_BUTTON:
  case LIBINPUT_EVENT_TABLET_PAD_RING:
  case LIBINPUT_EVENT_TABLET_PAD_STRIP: {
    auto *p = libinput_event_get_tablet_pad_event(event);
    TabletPadEvent e{{*device, libinput_event_tablet_pad_get_time_usec(p)},
                     TabletPadEvent::Kind::Button,
                     0,
                     false,
                     0,
                     false};
    if (type == LIBINPUT_EVENT_TABLET_PAD_BUTTON) {
      e.number = libinput_event_tablet_pad_get_button_number(p);
      e.pressed = libinput_event_tablet_pad_get_button_state(p) ==
                  LIBINPUT_BUTTON_STATE_PRESSED;
    } else if (type == LIBINPUT_EVENT_TABLET_PAD_RING) {
      e.kind = TabletPadEvent::Kind::Ring;
      e.number = libinput_event_tablet_pad_get_ring_number(p);
      e.position = libinput_event_tablet_pad_get_ring_position(p);
      e.finger = libinput_event_tablet_pad_get_ring_source(p) ==
                 LIBINPUT_TABLET_PAD_RING_SOURCE_FINGER;
    } else {
      e.kind = TabletPadEvent::Kind::Strip;
      e.number = libinput_event_tablet_pad_get_strip_number(p);
      e.position = libinput_event_tablet_pad_get_strip_position(p);
      e.finger = libinput_event_tablet_pad_get_strip_source(p) ==
                 LIBINPUT_TABLET_PAD_STRIP_SOURCE_FINGER;
    }
    tabletPad.emit(e);
    return;
  }
  default:
    return;
  }
}

} // namespace kwx::wayland
