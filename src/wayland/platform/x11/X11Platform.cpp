#include "krakenwx/wayland/platform/x11/X11Platform.hpp"

#include "krakenwx/core/Log.hpp"
#include "krakenwx/gfx/Device.hpp"
#include "krakenwx/xproto/Present.hpp"

#include <linux/input-event-codes.h>
#include <xcb/dri3.h>
#include <xcb/present.h>
#include <xcb/xcb.h>
#include <xcb/xfixes.h>
#include <xcb/xinput.h>
#define explicit explicit_
#include <xcb/xkb.h>
#undef explicit
#include <xkbcommon/xkbcommon-x11.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace kwx::wayland::nested {

namespace {

template <typename Reply> struct Freed {
  Reply *reply;
  ~Freed() { std::free(reply); }
  Reply *operator->() const { return reply; }
  explicit operator bool() const { return reply; }
};

template <typename Reply> Freed<Reply> owned(Reply *reply) { return {reply}; }

double fixed(xcb_input_fp1616_t value) { return value / 65536.0; }

} // namespace

// A window of the X server.
class X11Output final : public wayland::Output {
public:
  X11Output(X11Platform &platform, int number, int width, int height,
            bool fullscreen);
  ~X11Output() override;

  bool test(const OutputState &state) override;
  bool commit(const OutputState &state) override;
  void scheduleFrame() override { target_->requestFrame(); }

  std::uint32_t window() const { return window_; }
  xproto::PresentTarget &target() { return *target_; }
  void configured(int width, int height);

private:
  X11Platform &platform_;
  xcb_connection_t *connection_;
  std::uint32_t window_;
  std::unique_ptr<xproto::PresentTarget> target_;
  Signal<const xproto::PresentTarget::Completion &>::Connection completed_;
  Signal<>::Connection framed_;
};

X11Output::X11Output(X11Platform &platform, int number, int width, int height,
                     bool fullscreen)
    : platform_(platform), connection_(platform.connection_),
      window_(xcb_generate_id(connection_)) {
  name_ = "X11-" + std::to_string(number);
  description_ = "X11 window " + std::to_string(number);
  make_ = "KrakenWX";
  model_ = "X11";
  modes_ = {{width, height, 60000, true}};
  formats_ = platform.formats_;
  capabilities_.tearing = true;
  const std::uint32_t values[] = {XCB_EVENT_MASK_STRUCTURE_NOTIFY,
                                  platform.cursor_};
  xcb_create_window(connection_, platform.depth_, window_, platform.root_, 0, 0,
                    static_cast<std::uint16_t>(width),
                    static_cast<std::uint16_t>(height), 0,
                    XCB_WINDOW_CLASS_INPUT_OUTPUT, platform.visual_,
                    XCB_CW_EVENT_MASK | XCB_CW_CURSOR, values);
  const std::string title = "KrakenWX - " + name_;
  xcb_change_property(connection_, XCB_PROP_MODE_REPLACE, window_,
                      platform.netWmName_, platform.utf8String_, 8,
                      static_cast<std::uint32_t>(title.size()), title.data());
  xcb_change_property(connection_, XCB_PROP_MODE_REPLACE, window_,
                      XCB_ATOM_WM_NAME, XCB_ATOM_STRING, 8,
                      static_cast<std::uint32_t>(title.size()), title.data());
  xcb_change_property(connection_, XCB_PROP_MODE_REPLACE, window_,
                      platform.protocols_, XCB_ATOM_ATOM, 32, 1,
                      &platform.deleteWindow_);
  struct {
    xcb_input_event_mask_t head;
    std::uint32_t mask;
  } input{{XCB_INPUT_DEVICE_ALL_MASTER, 1},
          XCB_INPUT_XI_EVENT_MASK_KEY_PRESS |
              XCB_INPUT_XI_EVENT_MASK_KEY_RELEASE |
              XCB_INPUT_XI_EVENT_MASK_BUTTON_PRESS |
              XCB_INPUT_XI_EVENT_MASK_BUTTON_RELEASE |
              XCB_INPUT_XI_EVENT_MASK_MOTION | XCB_INPUT_XI_EVENT_MASK_ENTER |
              XCB_INPUT_XI_EVENT_MASK_LEAVE};
  xcb_input_xi_select_events(connection_, window_, 1, &input.head);
  target_ = std::make_unique<xproto::PresentTarget>(connection_, platform.loop_,
                                                    window_, platform.depth_);
  completed_ = target_->completed.connect(
      [this](const xproto::PresentTarget::Completion &c) {
        Presentation p;
        p.when = anim::Time(std::chrono::microseconds(c.microseconds));
        p.sequence = c.msc;
        p.presented = c.presented;
        p.vsync = c.presented && !c.async;
        p.zeroCopy = c.flipped;
        present(p);
      });
  framed_ = target_->frame.connect([this] { frame.emit(); });
  if (fullscreen)
    xcb_change_property(connection_, XCB_PROP_MODE_REPLACE, window_,
                        platform.netWmState_, XCB_ATOM_ATOM, 32, 1,
                        &platform.netWmStateFullscreen_);
  xcb_map_window(connection_, window_);
}

X11Output::~X11Output() {
  destroying.emit();
  if (platform_.pointerOutput_ == this) {
    platform_.pointerOutput_ = nullptr;
    platform_.input.pointerFocus.emit(nullptr);
  }
  target_.reset();
  xcb_destroy_window(connection_, window_);
}

bool X11Output::test(const OutputState &state) {
  const Mode &mode =
      state.has(OutputState::ModeField) ? state.mode() : modes_.front();
  if (mode.width <= 0 || mode.height <= 0 || mode.width > UINT16_MAX ||
      mode.height > UINT16_MAX)
    return false;
  const gfx::BufferLock &buffer = state.buffer();
  if (state.has(OutputState::BufferField) && buffer &&
      (buffer->width() != mode.width || buffer->height() != mode.height ||
       !buffer->dmabuf() || !formats_.find(buffer->dmabuf()->format)))
    return false;
  const bool enabled =
      state.has(OutputState::Enabled) ? state.enabled() : this->enabled();
  return !(state.has(OutputState::BufferField) && buffer && !enabled);
}

bool X11Output::commit(const OutputState &state) {
  if (!test(state))
    return false;
  if (state.has(OutputState::ModeField)) {
    Mode &mode = modes_.front();
    if (state.mode().width != mode.width ||
        state.mode().height != mode.height) {
      mode.width = state.mode().width;
      mode.height = state.mode().height;
      const std::uint32_t size[] = {static_cast<std::uint32_t>(mode.width),
                                    static_cast<std::uint32_t>(mode.height)};
      xcb_configure_window(connection_, window_,
                           XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT,
                           size);
    }
  }
  applied(state);
  if (state.has(OutputState::BufferField) && state.buffer())
    target_->present(state.buffer(), state.damage(),
                     state.fence() ? state.fence().duplicate() : UniqueFd(),
                     presentMode() == PresentMode::Tearing);
  return true;
}

void X11Output::configured(int width, int height) {
  Mode &mode = modes_.front();
  if (width == mode.width && height == mode.height)
    return;
  mode.width = width;
  mode.height = height;
  needsConfiguration.emit();
}

X11Platform::X11Platform(EventLoop &loop) : loop_(loop) {}

X11Platform::~X11Platform() {
  outputs_.clear();
  source_.reset();
  if (xkb_)
    xkb_context_unref(xkb_);
  if (connection_)
    xcb_disconnect(connection_);
}

std::unique_ptr<X11Platform> X11Platform::create(EventLoop &loop,
                                                 const std::string &display) {
  std::unique_ptr<X11Platform> self(new X11Platform(loop));
  if (!self->init(
          xcb_connect(display.empty() ? nullptr : display.c_str(), nullptr)))
    return nullptr;
  return self;
}

std::unique_ptr<X11Platform> X11Platform::create(EventLoop &loop,
                                                 UniqueFd socket) {
  std::unique_ptr<X11Platform> self(new X11Platform(loop));
  if (!self->init(xcb_connect_to_fd(socket.release(), nullptr)))
    return nullptr;
  return self;
}

bool X11Platform::init(xcb_connection_t *connection) {
  connection_ = connection;
  if (xcb_connection_has_error(connection_)) {
    logWarning("cannot connect to the host X server");
    return false;
  }
  xcb_connection_t *c = connection_;
  const xcb_screen_t *screen = xcb_setup_roots_iterator(xcb_get_setup(c)).data;
  root_ = screen->root;
  visual_ = screen->root_visual;
  depth_ = screen->root_depth;

  const auto dri3 = xcb_dri3_query_version(c, 1, 2);
  const auto present = xcb_present_query_version(c, 1, 2);
  const auto xfixes = xcb_xfixes_query_version(c, 4, 0);
  const auto xi = xcb_input_xi_query_version(c, 2, 2);
  const char *names[] = {"WM_PROTOCOLS",  "WM_DELETE_WINDOW",
                         "_NET_WM_NAME",  "UTF8_STRING",
                         "_NET_WM_STATE", "_NET_WM_STATE_FULLSCREEN"};
  constexpr int kAtoms = std::size(names);
  xcb_intern_atom_cookie_t atoms[kAtoms];
  for (int i = 0; i < kAtoms; ++i)
    atoms[i] = xcb_intern_atom(
        c, 0, static_cast<std::uint16_t>(std::strlen(names[i])), names[i]);
  auto dri3Version = owned(xcb_dri3_query_version_reply(c, dri3, nullptr));
  auto presentVersion =
      owned(xcb_present_query_version_reply(c, present, nullptr));
  auto xfixesVersion =
      owned(xcb_xfixes_query_version_reply(c, xfixes, nullptr));
  auto xiVersion = owned(xcb_input_xi_query_version_reply(c, xi, nullptr));
  std::uint32_t *atomOut[] = {&protocols_,  &deleteWindow_,
                              &netWmName_,  &utf8String_,
                              &netWmState_, &netWmStateFullscreen_};
  static_assert(std::size(atomOut) == kAtoms);
  for (int i = 0; i < kAtoms; ++i)
    if (auto reply = owned(xcb_intern_atom_reply(c, atoms[i], nullptr)))
      *atomOut[i] = reply->atom;
  if (!dri3Version ||
      (dri3Version->major_version == 1 && dri3Version->minor_version < 2) ||
      !presentVersion || !xfixesVersion || !xiVersion ||
      (xiVersion->major_version == 2 && xiVersion->minor_version < 2)) {
    logWarning("the X server lacks DRI3 1.2, Present, XFixes or XInput 2.2");
    return false;
  }
  inputOpcode_ = xcb_get_extension_data(c, &xcb_input_id)->major_opcode;
  if (!xkb_x11_setup_xkb_extension(c, 1, 0,
                                   XKB_X11_SETUP_XKB_EXTENSION_NO_FLAGS,
                                   nullptr, nullptr, &xkbEvent_, nullptr)) {
    logWarning("the X server lacks XKB");
    return false;
  }
  keyboard_ = xkb_x11_get_core_keyboard_device_id(c);
  xkb_ = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
  const std::uint16_t xkbEvents = XCB_XKB_EVENT_TYPE_NEW_KEYBOARD_NOTIFY |
                                  XCB_XKB_EVENT_TYPE_MAP_NOTIFY |
                                  XCB_XKB_EVENT_TYPE_STATE_NOTIFY;
  xcb_xkb_select_events(c, static_cast<xcb_xkb_device_spec_t>(keyboard_),
                        xkbEvents, 0, xkbEvents, 0, 0, nullptr);

  device_ = gfx::Device::openRenderNode(xproto::dri3Device(c, root_));
  if (!device_)
    return false;
  formats_ = xproto::dri3Formats(c, root_, depth_);

  // The scene draws the cursor: the host's is hidden over the windows.
  const std::uint32_t empty = xcb_generate_id(c);
  xcb_create_pixmap(c, 1, empty, root_, 1, 1);
  cursor_ = xcb_generate_id(c);
  xcb_create_cursor(c, cursor_, empty, empty, 0, 0, 0, 0, 0, 0, 0, 0);
  xcb_free_pixmap(c, empty);

  source_ = loop_.watch(
      xcb_get_file_descriptor(c), EventLoop::Readable, [this](std::uint32_t) {
        while (xcb_generic_event_t *event = xcb_poll_for_event(connection_)) {
          handle(event);
          std::free(event);
        }
        if (xcb_connection_has_error(connection_)) {
          logWarning("lost the host X server");
          source_.reset();
        }
      });
  flush_ = loop_.beforeWait.connect([this] {
    while (xcb_generic_event_t *event =
               xcb_poll_for_queued_event(connection_)) {
      handle(event);
      std::free(event);
    }
    xcb_flush(connection_);
  });
  return true;
}

void X11Platform::sendKeymap() {
  xkb_keymap *keymap = xkb_x11_keymap_new_from_device(
      xkb_, connection_, keyboard_, XKB_KEYMAP_COMPILE_NO_FLAGS);
  xkb_state *state =
      keymap ? xkb_x11_state_new_from_device(keymap, connection_, keyboard_)
             : nullptr;
  if (!state) {
    xkb_keymap_unref(keymap);
    return;
  }
  char *text = xkb_keymap_get_as_string(keymap, XKB_KEYMAP_FORMAT_TEXT_V1);
  input.keymap.emit(text);
  std::free(text);
  input.modifiers.emit(
      xkb_state_serialize_mods(state, XKB_STATE_MODS_DEPRESSED),
      xkb_state_serialize_mods(state, XKB_STATE_MODS_LATCHED),
      xkb_state_serialize_mods(state, XKB_STATE_MODS_LOCKED),
      xkb_state_serialize_layout(state, XKB_STATE_LAYOUT_EFFECTIVE));
  xkb_state_unref(state);
  xkb_keymap_unref(keymap);
}

X11Output *X11Platform::outputOf(std::uint32_t window) const {
  for (const auto &output : outputs_)
    if (output->window() == window)
      return output.get();
  return nullptr;
}

void X11Platform::handle(const void *raw) {
  const auto *event = static_cast<const xcb_generic_event_t *>(raw);
  const std::uint8_t type = event->response_type & 0x7f;
  if (type == xkbEvent_) {
    const auto *xkb = static_cast<const xcb_xkb_state_notify_event_t *>(raw);
    if (xkb->xkbType == XCB_XKB_STATE_NOTIFY)
      input.modifiers.emit(xkb->baseMods, xkb->latchedMods, xkb->lockedMods,
                           xkb->lockedGroup);
    else if (xkb->xkbType == XCB_XKB_NEW_KEYBOARD_NOTIFY ||
             xkb->xkbType == XCB_XKB_MAP_NOTIFY)
      sendKeymap();
    return;
  }
  switch (type) {
  case XCB_CONFIGURE_NOTIFY: {
    const auto *configure =
        static_cast<const xcb_configure_notify_event_t *>(raw);
    if (X11Output *output = outputOf(configure->window))
      output->configured(configure->width, configure->height);
    return;
  }
  case XCB_CLIENT_MESSAGE: {
    const auto *message = static_cast<const xcb_client_message_event_t *>(raw);
    if (message->type != protocols_ || message->data.data32[0] != deleteWindow_)
      return;
    std::erase_if(outputs_, [&](const auto &o) {
      return o->window() == message->window;
    });
    return;
  }
  case XCB_GE_GENERIC:
    break;
  default:
    return;
  }
  const auto *generic = static_cast<const xcb_ge_generic_event_t *>(raw);
  for (const auto &output : outputs_)
    if (output->target().handle(event))
      return;
  if (generic->extension != inputOpcode_)
    return;
  switch (generic->event_type) {
  case XCB_INPUT_KEY_PRESS:
  case XCB_INPUT_KEY_RELEASE: {
    const auto *key = static_cast<const xcb_input_key_press_event_t *>(raw);
    // The compositor repeats keys itself.
    if (!outputOf(key->event) ||
        (key->flags & XCB_INPUT_KEY_EVENT_FLAGS_KEY_REPEAT))
      return;
    input.key.emit(key->time, key->detail - 8,
                   generic->event_type == XCB_INPUT_KEY_PRESS);
    return;
  }
  case XCB_INPUT_BUTTON_PRESS:
  case XCB_INPUT_BUTTON_RELEASE: {
    const auto *button =
        static_cast<const xcb_input_button_press_event_t *>(raw);
    if (!outputOf(button->event))
      return;
    const bool pressed = generic->event_type == XCB_INPUT_BUTTON_PRESS;
    switch (button->detail) {
    case 4:
    case 5:
    case 6:
    case 7:
      // Wheel clicks, 15 units each like libinput's wheel.
      if (pressed)
        input.pointerScroll.emit(button->time, button->detail <= 5,
                                 button->detail % 2 ? 15.0 : -15.0,
                                 button->detail % 2 ? 120 : -120);
      break;
    default: {
      static constexpr std::uint32_t kButtons[] = {
          0, BTN_LEFT, BTN_MIDDLE, BTN_RIGHT, 0, 0, 0, 0, BTN_SIDE, BTN_EXTRA};
      const std::uint32_t code = button->detail < std::size(kButtons)
                                     ? kButtons[button->detail]
                                     : BTN_MISC + button->detail;
      if (code)
        input.pointerButton.emit(button->time, code, pressed);
    }
    }
    input.pointerFrame.emit();
    return;
  }
  case XCB_INPUT_MOTION: {
    const auto *motion = static_cast<const xcb_input_motion_event_t *>(raw);
    if (!pointerOutput_ || pointerOutput_->window() != motion->event)
      return;
    input.pointerMotion.emit(motion->time, fixed(motion->event_x),
                             fixed(motion->event_y));
    input.pointerFrame.emit();
    return;
  }
  case XCB_INPUT_ENTER: {
    const auto *enter = static_cast<const xcb_input_enter_event_t *>(raw);
    pointerOutput_ = outputOf(enter->event);
    if (!pointerOutput_)
      return;
    input.pointerFocus.emit(pointerOutput_);
    input.pointerMotion.emit(enter->time, fixed(enter->event_x),
                             fixed(enter->event_y));
    input.pointerFrame.emit();
    return;
  }
  case XCB_INPUT_LEAVE: {
    const auto *leave = static_cast<const xcb_input_leave_event_t *>(raw);
    if (pointerOutput_ && pointerOutput_->window() == leave->event) {
      pointerOutput_ = nullptr;
      input.pointerFocus.emit(nullptr);
    }
    return;
  }
  default:
    return;
  }
}

bool X11Platform::start() {
  started_ = true;
  sendKeymap();
  for (auto &output : outputs_)
    newOutput.emit(*output);
  return true;
}

wayland::Output &X11Platform::addOutput(int width, int height,
                                        bool fullscreen) {
  outputs_.push_back(
      std::make_unique<X11Output>(*this, next_++, width, height, fullscreen));
  X11Output &output = *outputs_.back();
  xcb_flush(connection_);
  if (started_)
    newOutput.emit(output);
  return output;
}

} // namespace kwx::wayland::nested
