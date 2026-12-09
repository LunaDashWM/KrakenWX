#pragma once

#include "krakenwx/core/Signal.hpp"

#include <cstdint>
#include <string_view>

namespace kwx::wayland {

class Output;

// Input from the host of a nested session, already focused on one of its
// output windows: the compositor feeds it to its seat as is. Times are in
// milliseconds, keys and buttons evdev codes, positions output pixels.
struct NestedInput {
  // An XKB_KEYMAP_FORMAT_TEXT_V1 keymap.
  Signal<std::string_view> keymap;
  Signal<std::uint32_t, std::uint32_t, bool> key; // time, key, pressed
  // depressed, latched, locked, group
  Signal<std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t> modifiers;
  // nullptr: the pointer left every output window.
  Signal<Output *> pointerFocus;
  Signal<std::uint32_t, double, double> pointerMotion; // time, x, y
  Signal<std::uint32_t, std::uint32_t, bool> pointerButton;
  // time, vertical, value, wheel steps in 120ths (0 for smooth)
  Signal<std::uint32_t, bool, double, std::int32_t> pointerScroll;
  Signal<> pointerFrame;
};

} // namespace kwx::wayland
