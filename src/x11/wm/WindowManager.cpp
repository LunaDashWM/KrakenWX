#include "krakenwx/x11/wm/WindowManager.hpp"

#include "krakenwx/core/Log.hpp"
#include "krakenwx/x11/connection/Connection.hpp"
#include "krakenwx/xproto/Present.hpp"

#include <xcb/composite.h>
#include <xcb/damage.h>
#include <xcb/xfixes.h>

#include <cstdlib>

namespace kwx::x11 {

Window::Window(WindowManager &manager, xcb_window_t window, int x, int y,
               int width, int height, bool overrideRedirect)
    : xproto::Window(manager, window, x, y, width, height, overrideRedirect),
      wm_(manager) {
  xcb_connection_t *c = manager.connection();
  damage_ = xcb_generate_id(c);
  xcb_damage_create(c, damage_, window, XCB_DAMAGE_REPORT_LEVEL_NON_EMPTY);
  // A resized window has new storage.
  resized_ = geometryChanged.connect([this] {
    if (redirected_ && buffer_ &&
        (buffer_->width() != this->width() ||
         buffer_->height() != this->height()))
      nameBuffer();
  });
}

void Window::viewableChanged() {
  if (!redirected_)
    return;
  if (viewable()) {
    nameBuffer();
    if (buffer_)
      mapping.emit();
  } else if (buffer_) {
    releaseBuffer();
    unmapping.emit();
  }
}

void Window::nameBuffer() {
  xcb_connection_t *c = wm_.connection();
  const xcb_pixmap_t old = std::exchange(pixmap_, xcb_generate_id(c));
  xcb_composite_name_window_pixmap(c, window(), pixmap_);
  const bool had = buffer_ != nullptr;
  buffer_ = xproto::bufferFromPixmap(c, pixmap_);
  if (old)
    xcb_free_pixmap(c, old);
  if (!buffer_)
    logWarning("x11: no dmabuf for window 0x%x", window());
  else if (had)
    bufferChanged.emit();
}

void Window::releaseBuffer() {
  buffer_.reset();
  if (pixmap_)
    xcb_free_pixmap(wm_.connection(), std::exchange(pixmap_, 0));
}

WindowManager::WindowManager(Connection &connection)
    : xproto::WindowManager(connection.native()), connection_(connection) {}

std::unique_ptr<WindowManager> WindowManager::create(Connection &connection) {
  std::unique_ptr<WindowManager> self(new WindowManager(connection));
  if (!self->init())
    return nullptr;
  return self;
}

WindowManager::~WindowManager() {
  events_.disconnect();
  releaseWindows();
}

bool WindowManager::init() {
  xcb_connection_t *c = connection();
  xcb_discard_reply(c, xcb_damage_query_version(c, 1, 1).sequence);
  xcb_discard_reply(c, xcb_xfixes_query_version(c, 5, 0).sequence);
  damageEvent_ = xcb_get_extension_data(c, &xcb_damage_id)->first_event;
  // Every top-level window draws offscreen; the compositor shows them.
  xcb_generic_error_t *error =
      xcb_request_check(c, xcb_composite_redirect_subwindows_checked(
                               c, root(), XCB_COMPOSITE_REDIRECT_MANUAL));
  if (error) {
    std::free(error);
    logCritical("x11: another compositor runs");
    return false;
  }
  events_ = connection_.event.connect([this](const xcb_generic_event_t &e) {
    if ((e.response_type & 0x7f) == damageEvent_ + XCB_DAMAGE_NOTIFY)
      damaged(e);
    else
      handle(&e);
  });
  if (!manage("KrakenWX")) {
    logCritical("x11: another window manager runs");
    return false;
  }
  return true;
}

void WindowManager::damaged(const xcb_generic_event_t &event) {
  const auto &e = reinterpret_cast<const xcb_damage_notify_event_t &>(event);
  Window *w = find(e.drawable);
  if (!w)
    return;
  xcb_connection_t *c = connection();
  const xcb_xfixes_region_t region = xcb_generate_id(c);
  xcb_xfixes_create_region(c, region, 0, nullptr);
  xcb_damage_subtract(c, w->damage_, XCB_NONE, region);
  xcb_xfixes_fetch_region_reply_t *reply = xcb_xfixes_fetch_region_reply(
      c, xcb_xfixes_fetch_region(c, region), nullptr);
  xcb_xfixes_destroy_region(c, region);
  if (!reply)
    return;
  Region damage;
  const xcb_rectangle_t *rects = xcb_xfixes_fetch_region_rectangles(reply);
  for (int i = 0; i < xcb_xfixes_fetch_region_rectangles_length(reply); ++i)
    damage.add({rects[i].x, rects[i].y, rects[i].width, rects[i].height});
  std::free(reply);
  if (w->mapped() && !damage.empty())
    w->damaged.emit(damage);
}

void WindowManager::setRedirected(Window &w, bool redirected) {
  if (w.redirected_ == redirected)
    return;
  w.redirected_ = redirected;
  xcb_connection_t *c = connection();
  if (redirected) {
    xcb_composite_redirect_window(c, w.window(), XCB_COMPOSITE_REDIRECT_MANUAL);
    if (w.viewable()) {
      w.nameBuffer();
      if (w.buffer_)
        w.mapping.emit();
    }
    return;
  }
  xcb_composite_unredirect_window(c, w.window(), XCB_COMPOSITE_REDIRECT_MANUAL);
  if (w.buffer_) {
    w.releaseBuffer();
    w.unmapping.emit();
  }
}

std::unique_ptr<xproto::Window>
WindowManager::createWindow(xcb_window_t window, int x, int y, int width,
                            int height, bool overrideRedirect) {
  return std::unique_ptr<xproto::Window>(
      new Window(*this, window, x, y, width, height, overrideRedirect));
}

void WindowManager::windowAdded(xproto::Window &window) {
  newWindow.emit(static_cast<Window &>(window));
}

void WindowManager::windowRemoved(xproto::Window &window) {
  auto &w = static_cast<Window &>(window);
  if (w.buffer_) {
    w.releaseBuffer();
    w.unmapping.emit();
  }
  // Already gone with a destroyed window; the error is ignored.
  xcb_damage_destroy(connection(), w.damage_);
}

} // namespace kwx::x11
