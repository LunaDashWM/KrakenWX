#include "wayland/xwayland/Xwm.hpp"
#include "wayland/xwayland/XwmSelection.hpp"

#include "krakenwx/core/Log.hpp"
#include "krakenwx/wayland/server/Display.hpp"
#include "krakenwx/wayland/server/Surface.hpp"
#include "krakenwx/xproto/WindowManager.hpp"

#include <xcb/composite.h>
#include <xcb/render.h>

#include <algorithm>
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
    : xwm_(xwm), window_(window), x_(x), y_(y), width_(width), height_(height),
      overrideRedirect_(overrideRedirect) {}

XWaylandSurface::~XWaylandSurface() { destroying.emit(); }

std::vector<xproto::Icon> XWaylandSurface::icons() const {
  xcb_connection_t *c = xwm_.c_;
  const auto reply = xproto::takeProperty(
      c, xproto::requestProperty(c, window_, xwm_.atoms_[Atom::NET_WM_ICON]));
  return xproto::icons(reply.get());
}

void XWaylandSurface::configure(int x, int y, int width, int height) {
  const std::uint32_t values[] = {
      static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(y),
      static_cast<std::uint32_t>(std::max(width, 1)),
      static_cast<std::uint32_t>(std::max(height, 1)), 0};
  xcb_configure_window(xwm_.c_, window_,
                       XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y |
                           XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT |
                           XCB_CONFIG_WINDOW_BORDER_WIDTH,
                       values);
}

void XWaylandSurface::activate(bool active) {
  if (active)
    xwm_.focus(this);
  else if (xwm_.focused_ == this)
    xwm_.focus(nullptr);
}

void XWaylandSurface::close() {
  if (deletes_)
    xproto::sendProtocol(xwm_.c_, xwm_.atoms_, window_, Atom::WM_DELETE_WINDOW,
                         XCB_CURRENT_TIME);
  else
    xcb_kill_client(xwm_.c_, window_);
}

void XWaylandSurface::setMaximized(bool maximized) {
  maximized_ = maximized;
  writeNetState();
}

void XWaylandSurface::setFullscreen(bool fullscreen) {
  fullscreen_ = fullscreen;
  writeNetState();
}

void XWaylandSurface::setMinimized(bool minimized) {
  minimized_ = minimized;
  if (windowMapped_ || minimized)
    xproto::setWmState(xwm_.c_, xwm_.atoms_, window_,
                       minimized ? xproto::WmState::Iconic
                                 : xproto::WmState::Normal);
  writeNetState();
}

void XWaylandSurface::restack(XWaylandSurface *sibling, bool above) {
  const std::uint32_t mode =
      above ? XCB_STACK_MODE_ABOVE : XCB_STACK_MODE_BELOW;
  if (sibling) {
    const std::uint32_t values[] = {sibling->window_, mode};
    xcb_configure_window(
        xwm_.c_, window_,
        XCB_CONFIG_WINDOW_SIBLING | XCB_CONFIG_WINDOW_STACK_MODE, values);
  } else {
    xcb_configure_window(xwm_.c_, window_, XCB_CONFIG_WINDOW_STACK_MODE, &mode);
  }
  if (overrideRedirect_)
    return;
  auto &stack = xwm_.stacking_;
  std::erase(stack, window_);
  auto at = sibling ? std::ranges::find(stack, sibling->window_)
                    : (above ? stack.end() : stack.begin());
  if (sibling && above && at != stack.end())
    ++at;
  stack.insert(at, window_);
  xwm_.writeClientLists();
}

void XWaylandSurface::writeNetState() {
  if (overrideRedirect_)
    return;
  const xproto::Atoms &a = xwm_.atoms_;
  std::vector<xcb_atom_t> state;
  if (modal_)
    state.push_back(a[Atom::NET_WM_STATE_MODAL]);
  if (fullscreen_)
    state.push_back(a[Atom::NET_WM_STATE_FULLSCREEN]);
  if (maximized_) {
    state.push_back(a[Atom::NET_WM_STATE_MAXIMIZED_VERT]);
    state.push_back(a[Atom::NET_WM_STATE_MAXIMIZED_HORZ]);
  }
  if (minimized_)
    state.push_back(a[Atom::NET_WM_STATE_HIDDEN]);
  if (focused_)
    state.push_back(a[Atom::NET_WM_STATE_FOCUSED]);
  xproto::setAtoms(xwm_.c_, window_, a[Atom::NET_WM_STATE], state);
}

void XWaylandSurface::updateMapped() {
  const bool mapped = windowMapped_ && surface_ && surface_->hasBuffer();
  if (mapped == mapped_)
    return;
  mapped_ = mapped;
  (mapped ? mapping : unmapping).emit();
}

Xwm::Xwm(XWayland &owner, xcb_connection_t *connection)
    : owner_(owner), c_(connection) {}

EventLoop &Xwm::loop() const { return owner_.display_.loop(); }

std::unique_ptr<Xwm> Xwm::create(XWayland &owner, UniqueFd socket) {
  xcb_connection_t *c = xcb_connect_to_fd(socket.release(), nullptr);
  std::unique_ptr<Xwm> self(new Xwm(owner, c));
  if (xcb_connection_has_error(c) || !self->init())
    return nullptr;
  return self;
}

Xwm::~Xwm() {
  source_.reset();
  selections_.reset();
  focused_ = nullptr;
  while (!surfaces_.empty())
    destroyed(surfaces_.begin()->first);
  xcb_disconnect(c_);
}

bool Xwm::init() {
  xcb_prefetch_extension_data(c_, &xcb_composite_id);
  atoms_ = xproto::Atoms::intern(c_);
  const xcb_screen_t *screen = xcb_setup_roots_iterator(xcb_get_setup(c_)).data;
  root_ = screen->root;
  wmWindow_ = xcb_generate_id(c_);
  xcb_create_window(c_, XCB_COPY_FROM_PARENT, wmWindow_, root_, -100, -100, 1,
                    1, 0, XCB_WINDOW_CLASS_INPUT_OUTPUT, screen->root_visual, 0,
                    nullptr);
  const xcb_atom_t supported[] = {
      atoms_[Atom::NET_WM_STATE],
      atoms_[Atom::NET_WM_STATE_MODAL],
      atoms_[Atom::NET_WM_STATE_FULLSCREEN],
      atoms_[Atom::NET_WM_STATE_MAXIMIZED_VERT],
      atoms_[Atom::NET_WM_STATE_MAXIMIZED_HORZ],
      atoms_[Atom::NET_WM_STATE_HIDDEN],
      atoms_[Atom::NET_WM_STATE_FOCUSED],
      atoms_[Atom::NET_WM_MOVERESIZE],
      atoms_[Atom::NET_ACTIVE_WINDOW],
      atoms_[Atom::NET_CLIENT_LIST],
      atoms_[Atom::NET_CLIENT_LIST_STACKING],
      atoms_[Atom::NET_SUPPORTING_WM_CHECK],
  };
  if (!xproto::becomeWindowManager(c_, atoms_, root_, wmWindow_, "KrakenWX",
                                   supported)) {
    logWarning("XWayland already has a window manager");
    return false;
  }
  // Rootless Xwayland shows each window through its own wl_surface.
  xcb_composite_redirect_subwindows(c_, root_, XCB_COMPOSITE_REDIRECT_MANUAL);
  selections_ = std::make_unique<XwmSelections>(*this);
  writeClientLists();
  source_ = loop().watch(
      xcb_get_file_descriptor(c_), EventLoop::Readable, [this](std::uint32_t) {
        while (xcb_generic_event_t *event = xcb_poll_for_event(c_)) {
          handle(event);
          std::free(event);
        }
        if (xcb_connection_has_error(c_))
          source_.reset();
      });
  flush_ = loop().beforeWait.connect([this] {
    while (xcb_generic_event_t *event = xcb_poll_for_queued_event(c_)) {
      handle(event);
      std::free(event);
    }
    xcb_flush(c_);
  });
  xcb_flush(c_);
  return true;
}

void Xwm::watchProperties(xcb_window_t window) {
  const std::uint32_t mask =
      XCB_EVENT_MASK_PROPERTY_CHANGE |
      (find(window) ? XCB_EVENT_MASK_FOCUS_CHANGE : XCB_EVENT_MASK_NO_EVENT);
  xcb_change_window_attributes(c_, window, XCB_CW_EVENT_MASK, &mask);
}

XWaylandSurface *Xwm::find(xcb_window_t window) const {
  const auto it = surfaces_.find(window);
  return it == surfaces_.end() ? nullptr : it->second.get();
}

void Xwm::created(xcb_window_t window, int x, int y, int width, int height,
                  bool overrideRedirect) {
  if (window == wmWindow_ || find(window))
    return;
  const std::uint32_t mask =
      XCB_EVENT_MASK_PROPERTY_CHANGE | XCB_EVENT_MASK_FOCUS_CHANGE;
  xcb_change_window_attributes(c_, window, XCB_CW_EVENT_MASK, &mask);
  auto owned = std::unique_ptr<XWaylandSurface>(new XWaylandSurface(
      *this, window, x, y, width, height, overrideRedirect));
  XWaylandSurface &surface = *owned;
  surfaces_.emplace(window, std::move(owned));
  readProperties(surface,
                 {XCB_ATOM_WM_NAME, atoms_[Atom::NET_WM_NAME],
                  XCB_ATOM_WM_CLASS, atoms_[Atom::WM_WINDOW_ROLE],
                  XCB_ATOM_WM_TRANSIENT_FOR, atoms_[Atom::NET_WM_PID],
                  atoms_[Atom::NET_WM_WINDOW_TYPE], XCB_ATOM_WM_NORMAL_HINTS,
                  XCB_ATOM_WM_HINTS, atoms_[Atom::MOTIF_WM_HINTS],
                  atoms_[Atom::WM_PROTOCOLS], atoms_[Atom::NET_WM_STATE]});
  // Transients made before their parent.
  for (auto &[w, other] : surfaces_)
    if (other->parentWindow_ == window) {
      other->parent_ = &surface;
      other->parentChanged.emit();
    }
  if (!overrideRedirect) {
    clients_.push_back(window);
    stacking_.push_back(window);
    writeClientLists();
  }
  owner_.newSurface.emit(surface);
}

void Xwm::destroyed(xcb_window_t window) {
  const auto it = surfaces_.find(window);
  if (it == surfaces_.end())
    return;
  XWaylandSurface &surface = *it->second;
  if (focused_ == &surface)
    focused_ = nullptr;
  if (surface.surface_)
    dissociate(surface);
  for (auto &[w, other] : surfaces_)
    if (other->parent_ == &surface) {
      other->parent_ = nullptr;
      other->parentChanged.emit();
    }
  std::erase(clients_, window);
  std::erase(stacking_, window);
  // Emits destroying.
  surfaces_.erase(it);
  if (source_)
    writeClientLists();
}

void Xwm::readProperties(XWaylandSurface &surface,
                         std::initializer_list<xcb_atom_t> properties) {
  std::vector<xcb_get_property_cookie_t> cookies;
  for (const xcb_atom_t property : properties)
    cookies.push_back(xproto::requestProperty(c_, surface.window_, property));
  auto cookie = cookies.begin();
  for (const xcb_atom_t property : properties) {
    const auto reply = xproto::takeProperty(c_, *cookie++);
    apply(surface, property, reply.get());
  }
}

void Xwm::apply(XWaylandSurface &s, xcb_atom_t property,
                const xcb_get_property_reply_t *reply) {
  const xproto::Atoms &a = atoms_;
  if (property == XCB_ATOM_WM_NAME || property == a[Atom::NET_WM_NAME]) {
    const bool utf8 = property == a[Atom::NET_WM_NAME];
    // _NET_WM_NAME wins over WM_NAME while it is set.
    if (!utf8 && s.utf8Title_)
      return;
    std::string title = xproto::text(reply);
    if (utf8)
      s.utf8Title_ = reply && reply->value_len;
    if (title != s.title_) {
      s.title_ = std::move(title);
      s.titleChanged.emit();
    }
  } else if (property == XCB_ATOM_WM_CLASS) {
    auto [instance, appClass] = xproto::wmClass(reply);
    s.instance_ = std::move(instance);
    s.class_ = std::move(appClass);
    s.classChanged.emit();
  } else if (property == a[Atom::WM_WINDOW_ROLE]) {
    s.role_ = xproto::text(reply);
    s.roleChanged.emit();
  } else if (property == XCB_ATOM_WM_TRANSIENT_FOR) {
    s.parentWindow_ = xproto::window(reply);
    XWaylandSurface *parent = find(s.parentWindow_);
    // A loop of transients is cut where it would close.
    for (XWaylandSurface *p = parent; p; p = p->parent_)
      if (p == &s)
        parent = nullptr;
    if (parent != s.parent_) {
      s.parent_ = parent;
      s.parentChanged.emit();
    }
  } else if (property == a[Atom::NET_WM_PID]) {
    s.pid_ = static_cast<pid_t>(xproto::cardinal(reply));
  } else if (property == a[Atom::NET_WM_WINDOW_TYPE]) {
    s.windowTypes_ = xproto::windowTypes(a, reply);
    s.hintsChanged.emit();
  } else if (property == XCB_ATOM_WM_NORMAL_HINTS) {
    s.sizeHints_ = xproto::sizeHints(reply);
    s.hintsChanged.emit();
  } else if (property == XCB_ATOM_WM_HINTS) {
    s.wmHints_ = xproto::wmHints(reply);
    s.hintsChanged.emit();
  } else if (property == a[Atom::MOTIF_WM_HINTS]) {
    s.decorations_ = xproto::motifDecorations(reply);
    s.hintsChanged.emit();
  } else if (property == a[Atom::WM_PROTOCOLS]) {
    const auto protocols = xproto::atomList(reply);
    auto has = [&](Atom atom) {
      return std::ranges::find(protocols, a[atom]) != protocols.end();
    };
    s.deletes_ = has(Atom::WM_DELETE_WINDOW);
    s.takesFocus_ = has(Atom::WM_TAKE_FOCUS);
  } else if (property == a[Atom::NET_WM_STATE]) {
    // Once mapped the window manager owns it; before, the client says how
    // the window starts.
    if (s.windowMapped_)
      return;
    const auto state = xproto::atomList(reply);
    auto has = [&](Atom atom) {
      return std::ranges::find(state, a[atom]) != state.end();
    };
    s.modal_ = has(Atom::NET_WM_STATE_MODAL);
    s.fullscreen_ = has(Atom::NET_WM_STATE_FULLSCREEN);
    s.maximized_ = has(Atom::NET_WM_STATE_MAXIMIZED_VERT) &&
                   has(Atom::NET_WM_STATE_MAXIMIZED_HORZ);
    s.minimized_ = has(Atom::NET_WM_STATE_HIDDEN);
  } else if (property == a[Atom::NET_WM_ICON]) {
    s.iconChanged.emit();
  }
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
  for (auto &[window, s] : surfaces_)
    if (s->serial_ == serial) {
      associate(*s, surface);
      return;
    }
  Unpaired &unpaired = unpaired_[serial];
  unpaired.surface = &surface;
  unpaired.destroying =
      surface.destroying.connect([this, serial] { unpaired_.erase(serial); });
}

void Xwm::focus(XWaylandSurface *surface) {
  XWaylandSurface *previous = std::exchange(focused_, surface);
  if (previous && previous != surface) {
    previous->focused_ = false;
    previous->writeNetState();
  }
  xcb_window_t active = XCB_WINDOW_NONE;
  if (surface) {
    active = surface->window_;
    if (surface->wmHints_.input)
      xcb_set_input_focus(c_, XCB_INPUT_FOCUS_POINTER_ROOT, active,
                          XCB_CURRENT_TIME);
    if (surface->takesFocus_)
      xproto::sendProtocol(c_, atoms_, active, Atom::WM_TAKE_FOCUS,
                           XCB_CURRENT_TIME);
    surface->focused_ = true;
    surface->writeNetState();
  } else {
    xcb_set_input_focus(c_, XCB_INPUT_FOCUS_POINTER_ROOT, XCB_NONE,
                        XCB_CURRENT_TIME);
  }
  xproto::setWindows(c_, root_, atoms_[Atom::NET_ACTIVE_WINDOW], {&active, 1});
}

void Xwm::focusIn(const xcb_focus_in_event_t &event) {
  if (event.mode == XCB_NOTIFY_MODE_GRAB ||
      event.mode == XCB_NOTIFY_MODE_UNGRAB ||
      event.mode == XCB_NOTIFY_MODE_WHILE_GRABBED || !focused_ ||
      event.event == focused_->window_)
    return;
  // A client may move focus between its own windows, not take it from
  // another.
  const XWaylandSurface *requested = find(event.event);
  if (requested && requested->pid_ && requested->pid_ == focused_->pid_)
    return;
  focus(focused_);
}

void Xwm::writeClientLists() {
  xproto::setWindows(c_, root_, atoms_[Atom::NET_CLIENT_LIST], clients_);
  xproto::setWindows(c_, root_, atoms_[Atom::NET_CLIENT_LIST_STACKING],
                     stacking_);
}

void Xwm::clientMessage(const xcb_client_message_event_t &e) {
  const xproto::Atoms &a = atoms_;
  XWaylandSurface *s = find(e.window);
  if (!s)
    return;
  const std::uint32_t *data = e.data.data32;
  if (e.type == a[Atom::WL_SURFACE_SERIAL]) {
    s->serial_ = data[0] | std::uint64_t(data[1]) << 32;
    if (const auto it = unpaired_.find(s->serial_); it != unpaired_.end()) {
      Surface *surface = it->second.surface;
      unpaired_.erase(it);
      associate(*s, *surface);
    }
  } else if (e.type == a[Atom::NET_WM_STATE]) {
    const std::uint32_t action = data[0];
    auto names = [&](Atom atom) {
      return data[1] == a[atom] || data[2] == a[atom];
    };
    const bool fullscreen = names(Atom::NET_WM_STATE_FULLSCREEN);
    const bool maximize = names(Atom::NET_WM_STATE_MAXIMIZED_VERT) ||
                          names(Atom::NET_WM_STATE_MAXIMIZED_HORZ);
    const bool hidden = names(Atom::NET_WM_STATE_HIDDEN);
    if (names(Atom::NET_WM_STATE_MODAL)) {
      s->modal_ = xproto::applyStateAction(action, s->modal_);
      s->writeNetState();
      s->hintsChanged.emit();
    }
    if (!s->windowMapped_) {
      // Before mapping the client chooses how it starts.
      if (fullscreen)
        s->fullscreen_ = xproto::applyStateAction(action, s->fullscreen_);
      if (maximize)
        s->maximized_ = xproto::applyStateAction(action, s->maximized_);
      if (hidden)
        s->minimized_ = xproto::applyStateAction(action, s->minimized_);
      s->writeNetState();
      return;
    }
    if (fullscreen)
      s->requestFullscreen.emit(
          xproto::applyStateAction(action, s->fullscreen_));
    if (maximize)
      s->requestMaximize.emit(xproto::applyStateAction(action, s->maximized_));
    if (hidden)
      s->requestMinimize.emit(xproto::applyStateAction(action, s->minimized_));
  } else if (e.type == a[Atom::NET_WM_MOVERESIZE]) {
    const auto request = xproto::moveResize(data[2]);
    if (request && request->kind == xproto::MoveResize::Move)
      s->requestMove.emit();
    else if (request && request->kind == xproto::MoveResize::Resize)
      s->requestResize.emit(request->edges);
  } else if (e.type == a[Atom::NET_ACTIVE_WINDOW]) {
    s->requestActivate.emit();
  } else if (e.type == a[Atom::WM_CHANGE_STATE]) {
    if (data[0] == static_cast<std::uint32_t>(xproto::WmState::Iconic))
      s->requestMinimize.emit(true);
    else if (data[0] == static_cast<std::uint32_t>(xproto::WmState::Normal))
      s->requestMinimize.emit(false);
  }
}

void Xwm::handle(const xcb_generic_event_t *event) {
  if (selections_->handle(event))
    return;
  switch (event->response_type & 0x7f) {
  case XCB_CREATE_NOTIFY: {
    const auto &e = *reinterpret_cast<const xcb_create_notify_event_t *>(event);
    if (e.parent == root_)
      created(e.window, e.x, e.y, e.width, e.height, e.override_redirect);
    break;
  }
  case XCB_DESTROY_NOTIFY:
    destroyed(
        reinterpret_cast<const xcb_destroy_notify_event_t *>(event)->window);
    break;
  case XCB_REPARENT_NOTIFY: {
    const auto &e =
        *reinterpret_cast<const xcb_reparent_notify_event_t *>(event);
    if (e.parent != root_) {
      destroyed(e.window);
    } else if (!find(e.window)) {
      Freed<xcb_get_geometry_reply_t> geometry{
          xcb_get_geometry_reply(c_, xcb_get_geometry(c_, e.window), nullptr)};
      if (geometry)
        created(e.window, e.x, e.y, geometry->width, geometry->height,
                e.override_redirect);
    }
    break;
  }
  case XCB_CONFIGURE_REQUEST: {
    const auto &e =
        *reinterpret_cast<const xcb_configure_request_event_t *>(event);
    if (XWaylandSurface *s = find(e.window)) {
      const std::uint16_t mask = e.value_mask;
      s->requestConfigure.emit(
          {mask & XCB_CONFIG_WINDOW_X ? e.x : s->x_,
           mask & XCB_CONFIG_WINDOW_Y ? e.y : s->y_,
           mask & XCB_CONFIG_WINDOW_WIDTH ? e.width : s->width_,
           mask & XCB_CONFIG_WINDOW_HEIGHT ? e.height : s->height_, mask});
    }
    break;
  }
  case XCB_CONFIGURE_NOTIFY: {
    const auto &e =
        *reinterpret_cast<const xcb_configure_notify_event_t *>(event);
    XWaylandSurface *s = find(e.window);
    if (!s || (s->x_ == e.x && s->y_ == e.y && s->width_ == e.width &&
               s->height_ == e.height))
      break;
    s->x_ = e.x;
    s->y_ = e.y;
    s->width_ = e.width;
    s->height_ = e.height;
    s->geometryChanged.emit();
    break;
  }
  case XCB_MAP_REQUEST: {
    const auto &e = *reinterpret_cast<const xcb_map_request_event_t *>(event);
    if (XWaylandSurface *s = find(e.window)) {
      xproto::setWmState(c_, atoms_, e.window,
                         s->minimized_ ? xproto::WmState::Iconic
                                       : xproto::WmState::Normal);
      s->writeNetState();
    }
    xcb_map_window(c_, e.window);
    break;
  }
  case XCB_MAP_NOTIFY: {
    const auto &e = *reinterpret_cast<const xcb_map_notify_event_t *>(event);
    XWaylandSurface *s = find(e.window);
    if (!s)
      break;
    if (s->overrideRedirect_ != static_cast<bool>(e.override_redirect)) {
      s->overrideRedirect_ = e.override_redirect;
      if (s->overrideRedirect_) {
        std::erase(clients_, e.window);
        std::erase(stacking_, e.window);
      } else {
        clients_.push_back(e.window);
        stacking_.push_back(e.window);
      }
      writeClientLists();
      s->overrideRedirectChanged.emit();
    }
    s->windowMapped_ = true;
    s->updateMapped();
    break;
  }
  case XCB_UNMAP_NOTIFY: {
    const auto &e = *reinterpret_cast<const xcb_unmap_notify_event_t *>(event);
    XWaylandSurface *s = find(e.window);
    if (!s)
      break;
    s->windowMapped_ = false;
    // Xwayland drops the window's wl_surface with it.
    if (s->surface_)
      dissociate(*s);
    s->updateMapped();
    if (!s->overrideRedirect_)
      xproto::setWmState(c_, atoms_, e.window, xproto::WmState::Withdrawn);
    break;
  }
  case XCB_PROPERTY_NOTIFY: {
    const auto &e =
        *reinterpret_cast<const xcb_property_notify_event_t *>(event);
    if (XWaylandSurface *s = find(e.window))
      readProperties(*s, {e.atom});
    break;
  }
  case XCB_CLIENT_MESSAGE:
    clientMessage(*reinterpret_cast<const xcb_client_message_event_t *>(event));
    break;
  case XCB_FOCUS_IN:
    focusIn(*reinterpret_cast<const xcb_focus_in_event_t *>(event));
    break;
  default:
    break;
  }
}

void Xwm::setSeat(Seat *seat) { selections_->setSeat(seat); }

void Xwm::setCursor(const std::uint32_t *pixels, int width, int height,
                    int hotspotX, int hotspotY) {
  Freed<xcb_render_query_pict_formats_reply_t> formats{
      xcb_render_query_pict_formats_reply(c_, xcb_render_query_pict_formats(c_),
                                          nullptr)};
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
  const xcb_pixmap_t pixmap = xcb_generate_id(c_);
  xcb_create_pixmap(c_, 32, pixmap, root_, w, h);
  const xcb_gcontext_t gc = xcb_generate_id(c_);
  xcb_create_gc(c_, gc, pixmap, 0, nullptr);
  xcb_put_image(c_, XCB_IMAGE_FORMAT_Z_PIXMAP, pixmap, gc, w, h, 0, 0, 0, 32,
                static_cast<std::uint32_t>(width * height * 4),
                reinterpret_cast<const std::uint8_t *>(pixels));
  xcb_free_gc(c_, gc);
  const xcb_render_picture_t picture = xcb_generate_id(c_);
  xcb_render_create_picture(c_, picture, pixmap, format, 0, nullptr);
  xcb_free_pixmap(c_, pixmap);
  const xcb_cursor_t cursor = xcb_generate_id(c_);
  xcb_render_create_cursor(c_, cursor, picture,
                           static_cast<std::uint16_t>(hotspotX),
                           static_cast<std::uint16_t>(hotspotY));
  xcb_render_free_picture(c_, picture);
  xcb_change_window_attributes(c_, root_, XCB_CW_CURSOR, &cursor);
  if (cursor_)
    xcb_free_cursor(c_, cursor_);
  cursor_ = cursor;
  xcb_flush(c_);
}

} // namespace kwx::wayland
