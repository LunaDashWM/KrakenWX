#pragma once

#include "krakenwx/core/Signal.hpp"

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <xcb/xcb.h>

struct xkb_context;
struct xkb_keymap;
struct xkb_state;

namespace kwx::x11 {

class Connection;

// What the X11 session sees of input. X delivers input to its clients; the
// compositor follows the pointer and the keyboard state (XI2 raw events on
// the root, XKB), takes the keys it binds, and sets up devices through
// their libinput properties.
class Input {
public:
  static std::unique_ptr<Input> create(Connection &connection);
  ~Input();
  Input(const Input &) = delete;
  Input &operator=(const Input &) = delete;

  // The core keyboard's keymap and state, kept current.
  xkb_keymap *keymap() const { return keymap_; }
  xkb_state *state() const { return state_; }
  // Root coordinates.
  double pointerX() const { return pointerX_; }
  double pointerY() const { return pointerY_; }

  // Takes `keysym` with exactly `modifiers` (X modifier mask) from every
  // client, whatever the lock modifiers are; false when it has no keycode
  // or another client holds it.
  bool grabKey(std::uint32_t keysym, std::uint16_t modifiers);
  void ungrabKey(std::uint32_t keysym, std::uint16_t modifiers);

  struct Device {
    int id;
    std::string name;
    bool pointer;
    bool keyboard;
    // A pointer that taps (libinput's touchpads).
    bool touchpad;
  };
  // The physical devices.
  std::vector<Device> devices() const;
  // Sets a device property ("libinput Accel Speed", "libinput Tapping
  // Enabled"...); false when the device lacks it or the values do not fit
  // it.
  bool setProperty(int device, std::string_view property,
                   std::span<const float> values);
  bool setProperty(int device, std::string_view property,
                   std::span<const std::uint8_t> values);

  Signal<> keymapChanged;
  Signal<> modifiersChanged;
  // A grabbed key; `keycode` is evdev's.
  Signal<std::uint32_t /*time*/, std::uint32_t /*keycode*/, bool /*pressed*/>
      boundKey;
  // The pointer moved; read pointerX/Y.
  Signal<> pointerMoved;
  Signal<std::uint32_t /*time*/, std::uint32_t /*button*/, bool /*pressed*/>
      pointerButton;
  Signal<> devicesChanged;

private:
  explicit Input(Connection &connection) : connection_(connection) {}
  bool init();
  void readKeymap();
  void handle(const xcb_generic_event_t &event);
  void readPointer();
  std::vector<xcb_keycode_t> keycodes(std::uint32_t keysym) const;
  bool setProperty(int device, std::string_view property, xcb_atom_t type,
                   std::uint8_t format, const void *data, std::uint32_t count);
  xcb_atom_t atom(std::string_view name) const;

  Connection &connection_;
  xkb_context *context_ = nullptr;
  xkb_keymap *keymap_ = nullptr;
  xkb_state *state_ = nullptr;
  std::int32_t keyboard_ = 0;
  std::uint8_t xkbEvent_ = 0;
  std::uint8_t inputOpcode_ = 0;
  xcb_atom_t floatAtom_ = 0;
  double pointerX_ = 0;
  double pointerY_ = 0;
  bool pointerDirty_ = false;
  Signal<const xcb_generic_event_t &>::Connection events_;
  Signal<>::Connection beforeWait_;
};

} // namespace kwx::x11
