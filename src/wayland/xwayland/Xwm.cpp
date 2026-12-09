#include "wayland/xwayland/Xwm.hpp"

#include "krakenwx/core/Log.hpp"
#include "krakenwx/wayland/server/Display.hpp"
#include "krakenwx/wayland/server/Surface.hpp"
#include "wayland/xwayland/XwmSelection.hpp"

#include <xcb/composite.h>
#include <xcb/render.h>

#include <cstdlib>

namespace kwx::wayland {

using xproto::Atom;

namespace {

template <typename Reply> struct Freed {
  Reply *reply;
  ~Freed() { std::free(reply); }
  Reply *operator->() const { return reply; }
  explicit operator bool() const { return reply; }
};

} // namespace

XWaylandSurface::XWaylandSurface(Xwm &xwm, std::uint32_t window, int x, int y,
                                 int width, int height, bool overrideRedirect)
    : Window(xwm, window, x, y, width, height, overrideRedirect), xwm_(xwm) {}

void XWaylandSurface::viewableChanged() {
  // Xwayland drops a window's wl_surface when it is unmapped.
  if (!viewable() && surface_)
    xwm_.dissociate(*this);
  updateMapped();
}

void XWaylandSurface::updateMapped() {
  const bool mapped = viewable() && surface_ && surface_->hasBuffer();
  if (mapped == mapped_)
    return;
  mapped_ = mapped;
  (mapped ? mapping : unmapping).emit();
}

Xwm::Xwm(XWayland &owner, xcb_connection_t *connection)
    : WindowManager(connection), owner_(owner) {}

EventLoop &Xwm::loop() const { return owner_.display_.loop(); }

std::unique_ptr<Xwm> Xwm::create(XWayland &owner, UniqueFd socket) {
  xcb_connection_t *c = xcb_connect_to_fd(socket.release(), nullptr);
  if (xcb_connection_has_error(c)) {
    xcb_disconnect(c);
    return nullptr;
  }
  std::unique_ptr<Xwm> self(new Xwm(owner, c));
  if (!self->init())
    return nullptr;
  return self;
}

Xwm::~Xwm() {
  source_.reset();
  selections_.reset();
  releaseWindows();
  xcb_disconnect(connection());
}

bool Xwm::init() {
  xcb_connection_t *c = connection();
  if (!manage("KrakenWX")) {
    logWarning("XWayland already has a window manager");
    return false;
  }
  // Rootless Xwayland shows each window through its own wl_surface.
  xcb_composite_redirect_subwindows(c, root(), XCB_COMPOSITE_REDIRECT_MANUAL);
  selections_ = std::make_unique<XwmSelections>(*this);
  source_ = loop().watch(
      xcb_get_file_descriptor(c), EventLoop::Readable, [this](std::uint32_t) {
        while (xcb_generic_event_t *event = xcb_poll_for_event(connection())) {
          dispatch(event);
          std::free(event);
        }
        if (xcb_connection_has_error(connection()))
          source_.reset();
      });
  flush_ = loop().beforeWait.connect([this] {
    while (xcb_generic_event_t *event =
               xcb_poll_for_queued_event(connection())) {
      dispatch(event);
      std::free(event);
    }
    xcb_flush(connection());
  });
  xcb_flush(c);
  return true;
}

void Xwm::dispatch(const xcb_generic_event_t *event) {
  if (!selections_->handle(event))
    handle(event);
}

std::unique_ptr<xproto::Window> Xwm::createWindow(xcb_window_t window, int x,
                                                  int y, int width, int height,
                                                  bool overrideRedirect) {
  return std::unique_ptr<xproto::Window>(new XWaylandSurface(
      *this, window, x, y, width, height, overrideRedirect));
}

void Xwm::windowAdded(xproto::Window &window) {
  owner_.newSurface.emit(static_cast<XWaylandSurface &>(window));
}

void Xwm::windowRemoved(xproto::Window &window) {
  auto &s = static_cast<XWaylandSurface &>(window);
  if (s.surface_)
    dissociate(s);
}

bool Xwm::clientMessage(xproto::Window &window,
                        const xcb_client_message_event_t &e) {
  if (e.type != atoms()[Atom::WL_SURFACE_SERIAL])
    return false;
  auto &s = static_cast<XWaylandSurface &>(window);
  s.serial_ = e.data.data32[0] | std::uint64_t(e.data.data32[1]) << 32;
  if (const auto it = unpaired_.find(s.serial_); it != unpaired_.end()) {
    Surface *surface = it->second.surface;
    unpaired_.erase(it);
    associate(s, *surface);
  }
  return true;
}

void Xwm::associate(XWaylandSurface &s, Surface &wl) {
  if (s.surface_)
    dissociate(s);
  s.surface_ = &wl;
  s.surfaceCommitted_ = wl.committed.connect([&s] { s.updateMapped(); });
  s.surfaceDestroying_ = wl.destroying.connect([this, &s] { dissociate(s); });
  s.associated.emit();
  s.updateMapped();
}

void Xwm::dissociate(XWaylandSurface &s) {
  s.surfaceCommitted_ = {};
  s.surfaceDestroying_ = {};
  s.surface_ = nullptr;
  s.serial_ = 0;
  s.updateMapped();
  s.dissociated.emit();
}

void Xwm::surfaceSerial(Surface &surface, std::uint64_t serial) {
  for (xproto::Window *window : windows())
    if (auto *s = static_cast<XWaylandSurface *>(window);
        s->serial_ == serial) {
      associate(*s, surface);
      return;
    }
  Unpaired &unpaired = unpaired_[serial];
  unpaired.surface = &surface;
  unpaired.destroying =
      surface.destroying.connect([this, serial] { unpaired_.erase(serial); });
}

void Xwm::setSeat(Seat *seat) { selections_->setSeat(seat); }

void Xwm::setCursor(const std::uint32_t *pixels, int width, int height,
                    int hotspotX, int hotspotY) {
  Freed<xcb_render_query_pict_formats_reply_t> formats{
      xcb_render_query_pict_formats_reply(
          connection(), xcb_render_query_pict_formats(connection()), nullptr)};
  if (!formats)
    return;
  xcb_render_pictformat_t format = 0;
  for (auto it = xcb_render_query_pict_formats_formats_iterator(formats.reply);
       it.rem; xcb_render_pictforminfo_next(&it))
    if (it.data->type == XCB_RENDER_PICT_TYPE_DIRECT && it.data->depth == 32 &&
        it.data->direct.alpha_shift == 24 && it.data->direct.red_shift == 16 &&
        it.data->direct.alpha_mask == 0xff)
      format = it.data->id;
  if (!format)
    return;
  const auto w = static_cast<std::uint16_t>(width);
  const auto h = static_cast<std::uint16_t>(height);
  const xcb_pixmap_t pixmap = xcb_generate_id(connection());
  xcb_create_pixmap(connection(), 32, pixmap, root(), w, h);
  const xcb_gcontext_t gc = xcb_generate_id(connection());
  xcb_create_gc(connection(), gc, pixmap, 0, nullptr);
  xcb_put_image(connection(), XCB_IMAGE_FORMAT_Z_PIXMAP, pixmap, gc, w, h, 0, 0,
                0, 32,
                static_cast<std::uint32_t>(width * height * 4),
                reinterpret_cast<const std::uint8_t *>(pixels));
  xcb_free_gc(connection(), gc);
  const xcb_render_picture_t picture = xcb_generate_id(connection());
  xcb_render_create_picture(connection(), picture, pixmap, format, 0, nullptr);
  xcb_free_pixmap(connection(), pixmap);
  const xcb_cursor_t cursor = xcb_generate_id(connection());
  xcb_render_create_cursor(connection(), cursor, picture,
                           static_cast<std::uint16_t>(hotspotX),
                           static_cast<std::uint16_t>(hotspotY));
  xcb_render_free_picture(connection(), picture);
  xcb_change_window_attributes(connection(), root(), XCB_CW_CURSOR, &cursor);
  if (cursor_)
    xcb_free_cursor(connection(), cursor_);
  cursor_ = cursor;
  xcb_flush(connection());
}

} // namespace kwx::wayland
