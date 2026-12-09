#include "krakenwx/x11/output/Output.hpp"

#include "krakenwx/core/Log.hpp"
#include "krakenwx/x11/connection/Connection.hpp"
#include "krakenwx/x11/wm/WindowManager.hpp"

#include <xcb/composite.h>
#include <xcb/randr.h>
#include <xcb/shape.h>
#include <xcb/xfixes.h>

#include <cstdlib>

namespace kwx::x11 {

std::unique_ptr<Output> Output::create(Connection &connection,
                                       WindowManager &windowManager) {
  std::unique_ptr<Output> self(new Output(connection));
  if (!self->init(windowManager))
    return nullptr;
  return self;
}

Output::~Output() {
  events_.disconnect();
  target_.reset();
  xcb_composite_release_overlay_window(connection_.native(),
                                       connection_.screen()->root);
}

bool Output::init(WindowManager &windowManager) {
  xcb_connection_t *c = connection_.native();
  const xcb_screen_t *screen = connection_.screen();
  device_ = gfx::Device::openRenderNode(xproto::dri3Device(c, screen->root));
  if (!device_) {
    logCritical("x11: no render device");
    return false;
  }
  formats_ = xproto::dri3Formats(c, screen->root, screen->root_depth);
  width_ = screen->width_in_pixels;
  height_ = screen->height_in_pixels;

  xcb_composite_get_overlay_window_reply_t *overlay =
      xcb_composite_get_overlay_window_reply(
          c, xcb_composite_get_overlay_window(c, screen->root), nullptr);
  if (!overlay)
    return false;
  overlay_ = overlay->overlay_win;
  std::free(overlay);
  windowManager.ignore(overlay_);
  // Input goes through it to the windows below.
  const xcb_xfixes_region_t none = xcb_generate_id(c);
  xcb_xfixes_create_region(c, none, 0, nullptr);
  xcb_xfixes_set_window_shape_region(c, overlay_, XCB_SHAPE_SK_INPUT, 0, 0,
                                     none);
  xcb_xfixes_destroy_region(c, none);

  target_ = std::make_unique<xproto::PresentTarget>(
      c, connection_.loop(), overlay_, screen->root_depth);
  completed_ = target_->completed.connect(
      [this](const xproto::PresentTarget::Completion &done) {
        presented.emit(done);
      });
  framed_ = target_->frame.connect([this] { frame.emit(); });

  xcb_discard_reply(c, xcb_randr_query_version(c, 1, 5).sequence);
  randrEvent_ = xcb_get_extension_data(c, &xcb_randr_id)->first_event;
  xcb_randr_select_input(c, screen->root,
                         XCB_RANDR_NOTIFY_MASK_SCREEN_CHANGE |
                             XCB_RANDR_NOTIFY_MASK_CRTC_CHANGE |
                             XCB_RANDR_NOTIFY_MASK_OUTPUT_CHANGE);
  events_ = connection_.event.connect([this](const xcb_generic_event_t &e) {
    if (target_->handle(&e))
      return;
    const std::uint8_t type = e.response_type & 0x7f;
    if (type == randrEvent_ + XCB_RANDR_SCREEN_CHANGE_NOTIFY) {
      const auto &change =
          reinterpret_cast<const xcb_randr_screen_change_notify_event_t &>(e);
      width_ = change.width;
      height_ = change.height;
      readMonitors();
      changed.emit();
    } else if (type == randrEvent_ + XCB_RANDR_NOTIFY) {
      const auto before = monitors_;
      readMonitors();
      if (monitors_ != before)
        changed.emit();
    }
  });
  readMonitors();
  return true;
}

void Output::readMonitors() {
  xcb_connection_t *c = connection_.native();
  xcb_randr_get_monitors_reply_t *reply = xcb_randr_get_monitors_reply(
      c, xcb_randr_get_monitors(c, connection_.screen()->root, 1), nullptr);
  monitors_.clear();
  if (!reply)
    return;
  for (auto it = xcb_randr_get_monitors_monitors_iterator(reply); it.rem;
       xcb_randr_monitor_info_next(&it)) {
    Monitor monitor;
    if (xcb_get_atom_name_reply_t *name = xcb_get_atom_name_reply(
            c, xcb_get_atom_name(c, it.data->name), nullptr)) {
      monitor.name.assign(
          xcb_get_atom_name_name(name),
          static_cast<std::size_t>(xcb_get_atom_name_name_length(name)));
      std::free(name);
    }
    monitor.x = it.data->x;
    monitor.y = it.data->y;
    monitor.width = it.data->width;
    monitor.height = it.data->height;
    monitor.primary = it.data->primary;
    monitors_.push_back(std::move(monitor));
  }
  std::free(reply);
}

void Output::present(gfx::BufferLock buffer, Region damage, UniqueFd fence,
                     bool tearing) {
  target_->present(std::move(buffer), std::move(damage), std::move(fence),
                   tearing);
}

void Output::setVariableRefresh(bool enabled) {
  xcb_connection_t *c = connection_.native();
  static constexpr char name[] = "_VARIABLE_REFRESH";
  xcb_intern_atom_reply_t *atom = xcb_intern_atom_reply(
      c, xcb_intern_atom(c, 0, sizeof name - 1, name), nullptr);
  if (!atom)
    return;
  const std::uint32_t value = enabled;
  xcb_change_property(c, XCB_PROP_MODE_REPLACE, overlay_, atom->atom,
                      XCB_ATOM_CARDINAL, 32, 1, &value);
  std::free(atom);
}

} // namespace kwx::x11
