#pragma once

#include "krakenwx/core/Signal.hpp"
#include "krakenwx/core/UniqueFd.hpp"
#include "krakenwx/wayland/server/Display.hpp"
#include "krakenwx/wayland/server/Surface.hpp"

#include <wayland-server-core.h>

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

struct xkb_context;
struct xkb_keymap;
struct xkb_state;

namespace kwx::wayland {

// XKB rule names; empty fields take the system defaults.
struct KeymapNames {
  std::string rules;
  std::string model;
  std::string layout;
  std::string variant;
  std::string options;
};

// Modifier state as wl_keyboard.modifiers carries it.
struct Modifiers {
  std::uint32_t depressed = 0;
  std::uint32_t latched = 0;
  std::uint32_t locked = 0;
  std::uint32_t group = 0;
  friend bool operator==(const Modifiers &, const Modifiers &) = default;
};

// A keymap and its state: turns key codes into keysyms and modifiers.
class Keyboard {
public:
  enum Modifier : std::uint32_t {
    Shift = 1 << 0,
    Caps = 1 << 1,
    Ctrl = 1 << 2,
    Alt = 1 << 3,
    Mod2 = 1 << 4,
    Mod3 = 1 << 5,
    Logo = 1 << 6,
    Mod5 = 1 << 7,
  };

  Keyboard();
  ~Keyboard();
  Keyboard(const Keyboard &) = delete;
  Keyboard &operator=(const Keyboard &) = delete;

  bool setKeymap(const KeymapNames &names);
  // An XKB_KEYMAP_FORMAT_TEXT_V1 keymap (a virtual keyboard's).
  bool setKeymapText(std::string_view text);
  xkb_keymap *keymap() const { return keymap_; }
  xkb_state *state() const { return state_; }
  // The keymap as text in a sealed memfd, for clients.
  int keymapFd() const { return keymapFd_.get(); }
  std::uint32_t keymapSize() const { return keymapSize_; }

  // Updates the state with an evdev key; returns the keysyms the key
  // produces with the modifiers as they were before it.
  std::vector<std::uint32_t> key(std::uint32_t key, bool pressed);
  const Modifiers &modifiers() const { return modifiers_; }
  // Sets the modifier state outright (a virtual keyboard's).
  void setModifiers(const Modifiers &modifiers);
  // Depressed and latched modifiers as Modifier bits (for bindings).
  std::uint32_t activeModifiers() const;
  // Num, Caps and Scroll Lock as InputDevice::Led bits.
  std::uint32_t leds() const;
  const std::vector<std::uint32_t> &pressed() const { return pressed_; }

  int layoutCount() const;
  int layout() const { return static_cast<int>(modifiers_.group); }
  std::string layoutName(int index) const;
  void setLayout(int index);

  // Rate (keys per second, 0 off) and delay (ms) clients repeat with.
  int repeatRate() const { return repeatRate_; }
  int repeatDelay() const { return repeatDelay_; }

  // A new keymap, new modifiers (also from setLayout), new repeat info.
  Signal<> keymapChanged;
  Signal<> modifiersChanged;
  Signal<> repeatInfoChanged;

private:
  friend class Seat;
  bool install(xkb_keymap *keymap);
  void updateModifiers();

  xkb_context *context_;
  xkb_keymap *keymap_ = nullptr;
  xkb_state *state_ = nullptr;
  UniqueFd keymapFd_;
  std::uint32_t keymapSize_ = 0;
  Modifiers modifiers_;
  std::vector<std::uint32_t> pressed_;
  std::array<std::uint32_t, 8> modifierMasks_{};
  int repeatRate_ = 25;
  int repeatDelay_ = 600;
};

// Data on offer: a client's wl_data_source or primary selection source, or
// the compositor's own (a clipboard manager, XWayland).
class DataSource {
public:
  enum Action : std::uint32_t { Copy = 1, Move = 2, Ask = 4 };

  DataSource() = default;
  virtual ~DataSource();
  DataSource(const DataSource &) = delete;
  DataSource &operator=(const DataSource &) = delete;

  const std::vector<std::string> &mimeTypes() const { return mimeTypes_; }
  void addMimeType(std::string mime);
  // Writes the data as `mime` into `fd`, then closes it.
  virtual void send(const std::string &mime, UniqueFd fd) = 0;
  // No longer the selection, or the drag it started failed.
  virtual void cancelled() {}

  // Drag and drop: the actions offered (0 from clients older than v3), the
  // target's accepted type and chosen action, and the outcome.
  std::uint32_t actions() const { return actions_; }
  virtual void target(const char *) {}
  virtual void action(std::uint32_t) {}
  virtual void dropPerformed() {}
  virtual void finished() {}

  Signal<> destroying;

protected:
  std::uint32_t actions_ = 0;

private:
  std::vector<std::string> mimeTypes_;
};

// wl_seat v9: one seat's keyboard, pointer and touch focus, and what the
// focused clients are sent. The compositor decides focus and routes input;
// this keeps the protocol consistent (enter/leave pairs, serials, pressed
// keys, frames).
class Seat {
public:
  enum Capability : std::uint32_t { Pointer = 1, KeyboardCap = 2, Touch = 4 };
  enum class Axis { Vertical, Horizontal };
  enum class AxisSource { Wheel, Finger, Continuous, WheelTilt };

  static std::unique_ptr<Seat> create(Display &display, std::string name);
  ~Seat();
  Seat(const Seat &) = delete;
  Seat &operator=(const Seat &) = delete;

  const std::string &name() const { return name_; }
  void setCapabilities(std::uint32_t capabilities);
  Keyboard &keyboard() { return keyboard_; }
  void setRepeatInfo(int rate, int delay);
  // The keyboard whose keymap, modifiers and held keys clients get: a
  // virtual keyboard's while it types, nullptr for the seat's own. Set it
  // back before that keyboard goes.
  void setActiveKeyboard(Keyboard *keyboard);
  const Keyboard &activeKeyboard() const {
    return active_ ? *active_ : keyboard_;
  }

  // Keyboard.
  Surface *keyboardFocus() const { return keyboardFocus_; }
  void setKeyboardFocus(Surface *surface);
  // Sends a key to the focused client; Keyboard::key() must have seen it.
  void sendKey(std::uint32_t timeMs, std::uint32_t key, bool pressed);

  // Pointer, in surface-local coordinates.
  Surface *pointerFocus() const { return pointerFocus_; }
  void setPointerFocus(Surface *surface, double x, double y);
  void sendPointerMotion(std::uint32_t timeMs, double x, double y);
  // Returns the serial (0 without focus).
  std::uint32_t sendPointerButton(std::uint32_t timeMs, std::uint32_t button,
                                  bool pressed);
  // `discrete120`: wheel steps in 120ths, 0 for smooth scrolling; a value of
  // 0 with `stop` ends a kinetic scroll.
  void sendPointerAxis(std::uint32_t timeMs, Axis axis, double value,
                       std::int32_t discrete120, AxisSource source,
                       bool inverted = false, bool stop = false);
  void sendPointerFrame();

  // Touch, in the touched surface's coordinates.
  void sendTouchDown(std::uint32_t timeMs, std::int32_t id, Surface &surface,
                     double x, double y);
  void sendTouchMotion(std::uint32_t timeMs, std::int32_t id, double x,
                       double y);
  void sendTouchUp(std::uint32_t timeMs, std::int32_t id);
  void sendTouchFrame();
  void sendTouchCancel();

  // Whether `serial` is a recent press (key, button, touch) sent to `client`:
  // what move, resize and popup grabs must answer.
  bool validatePressSerial(wl_client *client, std::uint32_t serial) const;

  struct CursorRequest {
    wl_client *client;
    // nullptr hides the cursor.
    Surface *surface;
    std::int32_t hotspotX;
    std::int32_t hotspotY;
  };
  // A client with pointer focus set its cursor.
  Signal<const CursorRequest &> requestCursor;
  // Whether `client` has pointer focus entered with `serial`: what cursor
  // requests must answer.
  bool validatePointerEnter(wl_client *client, std::uint32_t serial) const {
    return pointerFocus_ && pointerFocus_->client() == client &&
           serial == pointerEnterSerial_;
  }

  // The clipboard and the primary selection. A source stays set until it is
  // replaced (then cancelled) or destroyed.
  DataSource *selection() const { return selection_.source; }
  void setSelection(DataSource *source);
  DataSource *primarySelection() const { return primary_.source; }
  void setPrimarySelection(DataSource *source);

  static Seat *from(wl_resource *seat);
  // The seat of a wl_pointer; nullptr when inert.
  static Seat *fromPointer(wl_resource *pointer);
  Signal<> keyboardFocusChanged;
  Signal<> selectionChanged;
  Signal<> primarySelectionChanged;
  Signal<> destroying;

private:
  friend struct SeatProtocol;
  Seat(wl_display *display, std::string name);
  std::uint32_t nextSerial();
  void rememberPress(wl_client *client, std::uint32_t serial);
  void sendKeymap(wl_resource *keyboard) const;
  void sendModifiers(wl_resource *keyboard, std::uint32_t serial) const;
  void sendRepeatInfo(wl_resource *keyboard) const;
  void sendEnter(wl_resource *keyboard, std::uint32_t serial) const;
  void watchActiveKeyboard();
  void resendKeymap();
  void resendModifiers();

  struct TouchPoint {
    std::int32_t id;
    Surface *surface;
    Signal<>::Connection destroying;
  };

  wl_display *display_;
  wl_global *global_ = nullptr;
  std::string name_;
  std::uint32_t capabilities_ = 0;
  Keyboard keyboard_;
  Keyboard *active_ = nullptr;
  // Resources by kind, linked through wl_resource_get_link().
  wl_list seats_;
  wl_list pointers_;
  wl_list keyboards_;
  wl_list touches_;
  Surface *keyboardFocus_ = nullptr;
  Surface *pointerFocus_ = nullptr;
  Signal<>::Connection keyboardFocusDestroying_;
  Signal<>::Connection pointerFocusDestroying_;
  std::uint32_t pointerEnterSerial_ = 0;
  double pointerX_ = 0;
  double pointerY_ = 0;
  std::vector<TouchPoint> touchPoints_;
  // Clients that lifted their last points since the previous frame.
  std::vector<wl_client *> touchFrame_;
  Signal<>::Connection keymapChanged_;
  Signal<>::Connection modifiersChanged_;
  Signal<>::Connection repeatInfoChanged_;
  struct Press {
    wl_client *client;
    std::uint32_t serial;
  };
  std::array<Press, 32> presses_{};
  std::size_t nextPress_ = 0;
  struct Slot {
    DataSource *source = nullptr;
    Signal<>::Connection destroying;
  };
  void set(Slot &slot, DataSource *source, Signal<> &changed);
  Slot selection_;
  Slot primary_;
};

} // namespace kwx::wayland
