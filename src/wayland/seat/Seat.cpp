#include "krakenwx/wayland/seat/Seat.hpp"

#include "wayland/Resources.hpp"

#include "krakenwx/core/Log.hpp"

#include <wayland-server-protocol.h>
#include <xkbcommon/xkbcommon.h>

#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <cstring>

namespace kwx::wayland {

namespace {

constexpr std::uint32_t kVersion = 9;

// What a pointer surface is.
class CursorRole final : public SurfaceRole {
public:
  const char *name() const override { return "wl_pointer"; }
};

} // namespace

DataSource::~DataSource() { destroying.emit(); }

void DataSource::addMimeType(std::string mime) {
  if (std::ranges::find(mimeTypes_, mime) == mimeTypes_.end())
    mimeTypes_.push_back(std::move(mime));
}

Keyboard::Keyboard() : context_(xkb_context_new(XKB_CONTEXT_NO_FLAGS)) {
  if (!setKeymap({}))
    logCritical("seat: no default keymap");
}

Keyboard::~Keyboard() {
  xkb_state_unref(state_);
  xkb_keymap_unref(keymap_);
  xkb_context_unref(context_);
}

bool Keyboard::setKeymap(const KeymapNames &names) {
  auto field = [](const std::string &s) {
    return s.empty() ? nullptr : s.c_str();
  };
  const xkb_rule_names rules = {field(names.rules), field(names.model),
                                field(names.layout), field(names.variant),
                                field(names.options)};
  return install(
      xkb_keymap_new_from_names(context_, &rules, XKB_KEYMAP_COMPILE_NO_FLAGS));
}

bool Keyboard::setKeymapText(std::string_view text) {
  return install(xkb_keymap_new_from_buffer(context_, text.data(), text.size(),
                                            XKB_KEYMAP_FORMAT_TEXT_V1,
                                            XKB_KEYMAP_COMPILE_NO_FLAGS));
}

void Keyboard::setModifiers(const Modifiers &modifiers) {
  xkb_state_update_mask(state_, modifiers.depressed, modifiers.latched,
                        modifiers.locked, 0, 0, modifiers.group);
  updateModifiers();
}

bool Keyboard::install(xkb_keymap *keymap) {
  if (!keymap)
    return false;
  char *text = xkb_keymap_get_as_string(keymap, XKB_KEYMAP_FORMAT_TEXT_V1);
  const std::size_t size = std::strlen(text) + 1;
  UniqueFd fd(memfd_create("krakenwx-keymap", MFD_CLOEXEC | MFD_ALLOW_SEALING));
  const bool written =
      fd && write(fd.get(), text, size) == static_cast<ssize_t>(size) &&
      fcntl(fd.get(), F_ADD_SEALS,
            F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE | F_SEAL_SEAL) == 0;
  std::free(text);
  if (!written) {
    xkb_keymap_unref(keymap);
    return false;
  }
  xkb_state_unref(state_);
  xkb_keymap_unref(keymap_);
  keymap_ = keymap;
  state_ = xkb_state_new(keymap);
  keymapFd_ = std::move(fd);
  keymapSize_ = static_cast<std::uint32_t>(size);
  static constexpr const char *kNames[] = {
      XKB_MOD_NAME_SHIFT, XKB_MOD_NAME_CAPS,
      XKB_MOD_NAME_CTRL,  XKB_MOD_NAME_ALT,
      XKB_MOD_NAME_NUM,   "Mod3",
      XKB_MOD_NAME_LOGO,  "Mod5"};
  for (std::size_t i = 0; i < modifierMasks_.size(); ++i) {
    const xkb_mod_index_t index = xkb_keymap_mod_get_index(keymap, kNames[i]);
    modifierMasks_[i] = index == XKB_MOD_INVALID ? 0 : 1u << index;
  }
  // Keys held across the change stay held.
  for (const std::uint32_t key : pressed_)
    xkb_state_update_key(state_, key + 8, XKB_KEY_DOWN);
  keymapChanged.emit();
  updateModifiers();
  return true;
}

std::vector<std::uint32_t> Keyboard::key(std::uint32_t key, bool pressed) {
  const xkb_keysym_t *syms = nullptr;
  const int count = xkb_state_key_get_syms(state_, key + 8, &syms);
  std::vector<std::uint32_t> keysyms(syms, syms + std::max(count, 0));
  auto it = std::ranges::find(pressed_, key);
  if (pressed && it == pressed_.end())
    pressed_.push_back(key);
  else if (!pressed && it != pressed_.end())
    pressed_.erase(it);
  else
    return keysyms;
  xkb_state_update_key(state_, key + 8, pressed ? XKB_KEY_DOWN : XKB_KEY_UP);
  updateModifiers();
  return keysyms;
}

void Keyboard::updateModifiers() {
  const Modifiers next{
      xkb_state_serialize_mods(state_, XKB_STATE_MODS_DEPRESSED),
      xkb_state_serialize_mods(state_, XKB_STATE_MODS_LATCHED),
      xkb_state_serialize_mods(state_, XKB_STATE_MODS_LOCKED),
      xkb_state_serialize_layout(state_, XKB_STATE_LAYOUT_EFFECTIVE)};
  if (next == modifiers_)
    return;
  modifiers_ = next;
  modifiersChanged.emit();
}

std::uint32_t Keyboard::activeModifiers() const {
  const std::uint32_t mask = modifiers_.depressed | modifiers_.latched;
  std::uint32_t active = 0;
  for (std::size_t i = 0; i < modifierMasks_.size(); ++i)
    if (mask & modifierMasks_[i])
      active |= 1u << i;
  return active;
}

std::uint32_t Keyboard::leds() const {
  std::uint32_t leds = 0;
  for (const auto &[name, bit] :
       {std::pair{XKB_LED_NAME_NUM, 1u}, std::pair{XKB_LED_NAME_CAPS, 2u},
        std::pair{XKB_LED_NAME_SCROLL, 4u}})
    if (xkb_state_led_name_is_active(state_, name) > 0)
      leds |= bit;
  return leds;
}

int Keyboard::layoutCount() const {
  return static_cast<int>(xkb_keymap_num_layouts(keymap_));
}

std::string Keyboard::layoutName(int index) const {
  const char *name = xkb_keymap_layout_get_name(
      keymap_, static_cast<xkb_layout_index_t>(index));
  return name ? name : "";
}

void Keyboard::setLayout(int index) {
  if (index < 0 || index >= layoutCount())
    return;
  xkb_state_update_mask(state_, modifiers_.depressed, modifiers_.latched,
                        modifiers_.locked, 0, 0,
                        static_cast<xkb_layout_index_t>(index));
  updateModifiers();
}

// Requests of wl_seat and its devices.
struct SeatProtocol {
  static Seat *seat(wl_resource *resource) {
    return static_cast<Seat *>(wl_resource_get_user_data(resource));
  }

  static constexpr struct wl_pointer_interface kPointer = {
      .set_cursor =
          [](wl_client *client, wl_resource *resource, std::uint32_t serial,
             wl_resource *surfaceResource, std::int32_t x, std::int32_t y) {
            Seat *s = seat(resource);
            if (!s || !s->validatePointerEnter(client, serial))
              return;
            Surface *surface =
                surfaceResource ? Surface::from(surfaceResource) : nullptr;
            if (surface && !surface->role() &&
                !surface->setRole(std::make_unique<CursorRole>(), resource,
                                  WL_POINTER_ERROR_ROLE))
              return;
            if (surface &&
                std::strcmp(surface->roleName(), "wl_pointer") != 0) {
              wl_resource_post_error(resource, WL_POINTER_ERROR_ROLE,
                                     "the surface has another role");
              return;
            }
            s->requestCursor.emit({client, surface, x, y});
          },
      .release = destroyResource,
  };
  static constexpr struct wl_keyboard_interface kKeyboard = {
      .release = destroyResource,
  };
  static constexpr struct wl_touch_interface kTouch = {
      .release = destroyResource,
  };

  static wl_resource *device(wl_client *client, wl_resource *seatResource,
                             std::uint32_t id, const wl_interface *interface,
                             const void *implementation) {
    wl_resource *resource = wl_resource_create(
        client, interface, wl_resource_get_version(seatResource), id);
    if (!resource) {
      wl_client_post_no_memory(client);
      return nullptr;
    }
    Seat *s = seat(seatResource);
    wl_resource_set_implementation(resource, implementation, s, unlink);
    if (!s)
      wl_list_init(wl_resource_get_link(resource));
    return resource;
  }

  static constexpr struct wl_seat_interface kSeat = {
      .get_pointer =
          [](wl_client *client, wl_resource *resource, std::uint32_t id) {
            wl_resource *pointer =
                device(client, resource, id, &wl_pointer_interface, &kPointer);
            Seat *s = seat(resource);
            if (!pointer || !s)
              return;
            wl_list_insert(&s->pointers_, wl_resource_get_link(pointer));
            if (s->pointerFocus_ && s->pointerFocus_->client() == client) {
              wl_pointer_send_enter(pointer, s->pointerEnterSerial_,
                                    s->pointerFocus_->resource(),
                                    wl_fixed_from_double(s->pointerX_),
                                    wl_fixed_from_double(s->pointerY_));
              if (wl_resource_get_version(pointer) >=
                  WL_POINTER_FRAME_SINCE_VERSION)
                wl_pointer_send_frame(pointer);
            }
          },
      .get_keyboard =
          [](wl_client *client, wl_resource *resource, std::uint32_t id) {
            wl_resource *keyboard = device(client, resource, id,
                                           &wl_keyboard_interface, &kKeyboard);
            Seat *s = seat(resource);
            if (!keyboard || !s)
              return;
            wl_list_insert(&s->keyboards_, wl_resource_get_link(keyboard));
            s->sendKeymap(keyboard);
            s->sendRepeatInfo(keyboard);
            if (s->keyboardFocus_ && s->keyboardFocus_->client() == client) {
              const std::uint32_t serial = s->nextSerial();
              s->sendEnter(keyboard, serial);
              s->sendModifiers(keyboard, serial);
            }
          },
      .get_touch =
          [](wl_client *client, wl_resource *resource, std::uint32_t id) {
            wl_resource *touch =
                device(client, resource, id, &wl_touch_interface, &kTouch);
            if (Seat *s = seat(resource); touch && s)
              wl_list_insert(&s->touches_, wl_resource_get_link(touch));
          },
      .release = destroyResource,
  };
};

Seat::Seat(wl_display *display, std::string name)
    : display_(display), name_(std::move(name)) {
  wl_list_init(&seats_);
  wl_list_init(&pointers_);
  wl_list_init(&keyboards_);
  wl_list_init(&touches_);
  watchActiveKeyboard();
  repeatInfoChanged_ = keyboard_.repeatInfoChanged.connect([this] {
    wl_resource *keyboard;
    wl_resource_for_each(keyboard, &keyboards_) sendRepeatInfo(keyboard);
  });
}

std::unique_ptr<Seat> Seat::create(Display &display, std::string name) {
  std::unique_ptr<Seat> seat(new Seat(display.native(), std::move(name)));
  seat->global_ = wl_global_create(
      display.native(), &wl_seat_interface, kVersion, seat.get(),
      [](wl_client *client, void *data, std::uint32_t version,
         std::uint32_t id) {
        auto *self = static_cast<Seat *>(data);
        wl_resource *resource = wl_resource_create(
            client, &wl_seat_interface, static_cast<int>(version), id);
        if (!resource) {
          wl_client_post_no_memory(client);
          return;
        }
        wl_resource_set_implementation(resource, &SeatProtocol::kSeat, self,
                                       unlink);
        wl_list_insert(&self->seats_, wl_resource_get_link(resource));
        wl_seat_send_capabilities(resource, self->capabilities_);
        if (version >= WL_SEAT_NAME_SINCE_VERSION)
          wl_seat_send_name(resource, self->name_.c_str());
      });
  return seat->global_ ? std::move(seat) : nullptr;
}

Seat::~Seat() {
  destroying.emit();
  for (wl_list *list : {&seats_, &pointers_, &keyboards_, &touches_})
    detach(list);
  wl_global_destroy(global_);
}

std::uint32_t Seat::nextSerial() { return wl_display_next_serial(display_); }

void Seat::rememberPress(wl_client *client, std::uint32_t serial) {
  presses_[nextPress_] = {client, serial};
  nextPress_ = (nextPress_ + 1) % presses_.size();
}

bool Seat::validatePressSerial(wl_client *client, std::uint32_t serial) const {
  return std::ranges::any_of(presses_, [&](const Press &press) {
    return press.client == client && press.serial == serial && serial != 0;
  });
}

void Seat::setCapabilities(std::uint32_t capabilities) {
  if (capabilities == capabilities_)
    return;
  capabilities_ = capabilities;
  wl_resource *resource;
  wl_resource_for_each(resource, &seats_)
      wl_seat_send_capabilities(resource, capabilities);
}

void Seat::setRepeatInfo(int rate, int delay) {
  if (rate == keyboard_.repeatRate_ && delay == keyboard_.repeatDelay_)
    return;
  keyboard_.repeatRate_ = rate;
  keyboard_.repeatDelay_ = delay;
  keyboard_.repeatInfoChanged.emit();
}

void Seat::watchActiveKeyboard() {
  Keyboard &active = active_ ? *active_ : keyboard_;
  keymapChanged_ = active.keymapChanged.connect([this] { resendKeymap(); });
  modifiersChanged_ =
      active.modifiersChanged.connect([this] { resendModifiers(); });
}

void Seat::resendKeymap() {
  wl_resource *keyboard;
  wl_resource_for_each(keyboard, &keyboards_) sendKeymap(keyboard);
}

void Seat::resendModifiers() {
  if (!keyboardFocus_)
    return;
  const std::uint32_t serial = nextSerial();
  forClient(&keyboards_, keyboardFocus_->client(),
            [&](wl_resource *k) { sendModifiers(k, serial); });
}

void Seat::setActiveKeyboard(Keyboard *keyboard) {
  if (keyboard == &keyboard_)
    keyboard = nullptr;
  if (keyboard == active_)
    return;
  const bool sameKeymap =
      activeKeyboard().keymapFd() ==
      (keyboard ? keyboard->keymapFd() : keyboard_.keymapFd());
  active_ = keyboard;
  watchActiveKeyboard();
  if (!sameKeymap)
    resendKeymap();
  resendModifiers();
}

void Seat::sendKeymap(wl_resource *keyboard) const {
  wl_keyboard_send_keymap(keyboard, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1,
                          activeKeyboard().keymapFd(),
                          activeKeyboard().keymapSize());
}

void Seat::sendModifiers(wl_resource *keyboard, std::uint32_t serial) const {
  const Modifiers &m = activeKeyboard().modifiers();
  wl_keyboard_send_modifiers(keyboard, serial, m.depressed, m.latched, m.locked,
                             m.group);
}

void Seat::sendRepeatInfo(wl_resource *keyboard) const {
  if (wl_resource_get_version(keyboard) >=
      WL_KEYBOARD_REPEAT_INFO_SINCE_VERSION)
    wl_keyboard_send_repeat_info(keyboard, keyboard_.repeatRate(),
                                 keyboard_.repeatDelay());
}

void Seat::sendEnter(wl_resource *keyboard, std::uint32_t serial) const {
  wl_array keys;
  wl_array_init(&keys);
  for (const std::uint32_t key : activeKeyboard().pressed())
    *static_cast<std::uint32_t *>(wl_array_add(&keys, sizeof key)) = key;
  wl_keyboard_send_enter(keyboard, serial, keyboardFocus_->resource(), &keys);
  wl_array_release(&keys);
}

void Seat::setKeyboardFocus(Surface *surface) {
  if (surface == keyboardFocus_)
    return;
  if (keyboardFocus_) {
    const std::uint32_t serial = nextSerial();
    forClient(&keyboards_, keyboardFocus_->client(), [&](wl_resource *k) {
      wl_keyboard_send_leave(k, serial, keyboardFocus_->resource());
    });
  }
  keyboardFocus_ = surface;
  keyboardFocusDestroying_ = surface ? surface->destroying.connect([this] {
    keyboardFocus_ = nullptr;
    keyboardFocusDestroying_.disconnect();
    keyboardFocusChanged.emit();
  })
                                     : Signal<>::Connection();
  if (surface) {
    const std::uint32_t serial = nextSerial();
    forClient(&keyboards_, surface->client(), [&](wl_resource *k) {
      sendEnter(k, serial);
      sendModifiers(k, serial);
    });
  }
  keyboardFocusChanged.emit();
}

void Seat::set(Slot &slot, DataSource *source, Signal<> &changed) {
  if (slot.source == source)
    return;
  DataSource *old = slot.source;
  slot.source = source;
  slot.destroying = source
                        ? source->destroying.connect([this, &slot, &changed] {
                            slot.source = nullptr;
                            slot.destroying.disconnect();
                            changed.emit();
                          })
                        : Signal<>::Connection();
  if (old)
    old->cancelled();
  changed.emit();
}

void Seat::setSelection(DataSource *source) {
  set(selection_, source, selectionChanged);
}

void Seat::setPrimarySelection(DataSource *source) {
  set(primary_, source, primarySelectionChanged);
}

Seat *Seat::fromPointer(wl_resource *pointer) {
  return wl_resource_instance_of(pointer, &wl_pointer_interface,
                                 &SeatProtocol::kPointer)
             ? static_cast<Seat *>(wl_resource_get_user_data(pointer))
             : nullptr;
}

Seat *Seat::from(wl_resource *seat) {
  return wl_resource_instance_of(seat, &wl_seat_interface, &SeatProtocol::kSeat)
             ? static_cast<Seat *>(wl_resource_get_user_data(seat))
             : nullptr;
}

void Seat::sendKey(std::uint32_t timeMs, std::uint32_t key, bool pressed) {
  if (!keyboardFocus_)
    return;
  const std::uint32_t serial = nextSerial();
  forClient(&keyboards_, keyboardFocus_->client(), [&](wl_resource *k) {
    wl_keyboard_send_key(k, serial, timeMs, key,
                         pressed ? WL_KEYBOARD_KEY_STATE_PRESSED
                                 : WL_KEYBOARD_KEY_STATE_RELEASED);
  });
  if (pressed)
    rememberPress(keyboardFocus_->client(), serial);
}

void Seat::setPointerFocus(Surface *surface, double x, double y) {
  if (surface == pointerFocus_)
    return;
  auto frame = [](wl_resource *p) {
    if (wl_resource_get_version(p) >= WL_POINTER_FRAME_SINCE_VERSION)
      wl_pointer_send_frame(p);
  };
  if (pointerFocus_) {
    const std::uint32_t serial = nextSerial();
    forClient(&pointers_, pointerFocus_->client(), [&](wl_resource *p) {
      wl_pointer_send_leave(p, serial, pointerFocus_->resource());
      frame(p);
    });
  }
  pointerFocus_ = surface;
  pointerX_ = x;
  pointerY_ = y;
  pointerFocusDestroying_ = surface ? surface->destroying.connect([this] {
    pointerFocus_ = nullptr;
    pointerFocusDestroying_.disconnect();
  })
                                    : Signal<>::Connection();
  if (!surface)
    return;
  pointerEnterSerial_ = nextSerial();
  forClient(&pointers_, surface->client(), [&](wl_resource *p) {
    wl_pointer_send_enter(p, pointerEnterSerial_, surface->resource(),
                          wl_fixed_from_double(x), wl_fixed_from_double(y));
    frame(p);
  });
}

void Seat::sendPointerMotion(std::uint32_t timeMs, double x, double y) {
  if (!pointerFocus_)
    return;
  pointerX_ = x;
  pointerY_ = y;
  forClient(&pointers_, pointerFocus_->client(), [&](wl_resource *p) {
    wl_pointer_send_motion(p, timeMs, wl_fixed_from_double(x),
                           wl_fixed_from_double(y));
  });
}

std::uint32_t Seat::sendPointerButton(std::uint32_t timeMs,
                                      std::uint32_t button, bool pressed) {
  if (!pointerFocus_)
    return 0;
  const std::uint32_t serial = nextSerial();
  forClient(&pointers_, pointerFocus_->client(), [&](wl_resource *p) {
    wl_pointer_send_button(p, serial, timeMs, button,
                           pressed ? WL_POINTER_BUTTON_STATE_PRESSED
                                   : WL_POINTER_BUTTON_STATE_RELEASED);
  });
  if (pressed)
    rememberPress(pointerFocus_->client(), serial);
  return serial;
}

void Seat::sendPointerAxis(std::uint32_t timeMs, Axis axis, double value,
                           std::int32_t discrete120, AxisSource source,
                           bool inverted, bool stop) {
  if (!pointerFocus_)
    return;
  const auto wlAxis = axis == Axis::Vertical
                          ? WL_POINTER_AXIS_VERTICAL_SCROLL
                          : WL_POINTER_AXIS_HORIZONTAL_SCROLL;
  forClient(&pointers_, pointerFocus_->client(), [&](wl_resource *p) {
    const int version = wl_resource_get_version(p);
    if (version >= WL_POINTER_AXIS_SOURCE_SINCE_VERSION)
      wl_pointer_send_axis_source(p, static_cast<std::uint32_t>(source));
    if (version >= WL_POINTER_AXIS_RELATIVE_DIRECTION_SINCE_VERSION)
      wl_pointer_send_axis_relative_direction(
          p, wlAxis,
          inverted ? WL_POINTER_AXIS_RELATIVE_DIRECTION_INVERTED
                   : WL_POINTER_AXIS_RELATIVE_DIRECTION_IDENTICAL);
    if (stop) {
      if (version >= WL_POINTER_AXIS_STOP_SINCE_VERSION)
        wl_pointer_send_axis_stop(p, timeMs, wlAxis);
      return;
    }
    if (discrete120 != 0) {
      if (version >= WL_POINTER_AXIS_VALUE120_SINCE_VERSION)
        wl_pointer_send_axis_value120(p, wlAxis, discrete120);
      else if (version >= WL_POINTER_AXIS_DISCRETE_SINCE_VERSION &&
               discrete120 % 120 == 0)
        wl_pointer_send_axis_discrete(p, wlAxis, discrete120 / 120);
    }
    wl_pointer_send_axis(p, timeMs, wlAxis, wl_fixed_from_double(value));
  });
}

void Seat::sendPointerFrame() {
  if (!pointerFocus_)
    return;
  forClient(&pointers_, pointerFocus_->client(), [](wl_resource *p) {
    if (wl_resource_get_version(p) >= WL_POINTER_FRAME_SINCE_VERSION)
      wl_pointer_send_frame(p);
  });
}

void Seat::sendTouchDown(std::uint32_t timeMs, std::int32_t id,
                         Surface &surface, double x, double y) {
  const std::uint32_t serial = nextSerial();
  TouchPoint point{id, &surface, {}};
  point.destroying = surface.destroying.connect([this, id] {
    for (TouchPoint &p : touchPoints_)
      if (p.id == id)
        p.surface = nullptr;
  });
  touchPoints_.push_back(std::move(point));
  forClient(&touches_, surface.client(), [&](wl_resource *t) {
    wl_touch_send_down(t, serial, timeMs, surface.resource(), id,
                       wl_fixed_from_double(x), wl_fixed_from_double(y));
  });
  rememberPress(surface.client(), serial);
}

void Seat::sendTouchMotion(std::uint32_t timeMs, std::int32_t id, double x,
                           double y) {
  auto it = std::ranges::find(touchPoints_, id, &TouchPoint::id);
  if (it == touchPoints_.end() || !it->surface)
    return;
  forClient(&touches_, it->surface->client(), [&](wl_resource *t) {
    wl_touch_send_motion(t, timeMs, id, wl_fixed_from_double(x),
                         wl_fixed_from_double(y));
  });
}

void Seat::sendTouchUp(std::uint32_t timeMs, std::int32_t id) {
  auto it = std::ranges::find(touchPoints_, id, &TouchPoint::id);
  if (it == touchPoints_.end())
    return;
  if (it->surface) {
    const std::uint32_t serial = nextSerial();
    forClient(&touches_, it->surface->client(),
              [&](wl_resource *t) { wl_touch_send_up(t, serial, timeMs, id); });
    touchFrame_.push_back(it->surface->client());
  }
  touchPoints_.erase(it);
}

void Seat::sendTouchFrame() {
  std::vector<wl_client *> clients = std::move(touchFrame_);
  touchFrame_.clear();
  for (const TouchPoint &point : touchPoints_)
    if (point.surface &&
        std::ranges::find(clients, point.surface->client()) == clients.end())
      clients.push_back(point.surface->client());
  for (wl_client *client : clients)
    forClient(&touches_, client,
              [](wl_resource *t) { wl_touch_send_frame(t); });
}

void Seat::sendTouchCancel() {
  for (const TouchPoint &point : touchPoints_)
    if (point.surface)
      forClient(&touches_, point.surface->client(),
                [](wl_resource *t) { wl_touch_send_cancel(t); });
  touchPoints_.clear();
}

} // namespace kwx::wayland
