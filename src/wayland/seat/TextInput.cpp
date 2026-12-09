#include "krakenwx/wayland/seat/TextInput.hpp"

#include "wayland/Resources.hpp"

#include "input-method-unstable-v2-protocol.h"
#include "text-input-unstable-v3-protocol.h"
#include "virtual-keyboard-unstable-v1-protocol.h"

#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <cstring>

namespace kwx::wayland {

namespace {

template <typename T> T *data(wl_resource *resource) {
  return static_cast<T *>(wl_resource_get_user_data(resource));
}

void bindManager(wl_client *client, void *manager, const wl_interface *iface,
                 const void *impl, std::uint32_t version, std::uint32_t id,
                 wl_list *list) {
  wl_resource *resource =
      wl_resource_create(client, iface, static_cast<int>(version), id);
  if (!resource) {
    wl_client_post_no_memory(client);
    return;
  }
  wl_resource_set_implementation(resource, impl, manager, unlink);
  wl_list_insert(list, wl_resource_get_link(resource));
}

wl_resource *create(wl_client *client, wl_resource *parent,
                    const wl_interface *iface, std::uint32_t id) {
  wl_resource *resource =
      wl_resource_create(client, iface, wl_resource_get_version(parent), id);
  if (!resource)
    wl_client_post_no_memory(client);
  return resource;
}

std::uint32_t nextSerial(wl_resource *resource) {
  return wl_display_next_serial(
      wl_client_get_display(wl_resource_get_client(resource)));
}

} // namespace

struct TextInputProtocol {
  // zwp_text_input_v3.
  static constexpr struct zwp_text_input_v3_interface kText = {
      .destroy = destroyResource,
      .enable =
          [](wl_client *, wl_resource *resource) {
            if (auto *t = data<TextInput>(resource)) {
              t->pendingEnabled_ = true;
              t->pending_ = {};
            }
          },
      .disable =
          [](wl_client *, wl_resource *resource) {
            if (auto *t = data<TextInput>(resource))
              t->pendingEnabled_ = false;
          },
      .set_surrounding_text =
          [](wl_client *, wl_resource *resource, const char *text,
             std::int32_t cursor, std::int32_t anchor) {
            if (auto *t = data<TextInput>(resource)) {
              t->pending_.surroundingText = text;
              t->pending_.cursor = static_cast<std::uint32_t>(cursor);
              t->pending_.anchor = static_cast<std::uint32_t>(anchor);
            }
          },
      .set_text_change_cause =
          [](wl_client *, wl_resource *resource, std::uint32_t cause) {
            if (auto *t = data<TextInput>(resource))
              t->pending_.changeCause = cause;
          },
      .set_content_type =
          [](wl_client *, wl_resource *resource, std::uint32_t hint,
             std::uint32_t purpose) {
            if (auto *t = data<TextInput>(resource))
              t->pending_.contentType = {hint, purpose};
          },
      .set_cursor_rectangle =
          [](wl_client *, wl_resource *resource, std::int32_t x, std::int32_t y,
             std::int32_t width, std::int32_t height) {
            if (auto *t = data<TextInput>(resource))
              t->pending_.cursorRectangle = Rect(x, y, width, height);
          },
      .commit =
          [](wl_client *, wl_resource *resource) {
            auto *t = data<TextInput>(resource);
            if (!t)
              return;
            ++t->commits_;
            t->current_ = t->pending_;
            if (t->enabled_ != t->pendingEnabled_) {
              t->enabled_ = t->pendingEnabled_;
              t->enabledChanged.emit();
            } else if (t->enabled_) {
              t->committed.emit();
            }
          },
#ifdef ZWP_TEXT_INPUT_V3_SHOW_INPUT_PANEL_SINCE_VERSION
      // Version 2 requests; the global is version 1.
      .set_available_actions = nullptr,
      .show_input_panel = nullptr,
      .hide_input_panel = nullptr,
#endif
  };

  static constexpr struct zwp_text_input_manager_v3_interface kTextManager = {
      .destroy = destroyResource,
      .get_text_input =
          [](wl_client *client, wl_resource *resource, std::uint32_t id,
             wl_resource *seatResource) {
            auto *manager = data<TextInputManager>(resource);
            wl_resource *r =
                create(client, resource, &zwp_text_input_v3_interface, id);
            if (!r)
              return;
            Seat *seat = Seat::from(seatResource);
            if (!manager || !seat) {
              wl_resource_set_implementation(r, &kText, nullptr, nullptr);
              return;
            }
            manager->newTextInput.emit(*new TextInput(*seat, r));
          },
  };

  // zwp_input_method_v2 and its objects.
  static constexpr struct zwp_input_popup_surface_v2_interface kPopup = {
      .destroy = destroyResource,
  };

  static constexpr struct zwp_input_method_keyboard_grab_v2_interface kGrab = {
      .release = destroyResource,
  };

  static constexpr struct zwp_input_method_v2_interface kMethod = {
      .commit_string =
          [](wl_client *, wl_resource *resource, const char *text) {
            if (auto *m = data<InputMethod>(resource))
              m->pending_.commitString = text;
          },
      .set_preedit_string =
          [](wl_client *, wl_resource *resource, const char *text,
             std::int32_t begin, std::int32_t end) {
            if (auto *m = data<InputMethod>(resource)) {
              m->pending_.preedit = text;
              m->pending_.preeditBegin = begin;
              m->pending_.preeditEnd = end;
            }
          },
      .delete_surrounding_text =
          [](wl_client *, wl_resource *resource, std::uint32_t before,
             std::uint32_t after) {
            if (auto *m = data<InputMethod>(resource)) {
              m->pending_.deleteBefore = before;
              m->pending_.deleteAfter = after;
            }
          },
      .commit =
          [](wl_client *, wl_resource *resource, std::uint32_t) {
            if (auto *m = data<InputMethod>(resource)) {
              m->current_ = std::exchange(m->pending_, {});
              m->committed.emit();
            }
          },
      .get_input_popup_surface =
          [](wl_client *client, wl_resource *resource, std::uint32_t id,
             wl_resource *surfaceResource) {
            auto *m = data<InputMethod>(resource);
            wl_resource *r = create(client, resource,
                                    &zwp_input_popup_surface_v2_interface, id);
            if (!r)
              return;
            Surface *surface = Surface::from(surfaceResource);
            if (!m) {
              wl_resource_set_implementation(r, &kPopup, nullptr, nullptr);
              return;
            }
            std::unique_ptr<InputPopup> role(new InputPopup(*m, *surface, r));
            InputPopup *popup = role.get();
            if (!surface->setRole(std::move(role), resource, 0))
              return;
            m->popups_.push_back(popup);
            m->newPopup.emit(*popup);
          },
      .grab_keyboard =
          [](wl_client *client, wl_resource *resource, std::uint32_t id) {
            auto *m = data<InputMethod>(resource);
            wl_resource *r =
                create(client, resource,
                       &zwp_input_method_keyboard_grab_v2_interface, id);
            if (!r)
              return;
            if (!m || m->grab_) {
              wl_resource_set_implementation(r, &kGrab, nullptr, nullptr);
              return;
            }
            m->grab_ = new KeyboardGrab(*m, r);
            m->newKeyboardGrab.emit(*m->grab_);
          },
      .destroy = destroyResource,
  };

  static constexpr struct zwp_input_method_manager_v2_interface kMethodManager =
      {
          .get_input_method =
              [](wl_client *client, wl_resource *resource,
                 wl_resource *seatResource, std::uint32_t id) {
                auto *manager = data<InputMethodManager>(resource);
                wl_resource *r = create(client, resource,
                                        &zwp_input_method_v2_interface, id);
                if (!r)
                  return;
                Seat *seat = Seat::from(seatResource);
                if (!manager || !seat) {
                  wl_resource_set_implementation(r, &kMethod, nullptr, nullptr);
                  zwp_input_method_v2_send_unavailable(r);
                  return;
                }
                manager->newInputMethod.emit(*new InputMethod(*seat, r));
              },
          .destroy = destroyResource,
  };

  // zwp_virtual_keyboard_v1.
  static bool needKeymap(wl_resource *resource, VirtualKeyboard *k) {
    if (k && !k->hasKeymap_) {
      wl_resource_post_error(resource, ZWP_VIRTUAL_KEYBOARD_V1_ERROR_NO_KEYMAP,
                             "no keymap was set");
      return false;
    }
    return k != nullptr;
  }

  static constexpr struct zwp_virtual_keyboard_v1_interface kVirtual = {
      .keymap =
          [](wl_client *, wl_resource *resource, std::uint32_t format,
             std::int32_t fd, std::uint32_t size) {
            UniqueFd keymap(fd);
            auto *k = data<VirtualKeyboard>(resource);
            if (!k || format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 || !size)
              return;
            void *map = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
            if (map == MAP_FAILED)
              return;
            const char *text = static_cast<const char *>(map);
            k->hasKeymap_ |= k->keyboard_.setKeymapText(
                std::string_view(text, strnlen(text, size)));
            munmap(map, size);
          },
      .key =
          [](wl_client *, wl_resource *resource, std::uint32_t time,
             std::uint32_t key, std::uint32_t state) {
            auto *k = data<VirtualKeyboard>(resource);
            if (!needKeymap(resource, k))
              return;
            const bool pressed = state == WL_KEYBOARD_KEY_STATE_PRESSED;
            k->keyboard_.key(key, pressed);
            k->key.emit(time, key, pressed);
          },
      .modifiers =
          [](wl_client *, wl_resource *resource, std::uint32_t depressed,
             std::uint32_t latched, std::uint32_t locked, std::uint32_t group) {
            auto *k = data<VirtualKeyboard>(resource);
            if (!needKeymap(resource, k))
              return;
            k->keyboard_.setModifiers({depressed, latched, locked, group});
            k->modifiers.emit();
          },
      .destroy = destroyResource,
  };

  static constexpr struct zwp_virtual_keyboard_manager_v1_interface
      kVirtualManager = {
          .create_virtual_keyboard =
              [](wl_client *client, wl_resource *resource,
                 wl_resource *seatResource, std::uint32_t id) {
                auto *manager = data<VirtualKeyboardManager>(resource);
                wl_resource *r = create(client, resource,
                                        &zwp_virtual_keyboard_v1_interface, id);
                if (!r)
                  return;
                Seat *seat = Seat::from(seatResource);
                if (!manager || !seat) {
                  wl_resource_set_implementation(r, &kVirtual, nullptr,
                                                 nullptr);
                  return;
                }
                manager->newVirtualKeyboard.emit(
                    *new VirtualKeyboard(*seat, r));
              },
  };
};

// An object owned by its resource and made inert when its seat goes.
template <typename T>
void own(T *self, wl_resource *resource, const void *impl, Seat &seat,
         Signal<>::Connection &seatDestroying) {
  wl_resource_set_implementation(resource, impl, self,
                                 [](wl_resource *r) { delete data<T>(r); });
  seatDestroying = seat.destroying.connect([self, resource] {
    wl_resource_set_user_data(resource, nullptr);
    delete self;
  });
}

TextInput::TextInput(Seat &seat, wl_resource *resource)
    : seat_(seat), resource_(resource) {
  own(this, resource, &TextInputProtocol::kText, seat, seatDestroying_);
}

TextInput::~TextInput() { destroying.emit(); }

wl_client *TextInput::client() const {
  return wl_resource_get_client(resource_);
}

void TextInput::sendEnter(Surface &surface) {
  if (focus_ == &surface)
    return;
  sendLeave();
  focus_ = &surface;
  focusDestroying_ = surface.destroying.connect([this] {
    focus_ = nullptr;
    focusDestroying_.disconnect();
  });
  zwp_text_input_v3_send_enter(resource_, surface.resource());
}

void TextInput::sendLeave() {
  if (!focus_)
    return;
  zwp_text_input_v3_send_leave(resource_, focus_->resource());
  focus_ = nullptr;
  focusDestroying_.disconnect();
}

void TextInput::sendPreedit(const std::optional<std::string> &text,
                            std::int32_t begin, std::int32_t end) {
  zwp_text_input_v3_send_preedit_string(
      resource_, text ? text->c_str() : nullptr, begin, end);
}

void TextInput::sendCommitString(const std::string &text) {
  zwp_text_input_v3_send_commit_string(resource_, text.c_str());
}

void TextInput::sendDeleteSurrounding(std::uint32_t before,
                                      std::uint32_t after) {
  zwp_text_input_v3_send_delete_surrounding_text(resource_, before, after);
}

void TextInput::sendDone() { zwp_text_input_v3_send_done(resource_, commits_); }

InputPopup::InputPopup(InputMethod &method, Surface &surface,
                       wl_resource *resource)
    : method_(&method), surface_(surface), resource_(resource) {
  wl_resource_set_implementation(resource, &TextInputProtocol::kPopup, this,
                                 [](wl_resource *r) {
                                   if (auto *popup = data<InputPopup>(r)) {
                                     popup->resource_ = nullptr;
                                     popup->surface_.resetRole();
                                   }
                                 });
}

InputPopup::~InputPopup() {
  destroying.emit();
  if (method_)
    std::erase(method_->popups_, this);
  if (resource_)
    wl_resource_set_user_data(resource_, nullptr);
}

void InputPopup::sendTextInputRectangle(const Rect &rect) {
  if (resource_)
    zwp_input_popup_surface_v2_send_text_input_rectangle(
        resource_, rect.x(), rect.y(), rect.width(), rect.height());
}

KeyboardGrab::KeyboardGrab(InputMethod &method, wl_resource *resource)
    : method_(method), resource_(resource) {
  wl_resource_set_implementation(
      resource, &TextInputProtocol::kGrab, this,
      [](wl_resource *r) { delete data<KeyboardGrab>(r); });
}

KeyboardGrab::~KeyboardGrab() {
  destroying.emit();
  if (method_.grab_ == this)
    method_.grab_ = nullptr;
}

void KeyboardGrab::sendKeymap(const Keyboard &keyboard) {
  zwp_input_method_keyboard_grab_v2_send_keymap(
      resource_, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, keyboard.keymapFd(),
      keyboard.keymapSize());
}

void KeyboardGrab::sendKey(std::uint32_t timeMs, std::uint32_t key,
                           bool pressed) {
  zwp_input_method_keyboard_grab_v2_send_key(
      resource_, nextSerial(resource_), timeMs, key,
      pressed ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED);
}

void KeyboardGrab::sendModifiers(const Modifiers &m) {
  zwp_input_method_keyboard_grab_v2_send_modifiers(
      resource_, nextSerial(resource_), m.depressed, m.latched, m.locked,
      m.group);
}

void KeyboardGrab::sendRepeatInfo(int rate, int delay) {
  zwp_input_method_keyboard_grab_v2_send_repeat_info(resource_, rate, delay);
}

InputMethod::InputMethod(Seat &seat, wl_resource *resource)
    : seat_(seat), resource_(resource) {
  own(this, resource, &TextInputProtocol::kMethod, seat, seatDestroying_);
}

InputMethod::~InputMethod() {
  destroying.emit();
  for (InputPopup *popup : popups_)
    popup->method_ = nullptr;
  if (grab_) {
    wl_resource_set_user_data(grab_->resource_, nullptr);
    delete grab_;
  }
}

wl_client *InputMethod::client() const {
  return wl_resource_get_client(resource_);
}

void InputMethod::sendActivate() {
  zwp_input_method_v2_send_activate(resource_);
}

void InputMethod::sendDeactivate() {
  zwp_input_method_v2_send_deactivate(resource_);
}

void InputMethod::sendState(const TextInputState &state) {
  if (state.surroundingText)
    zwp_input_method_v2_send_surrounding_text(
        resource_, state.surroundingText->c_str(), state.cursor, state.anchor);
  zwp_input_method_v2_send_text_change_cause(resource_, state.changeCause);
  if (state.contentType)
    zwp_input_method_v2_send_content_type(resource_, state.contentType->first,
                                          state.contentType->second);
}

void InputMethod::sendDone() {
  ++dones_;
  zwp_input_method_v2_send_done(resource_);
}

void InputMethod::sendUnavailable() {
  zwp_input_method_v2_send_unavailable(resource_);
}

VirtualKeyboard::VirtualKeyboard(Seat &seat, wl_resource *resource)
    : seat_(seat), resource_(resource) {
  own(this, resource, &TextInputProtocol::kVirtual, seat, seatDestroying_);
}

VirtualKeyboard::~VirtualKeyboard() { destroying.emit(); }

wl_client *VirtualKeyboard::client() const {
  return wl_resource_get_client(resource_);
}

#define KWX_MANAGER(Class, iface, impl, version)                               \
  Class::Class(wl_display *display) {                                          \
    wl_list_init(&resources_);                                                 \
    global_ = wl_global_create(                                                \
        display, &iface, version, this,                                        \
        [](wl_client *client, void *data, std::uint32_t v, std::uint32_t id) { \
          bindManager(client, data, &iface, &TextInputProtocol::impl, v, id,   \
                      &static_cast<Class *>(data)->resources_);                \
        });                                                                    \
  }                                                                            \
  std::unique_ptr<Class> Class::create(Display &display) {                     \
    std::unique_ptr<Class> self(new Class(display.native()));                  \
    return self->global_ ? std::move(self) : nullptr;                          \
  }                                                                            \
  Class::~Class() {                                                            \
    detach(&resources_);                                                       \
    wl_global_destroy(global_);                                                \
  }

KWX_MANAGER(TextInputManager, zwp_text_input_manager_v3_interface, kTextManager,
            1)
KWX_MANAGER(InputMethodManager, zwp_input_method_manager_v2_interface,
            kMethodManager, 1)
KWX_MANAGER(VirtualKeyboardManager, zwp_virtual_keyboard_manager_v1_interface,
            kVirtualManager, 1)

#undef KWX_MANAGER

TextInputRelay::TextInputRelay(Seat &seat, TextInputManager &texts,
                               InputMethodManager &methods)
    : seat_(seat) {
  newText_ = texts.newTextInput.connect([this](TextInput &text) {
    if (&text.seat() == &seat_)
      add(text);
  });
  newMethod_ = methods.newInputMethod.connect([this](InputMethod &method) {
    if (&method.seat() != &seat_)
      return;
    if (method_) {
      method.sendUnavailable();
      return;
    }
    method_ = &method;
    methodConnections_.push_back(method.committed.connect([this] {
      if (!active_)
        return;
      const InputMethodState &s = method_->current();
      if (s.preedit)
        active_->sendPreedit(s.preedit, s.preeditBegin, s.preeditEnd);
      if (s.commitString)
        active_->sendCommitString(*s.commitString);
      if (s.deleteBefore || s.deleteAfter)
        active_->sendDeleteSurrounding(s.deleteBefore, s.deleteAfter);
      active_->sendDone();
    }));
    methodConnections_.push_back(method.destroying.connect([this] {
      method_ = nullptr;
      methodConnections_.clear();
      methodPopup_.disconnect();
      methodGrab_.disconnect();
    }));
    methodPopup_ = method.newPopup.connect([this](InputPopup &popup) {
      newPopup.emit(popup);
      placePopups();
    });
    methodGrab_ = method.newKeyboardGrab.connect([this](KeyboardGrab &grab) {
      const Keyboard &keyboard = seat_.keyboard();
      grab.sendKeymap(keyboard);
      grab.sendRepeatInfo(keyboard.repeatRate(), keyboard.repeatDelay());
      grab.sendModifiers(keyboard.modifiers());
    });
    if (active_)
      sync(*active_, true);
  });
  focusChanged_ = seat.keyboardFocusChanged.connect(
      [this] { focus(seat_.keyboardFocus()); });
}

TextInputRelay::~TextInputRelay() = default;

void TextInputRelay::add(TextInput &text) {
  auto tracked = std::make_unique<Tracked>();
  tracked->text = &text;
  tracked->enabledChanged = text.enabledChanged.connect([this, &text] {
    if (text.enabled() && text.focus())
      sync(text, true);
    else
      deactivate(text);
  });
  tracked->committed = text.committed.connect([this, &text] {
    if (active_ == &text)
      sync(text, false);
  });
  tracked->destroying = text.destroying.connect([this, &text] {
    deactivate(text);
    std::erase_if(texts_, [&](const auto &t) { return t->text == &text; });
  });
  texts_.push_back(std::move(tracked));
  Surface *focus = seat_.keyboardFocus();
  if (focus && focus->client() == text.client())
    text.sendEnter(*focus);
}

void TextInputRelay::focus(Surface *surface) {
  for (const auto &tracked : texts_) {
    TextInput &text = *tracked->text;
    if (text.focus() && text.focus() != surface) {
      deactivate(text);
      text.sendLeave();
    }
    if (surface && surface->client() == text.client() &&
        text.focus() != surface) {
      text.sendEnter(*surface);
      if (text.enabled())
        sync(text, true);
    }
  }
}

void TextInputRelay::sync(TextInput &text, bool activate) {
  if (activate)
    active_ = &text;
  if (!method_)
    return;
  if (activate)
    method_->sendActivate();
  method_->sendState(text.current());
  method_->sendDone();
  placePopups();
}

void TextInputRelay::deactivate(TextInput &text) {
  if (active_ != &text)
    return;
  active_ = nullptr;
  if (method_) {
    method_->sendDeactivate();
    method_->sendDone();
  }
}

void TextInputRelay::placePopups() {
  if (!method_ || !active_ || !active_->current().cursorRectangle)
    return;
  for (InputPopup *popup : method_->popups())
    popup->sendTextInputRectangle(*active_->current().cursorRectangle);
}

} // namespace kwx::wayland
