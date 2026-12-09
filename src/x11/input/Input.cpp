#include "krakenwx/x11/input/Input.hpp"

#include "krakenwx/core/EventLoop.hpp"
#include "krakenwx/core/Log.hpp"
#include "krakenwx/x11/connection/Connection.hpp"

#include <xcb/xinput.h>
#define explicit explicit_
#include <xcb/xkb.h>
#undef explicit
#include <xkbcommon/xkbcommon-x11.h>

#include <algorithm>
#include <cstdlib>

namespace kwx::x11 {

namespace {

// Lock modifiers a grab must not depend on: Lock (Caps) and Mod2 (Num).
constexpr std::uint16_t lockVariants[] = {0, XCB_MOD_MASK_LOCK, XCB_MOD_MASK_2,
                                          XCB_MOD_MASK_LOCK | XCB_MOD_MASK_2};

template <typename Reply> struct Freed {
  Reply *reply;
  ~Freed() { std::free(reply); }
  Reply *operator->() const { return reply; }
  explicit operator bool() const { return reply; }
};

} // namespace

std::unique_ptr<Input> Input::create(Connection &connection) {
  std::unique_ptr<Input> self(new Input(connection));
  if (!self->init())
    return nullptr;
  return self;
}

Input::~Input() {
  beforeWait_.disconnect();
  events_.disconnect();
  xkb_state_unref(state_);
  xkb_keymap_unref(keymap_);
  xkb_context_unref(context_);
}

bool Input::init() {
  xcb_connection_t *c = connection_.native();
  const xcb_window_t root = connection_.screen()->root;
  Freed<xcb_input_xi_query_version_reply_t> xi{xcb_input_xi_query_version_reply(
      c, xcb_input_xi_query_version(c, 2, 2), nullptr)};
  if (!xi || xi->major_version < 2 ||
      (xi->major_version == 2 && xi->minor_version < 2)) {
    logCritical("x11: XInput 2.2 is missing");
    return false;
  }
  inputOpcode_ = xcb_get_extension_data(c, &xcb_input_id)->major_opcode;
  if (!xkb_x11_setup_xkb_extension(c, 1, 0,
                                   XKB_X11_SETUP_XKB_EXTENSION_NO_FLAGS,
                                   nullptr, nullptr, &xkbEvent_, nullptr))
    return false;
  keyboard_ = xkb_x11_get_core_keyboard_device_id(c);
  context_ = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
  readKeymap();
  if (!keymap_)
    return false;
  const std::uint16_t xkbEvents = XCB_XKB_EVENT_TYPE_NEW_KEYBOARD_NOTIFY |
                                  XCB_XKB_EVENT_TYPE_MAP_NOTIFY |
                                  XCB_XKB_EVENT_TYPE_STATE_NOTIFY;
  xcb_xkb_select_events(c, static_cast<xcb_xkb_device_spec_t>(keyboard_),
                        xkbEvents, 0, xkbEvents, 0, 0, nullptr);

  // Raw events reach the root whoever has the pointer or a grab.
  struct {
    xcb_input_event_mask_t head;
    std::uint32_t mask;
  } raw{{XCB_INPUT_DEVICE_ALL_MASTER, 1},
        XCB_INPUT_XI_EVENT_MASK_RAW_MOTION |
            XCB_INPUT_XI_EVENT_MASK_RAW_BUTTON_PRESS |
            XCB_INPUT_XI_EVENT_MASK_RAW_BUTTON_RELEASE},
      hierarchy{{XCB_INPUT_DEVICE_ALL, 1}, XCB_INPUT_XI_EVENT_MASK_HIERARCHY};
  xcb_input_xi_select_events(c, root, 1, &raw.head);
  xcb_input_xi_select_events(c, root, 1, &hierarchy.head);
  floatAtom_ = atom("FLOAT");

  events_ = connection_.event.connect(
      [this](const xcb_generic_event_t &e) { handle(e); });
  // Raw motion has no position: it is read once per batch of events.
  beforeWait_ = connection_.loop().beforeWait.connect([this] {
    if (pointerDirty_)
      readPointer();
  });
  readPointer();
  return true;
}

void Input::readKeymap() {
  xcb_connection_t *c = connection_.native();
  xkb_keymap *keymap = xkb_x11_keymap_new_from_device(
      context_, c, keyboard_, XKB_KEYMAP_COMPILE_NO_FLAGS);
  if (!keymap)
    return;
  xkb_state *state = xkb_x11_state_new_from_device(keymap, c, keyboard_);
  if (!state) {
    xkb_keymap_unref(keymap);
    return;
  }
  xkb_state_unref(state_);
  xkb_keymap_unref(keymap_);
  keymap_ = keymap;
  state_ = state;
}

void Input::readPointer() {
  pointerDirty_ = false;
  xcb_connection_t *c = connection_.native();
  Freed<xcb_query_pointer_reply_t> pointer{xcb_query_pointer_reply(
      c, xcb_query_pointer(c, connection_.screen()->root), nullptr)};
  if (!pointer ||
      (pointer->root_x == pointerX_ && pointer->root_y == pointerY_))
    return;
  pointerX_ = pointer->root_x;
  pointerY_ = pointer->root_y;
  pointerMoved.emit();
}

void Input::handle(const xcb_generic_event_t &event) {
  const std::uint8_t type = event.response_type & 0x7f;
  if (type == xkbEvent_) {
    const auto &xkb =
        reinterpret_cast<const xcb_xkb_state_notify_event_t &>(event);
    if (xkb.deviceID != keyboard_)
      return;
    if (xkb.xkbType == XCB_XKB_STATE_NOTIFY) {
      xkb_state_update_mask(state_, xkb.baseMods, xkb.latchedMods,
                            xkb.lockedMods,
                            static_cast<xkb_layout_index_t>(xkb.baseGroup),
                            static_cast<xkb_layout_index_t>(xkb.latchedGroup),
                            static_cast<xkb_layout_index_t>(xkb.lockedGroup));
      modifiersChanged.emit();
    } else if (xkb.xkbType == XCB_XKB_NEW_KEYBOARD_NOTIFY ||
               xkb.xkbType == XCB_XKB_MAP_NOTIFY) {
      readKeymap();
      keymapChanged.emit();
    }
    return;
  }
  if (type == XCB_KEY_PRESS || type == XCB_KEY_RELEASE) {
    // Only grabbed keys reach the root.
    const auto &key = reinterpret_cast<const xcb_key_press_event_t &>(event);
    boundKey.emit(key.time, key.detail - 8u, type == XCB_KEY_PRESS);
    return;
  }
  if (type == XCB_MAPPING_NOTIFY) {
    readKeymap();
    return;
  }
  if (type != XCB_GE_GENERIC)
    return;
  const auto &generic = reinterpret_cast<const xcb_ge_generic_event_t &>(event);
  if (generic.extension != inputOpcode_)
    return;
  switch (generic.event_type) {
  case XCB_INPUT_RAW_MOTION:
    pointerDirty_ = true;
    break;
  case XCB_INPUT_RAW_BUTTON_PRESS:
  case XCB_INPUT_RAW_BUTTON_RELEASE: {
    const auto &raw =
        reinterpret_cast<const xcb_input_raw_button_press_event_t &>(event);
    // X buttons 4-7 are scrolling.
    static constexpr std::uint32_t buttons[] = {0, 0x110, 0x112, 0x111};
    std::uint32_t button = 0;
    if (raw.detail < 4)
      button = buttons[raw.detail];
    else if (raw.detail >= 8)
      button = 0x113 + (raw.detail - 8);
    if (button)
      pointerButton.emit(raw.time, button,
                         generic.event_type == XCB_INPUT_RAW_BUTTON_PRESS);
    break;
  }
  case XCB_INPUT_HIERARCHY:
    devicesChanged.emit();
    break;
  default:
    break;
  }
}

std::vector<xcb_keycode_t> Input::keycodes(std::uint32_t keysym) const {
  std::vector<xcb_keycode_t> result;
  const xkb_keycode_t min = xkb_keymap_min_keycode(keymap_);
  const xkb_keycode_t max = xkb_keymap_max_keycode(keymap_);
  for (xkb_keycode_t code = min; code <= max && code < 256; ++code) {
    const xkb_layout_index_t layouts =
        xkb_keymap_num_layouts_for_key(keymap_, code);
    for (xkb_layout_index_t layout = 0; layout < layouts; ++layout) {
      const xkb_level_index_t levels =
          xkb_keymap_num_levels_for_key(keymap_, code, layout);
      for (xkb_level_index_t level = 0; level < levels; ++level) {
        const xkb_keysym_t *syms = nullptr;
        const int count = xkb_keymap_key_get_syms_by_level(
            keymap_, code, layout, level, &syms);
        for (int i = 0; i < count; ++i)
          if (syms[i] == keysym &&
              std::ranges::find(result, static_cast<xcb_keycode_t>(code)) ==
                  result.end())
            result.push_back(static_cast<xcb_keycode_t>(code));
      }
    }
  }
  return result;
}

bool Input::grabKey(std::uint32_t keysym, std::uint16_t modifiers) {
  xcb_connection_t *c = connection_.native();
  const auto codes = keycodes(keysym);
  if (codes.empty())
    return false;
  bool granted = true;
  for (const xcb_keycode_t code : codes)
    for (const std::uint16_t lock : lockVariants)
      if (xcb_generic_error_t *error = xcb_request_check(
              c, xcb_grab_key_checked(
                     c, 0, connection_.screen()->root, modifiers | lock, code,
                     XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC))) {
        std::free(error);
        granted = false;
      }
  if (!granted)
    ungrabKey(keysym, modifiers);
  return granted;
}

void Input::ungrabKey(std::uint32_t keysym, std::uint16_t modifiers) {
  xcb_connection_t *c = connection_.native();
  for (const xcb_keycode_t code : keycodes(keysym))
    for (const std::uint16_t lock : lockVariants)
      xcb_ungrab_key(c, code, connection_.screen()->root, modifiers | lock);
}

std::vector<Input::Device> Input::devices() const {
  xcb_connection_t *c = connection_.native();
  std::vector<Device> result;
  Freed<xcb_input_xi_query_device_reply_t> reply{
      xcb_input_xi_query_device_reply(
          c, xcb_input_xi_query_device(c, XCB_INPUT_DEVICE_ALL), nullptr)};
  if (!reply)
    return result;
  const xcb_atom_t tapping = atom("libinput Tapping Enabled");
  const auto taps = [&](xcb_input_device_id_t device) {
    if (!tapping)
      return false;
    Freed<xcb_input_xi_list_properties_reply_t> list{
        xcb_input_xi_list_properties_reply(
            c, xcb_input_xi_list_properties(c, device), nullptr)};
    if (!list)
      return false;
    const xcb_atom_t *names =
        xcb_input_xi_list_properties_properties(list.reply);
    return std::find(names, names + list.reply->num_properties, tapping) !=
           names + list.reply->num_properties;
  };
  for (auto it = xcb_input_xi_query_device_infos_iterator(reply.reply); it.rem;
       xcb_input_xi_device_info_next(&it)) {
    const xcb_input_xi_device_info_t &info = *it.data;
    const bool pointer = info.type == XCB_INPUT_DEVICE_TYPE_SLAVE_POINTER;
    const bool keyboard = info.type == XCB_INPUT_DEVICE_TYPE_SLAVE_KEYBOARD;
    if (!pointer && !keyboard)
      continue;
    result.push_back(
        {info.deviceid,
         std::string(xcb_input_xi_device_info_name(it.data),
                     static_cast<std::size_t>(
                         xcb_input_xi_device_info_name_length(it.data))),
         pointer, keyboard, pointer && taps(info.deviceid)});
  }
  return result;
}

xcb_atom_t Input::atom(std::string_view name) const {
  xcb_connection_t *c = connection_.native();
  Freed<xcb_intern_atom_reply_t> reply{xcb_intern_atom_reply(
      c,
      xcb_intern_atom(c, 1, static_cast<std::uint16_t>(name.size()),
                      name.data()),
      nullptr)};
  return reply ? reply->atom : xcb_atom_t{XCB_ATOM_NONE};
}

bool Input::setProperty(int device, std::string_view property,
                        std::span<const float> values) {
  return setProperty(device, property, floatAtom_, 32, values.data(),
                     static_cast<std::uint32_t>(values.size()));
}

bool Input::setProperty(int device, std::string_view property,
                        std::span<const std::uint8_t> values) {
  return setProperty(device, property, XCB_ATOM_INTEGER, 8, values.data(),
                     static_cast<std::uint32_t>(values.size()));
}

bool Input::setProperty(int device, std::string_view property, xcb_atom_t type,
                        std::uint8_t format, const void *data,
                        std::uint32_t count) {
  xcb_connection_t *c = connection_.native();
  const xcb_atom_t name = atom(property);
  if (!name || !type)
    return false;
  const auto id = static_cast<xcb_input_device_id_t>(device);
  // Only what the driver has, in its type and length.
  Freed<xcb_input_xi_get_property_reply_t> current{
      xcb_input_xi_get_property_reply(
          c, xcb_input_xi_get_property(c, id, 0, name, XCB_ATOM_ANY, 0, 64),
          nullptr)};
  if (!current || current->type != type || current->format != format ||
      current->num_items != count)
    return false;
  xcb_generic_error_t *error = xcb_request_check(
      c, xcb_input_xi_change_property_checked(c, id, XCB_PROP_MODE_REPLACE,
                                              format, name, type, count, data));
  std::free(error);
  return !error;
}

} // namespace kwx::x11
