#pragma once

#include "krakenwx/core/Geometry.hpp"
#include "krakenwx/core/Signal.hpp"
#include "krakenwx/wayland/seat/Seat.hpp"

#include <wayland-server-core.h>

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace kwx::wayland {

class SeatResources;
struct TextInputProtocol;

// What a text field tells the input method, applied by commit.
struct TextInputState {
  std::optional<std::string> surroundingText;
  std::uint32_t cursor = 0;
  std::uint32_t anchor = 0;
  std::uint32_t changeCause = 0;
  std::optional<std::pair<std::uint32_t, std::uint32_t>>
      contentType; // hint, purpose
  // Surface-local.
  std::optional<Rect> cursorRectangle;
};

// A client's text field (zwp_text_input_v3).
class TextInput {
public:
  ~TextInput();
  TextInput(const TextInput &) = delete;
  TextInput &operator=(const TextInput &) = delete;

  Seat &seat() const { return seat_; }
  wl_client *client() const;
  Surface *focus() const { return focus_; }
  bool enabled() const { return enabled_; }
  const TextInputState &current() const { return current_; }

  void sendEnter(Surface &surface);
  void sendLeave();
  void sendPreedit(const std::optional<std::string> &text, std::int32_t begin,
                   std::int32_t end);
  void sendCommitString(const std::string &text);
  void sendDeleteSurrounding(std::uint32_t before, std::uint32_t after);
  void sendDone();

  Signal<> enabledChanged;
  // A commit while enabled, after `current()` updated.
  Signal<> committed;
  Signal<> destroying;

private:
  friend TextInputProtocol;
  TextInput(Seat &seat, wl_resource *resource);

  Seat &seat_;
  wl_resource *resource_;
  Surface *focus_ = nullptr;
  Signal<>::Connection focusDestroying_;
  Signal<>::Connection seatDestroying_;
  TextInputState pending_;
  TextInputState current_;
  bool pendingEnabled_ = false;
  bool enabled_ = false;
  std::uint32_t commits_ = 0;
};

// zwp_text_input_manager_v3.
class TextInputManager {
public:
  static std::unique_ptr<TextInputManager> create(Display &display);
  ~TextInputManager();
  TextInputManager(const TextInputManager &) = delete;
  TextInputManager &operator=(const TextInputManager &) = delete;

  Signal<TextInput &> newTextInput;

private:
  friend TextInputProtocol;
  explicit TextInputManager(wl_display *display);

  wl_global *global_ = nullptr;
  wl_list resources_;
};

// What an input method sends for the text field, applied by its commit.
struct InputMethodState {
  std::optional<std::string> commitString;
  std::optional<std::string> preedit;
  std::int32_t preeditBegin = 0;
  std::int32_t preeditEnd = 0;
  std::uint32_t deleteBefore = 0;
  std::uint32_t deleteAfter = 0;
};

class InputMethod;

// The input method's candidate window (zwp_input_popup_surface_v2).
class InputPopup final : public SurfaceRole {
public:
  ~InputPopup() override;
  const char *name() const override { return "zwp_input_popup_surface_v2"; }

  Surface &surface() const { return surface_; }
  InputMethod *inputMethod() const { return method_; }
  // The text cursor, relative to the popup's parent text field surface.
  void sendTextInputRectangle(const Rect &rect);

  Signal<> committed;
  Signal<> destroying;

private:
  friend TextInputProtocol;
  friend InputMethod;
  InputPopup(InputMethod &method, Surface &surface, wl_resource *resource);
  void applied() override { committed.emit(); }

  InputMethod *method_;
  Surface &surface_;
  wl_resource *resource_;
};

// The input method's hold on the keyboard (zwp_input_method_keyboard_grab_v2):
// while it lives, the compositor sends keys here instead of to the focus.
class KeyboardGrab {
public:
  ~KeyboardGrab();
  KeyboardGrab(const KeyboardGrab &) = delete;
  KeyboardGrab &operator=(const KeyboardGrab &) = delete;

  InputMethod &inputMethod() const { return method_; }
  void sendKeymap(const Keyboard &keyboard);
  void sendKey(std::uint32_t timeMs, std::uint32_t key, bool pressed);
  void sendModifiers(const Modifiers &modifiers);
  void sendRepeatInfo(int rate, int delay);

  Signal<> destroying;

private:
  friend TextInputProtocol;
  friend InputMethod;
  KeyboardGrab(InputMethod &method, wl_resource *resource);

  InputMethod &method_;
  wl_resource *resource_;
};

// An input method client (zwp_input_method_v2): fcitx, ibus, a keyboard.
class InputMethod {
public:
  ~InputMethod();
  InputMethod(const InputMethod &) = delete;
  InputMethod &operator=(const InputMethod &) = delete;

  Seat &seat() const { return seat_; }
  wl_client *client() const;
  const InputMethodState &current() const { return current_; }
  KeyboardGrab *keyboardGrab() const { return grab_; }
  const std::vector<InputPopup *> &popups() const { return popups_; }

  void sendActivate();
  void sendDeactivate();
  // The field's state; follow with sendDone().
  void sendState(const TextInputState &state);
  void sendDone();
  // Another input method has the seat.
  void sendUnavailable();

  Signal<> committed;
  Signal<InputPopup &> newPopup;
  Signal<KeyboardGrab &> newKeyboardGrab;
  Signal<> destroying;

private:
  friend TextInputProtocol;
  friend InputPopup;
  friend KeyboardGrab;
  InputMethod(Seat &seat, wl_resource *resource);

  Seat &seat_;
  wl_resource *resource_;
  InputMethodState pending_;
  InputMethodState current_;
  std::uint32_t dones_ = 0;
  KeyboardGrab *grab_ = nullptr;
  std::vector<InputPopup *> popups_;
  Signal<>::Connection seatDestroying_;
};

// zwp_input_method_manager_v2.
class InputMethodManager {
public:
  static std::unique_ptr<InputMethodManager> create(Display &display);
  ~InputMethodManager();
  InputMethodManager(const InputMethodManager &) = delete;
  InputMethodManager &operator=(const InputMethodManager &) = delete;

  Signal<InputMethod &> newInputMethod;

private:
  friend TextInputProtocol;
  explicit InputMethodManager(wl_display *display);

  wl_global *global_ = nullptr;
  wl_list resources_;
};

// A client typing as a keyboard (zwp_virtual_keyboard_v1), with a keymap of
// its own. The compositor routes its keys like a physical keyboard's.
class VirtualKeyboard {
public:
  ~VirtualKeyboard();
  VirtualKeyboard(const VirtualKeyboard &) = delete;
  VirtualKeyboard &operator=(const VirtualKeyboard &) = delete;

  Seat &seat() const { return seat_; }
  wl_client *client() const;
  Keyboard &keyboard() { return keyboard_; }
  bool hasKeymap() const { return hasKeymap_; }

  Signal<std::uint32_t, std::uint32_t, bool> key; // time, key, pressed
  Signal<> modifiers;
  Signal<> destroying;

private:
  friend TextInputProtocol;
  VirtualKeyboard(Seat &seat, wl_resource *resource);

  Seat &seat_;
  wl_resource *resource_;
  Keyboard keyboard_;
  bool hasKeymap_ = false;
  Signal<>::Connection seatDestroying_;
};

// zwp_virtual_keyboard_manager_v1. Privileged.
class VirtualKeyboardManager {
public:
  static std::unique_ptr<VirtualKeyboardManager> create(Display &display);
  ~VirtualKeyboardManager();
  VirtualKeyboardManager(const VirtualKeyboardManager &) = delete;
  VirtualKeyboardManager &operator=(const VirtualKeyboardManager &) = delete;

  Signal<VirtualKeyboard &> newVirtualKeyboard;

private:
  friend TextInputProtocol;
  explicit VirtualKeyboardManager(wl_display *display);

  wl_global *global_ = nullptr;
  wl_list resources_;
};

// The usual wiring of one seat: the text field of the keyboard focus talks to
// the seat's one input method, and a second input method is told it is
// unavailable. The compositor places popups (near the active field's cursor
// rectangle) and, while the input method grabs the keyboard, sends keys to
// keyboardGrab() instead of the focus.
class TextInputRelay {
public:
  TextInputRelay(Seat &seat, TextInputManager &texts,
                 InputMethodManager &methods);
  ~TextInputRelay();
  TextInputRelay(const TextInputRelay &) = delete;
  TextInputRelay &operator=(const TextInputRelay &) = delete;

  TextInput *active() const { return active_; }
  InputMethod *inputMethod() const { return method_; }
  KeyboardGrab *keyboardGrab() const {
    return method_ ? method_->keyboardGrab() : nullptr;
  }

  Signal<InputPopup &> newPopup;

private:
  void add(TextInput &text);
  void focus(Surface *surface);
  void sync(TextInput &text, bool activate);
  void deactivate(TextInput &text);

  struct Tracked {
    TextInput *text;
    Signal<>::Connection enabledChanged, committed, destroying;
  };
  void placePopups();

  Seat &seat_;
  std::vector<std::unique_ptr<Tracked>> texts_;
  TextInput *active_ = nullptr;
  InputMethod *method_ = nullptr;
  std::vector<Signal<>::Connection> methodConnections_;
  Signal<InputPopup &>::Connection methodPopup_;
  Signal<KeyboardGrab &>::Connection methodGrab_;
  Signal<TextInput &>::Connection newText_;
  Signal<InputMethod &>::Connection newMethod_;
  Signal<>::Connection focusChanged_;
};

} // namespace kwx::wayland
