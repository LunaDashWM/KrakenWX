#include "krakenwx/xproto/WindowManager.hpp"

#include <algorithm>
#include <cstdlib>

namespace kwx::xproto {

std::optional<MoveResize> moveResize(std::uint32_t direction) {
  static constexpr std::uint32_t kEdges[] = {
      Top | Left,     Top,    Top | Right,   Right,
      Bottom | Right, Bottom, Bottom | Left, Left};
  if (direction < 8)
    return MoveResize{MoveResize::Resize, kEdges[direction]};
  switch (direction) {
  case 8:  // move
  case 10: // move by keyboard
    return MoveResize{MoveResize::Move, 0};
  case 11:
    return MoveResize{MoveResize::Cancel, 0};
  default:
    return std::nullopt;
  }
}

bool applyStateAction(std::uint32_t action, bool current) {
  switch (action) {
  case 0:
    return false;
  case 1:
    return true;
  case 2:
    return !current;
  default:
    return current;
  }
}

bool becomeWindowManager(xcb_connection_t *c, const Atoms &atoms,
                         xcb_window_t root, xcb_window_t wmWindow,
                         std::string_view name,
                         std::span<const xcb_atom_t> supported) {
  const std::uint32_t mask = XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT |
                             XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY |
                             XCB_EVENT_MASK_PROPERTY_CHANGE;
  xcb_generic_error_t *error = xcb_request_check(
      c,
      xcb_change_window_attributes_checked(c, root, XCB_CW_EVENT_MASK, &mask));
  if (error) {
    std::free(error);
    return false;
  }
  for (const xcb_window_t window : {root, wmWindow})
    xcb_change_property(c, XCB_PROP_MODE_REPLACE, window,
                        atoms[Atom::NET_SUPPORTING_WM_CHECK], XCB_ATOM_WINDOW,
                        32, 1, &wmWindow);
  xcb_change_property(c, XCB_PROP_MODE_REPLACE, wmWindow,
                      atoms[Atom::NET_WM_NAME], atoms[Atom::UTF8_STRING], 8,
                      static_cast<std::uint32_t>(name.size()), name.data());
  setAtoms(c, root, atoms[Atom::NET_SUPPORTED], supported);
  for (const Atom selection : {Atom::WM_S0, Atom::NET_WM_CM_S0})
    xcb_set_selection_owner(c, wmWindow, atoms[selection], XCB_CURRENT_TIME);
  return true;
}

void setWmState(xcb_connection_t *c, const Atoms &atoms, xcb_window_t window,
                WmState state) {
  const std::uint32_t value[] = {static_cast<std::uint32_t>(state),
                                 XCB_WINDOW_NONE};
  xcb_change_property(c, XCB_PROP_MODE_REPLACE, window, atoms[Atom::WM_STATE],
                      atoms[Atom::WM_STATE], 32, 2, value);
}

void setAtoms(xcb_connection_t *c, xcb_window_t window, xcb_atom_t property,
              std::span<const xcb_atom_t> list) {
  xcb_change_property(c, XCB_PROP_MODE_REPLACE, window, property, XCB_ATOM_ATOM,
                      32, static_cast<std::uint32_t>(list.size()), list.data());
}

void setWindows(xcb_connection_t *c, xcb_window_t window, xcb_atom_t property,
                std::span<const xcb_window_t> list) {
  xcb_change_property(c, XCB_PROP_MODE_REPLACE, window, property,
                      XCB_ATOM_WINDOW, 32,
                      static_cast<std::uint32_t>(list.size()), list.data());
}

void sendProtocol(xcb_connection_t *c, const Atoms &atoms, xcb_window_t window,
                  Atom protocol, xcb_timestamp_t time) {
  xcb_client_message_event_t event{};
  event.response_type = XCB_CLIENT_MESSAGE;
  event.format = 32;
  event.window = window;
  event.type = atoms[Atom::WM_PROTOCOLS];
  event.data.data32[0] = atoms[protocol];
  event.data.data32[1] = time;
  xcb_send_event(c, 0, window, XCB_EVENT_MASK_NO_EVENT,
                 reinterpret_cast<const char *>(&event));
}

} // namespace kwx::xproto

namespace kwx::xproto {

namespace {

template <typename Reply> struct Freed {
  Reply *reply;
  ~Freed() { std::free(reply); }
  Reply *operator->() const { return reply; }
  explicit operator bool() const { return reply; }
};

} // namespace

WindowManager::WindowManager(xcb_connection_t *connection)
    : c_(connection), atoms_(Atoms::intern(connection)),
      root_(xcb_setup_roots_iterator(xcb_get_setup(connection)).data->root) {}

WindowManager::~WindowManager() = default;

void WindowManager::releaseWindows() {
  focused_ = nullptr;
  while (!windows_.empty())
    destroyed(windows_.begin()->first);
}

void WindowManager::setWorkArea(int x, int y, int width, int height) {
  const std::uint32_t area[] = {
      static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(y),
      static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height)};
  xcb_change_property(c_, XCB_PROP_MODE_REPLACE, root_,
                      atoms_[Atom::NET_WORKAREA], XCB_ATOM_CARDINAL, 32, 4,
                      area);
}

bool WindowManager::manage(std::string_view name) {
  const xcb_screen_t *screen = xcb_setup_roots_iterator(xcb_get_setup(c_)).data;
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
      atoms_[Atom::NET_WM_STRUT],
      atoms_[Atom::NET_WM_STRUT_PARTIAL],
      atoms_[Atom::NET_WORKAREA],
  };
  if (!becomeWindowManager(c_, atoms_, root_, wmWindow_, name, supported))
    return false;
  // Windows that were there before.
  Freed<xcb_query_tree_reply_t> tree{
      xcb_query_tree_reply(c_, xcb_query_tree(c_, root_), nullptr)};
  if (tree) {
    const xcb_window_t *children = xcb_query_tree_children(tree.reply);
    for (int i = 0; i < xcb_query_tree_children_length(tree.reply); ++i) {
      const xcb_window_t child = children[i];
      Freed<xcb_get_window_attributes_reply_t> attributes{
          xcb_get_window_attributes_reply(
              c_, xcb_get_window_attributes(c_, child), nullptr)};
      Freed<xcb_get_geometry_reply_t> geometry{
          xcb_get_geometry_reply(c_, xcb_get_geometry(c_, child), nullptr)};
      if (!attributes || !geometry || child == wmWindow_)
        continue;
      created(child, geometry->x, geometry->y, geometry->width,
              geometry->height, attributes->override_redirect);
      if (attributes->map_state != XCB_MAP_STATE_UNMAPPED)
        setViewable(*find(child), true);
    }
  }
  writeClientLists();
  return true;
}

Window *WindowManager::find(xcb_window_t window) const {
  const auto it = windows_.find(window);
  return it == windows_.end() ? nullptr : it->second.get();
}

std::vector<Window *> WindowManager::windows() const {
  std::vector<Window *> result;
  result.reserve(windows_.size());
  for (const auto &[id, window] : windows_)
    result.push_back(window.get());
  return result;
}

void WindowManager::watchProperties(xcb_window_t window) {
  const std::uint32_t mask =
      XCB_EVENT_MASK_PROPERTY_CHANGE |
      (find(window) ? XCB_EVENT_MASK_FOCUS_CHANGE : XCB_EVENT_MASK_NO_EVENT);
  xcb_change_window_attributes(c_, window, XCB_CW_EVENT_MASK, &mask);
}

void WindowManager::created(xcb_window_t window, int x, int y, int width,
                            int height, bool overrideRedirect) {
  if (window == wmWindow_ || find(window) ||
      std::ranges::find(ignored_, window) != ignored_.end())
    return;
  const std::uint32_t mask =
      XCB_EVENT_MASK_PROPERTY_CHANGE | XCB_EVENT_MASK_FOCUS_CHANGE;
  xcb_change_window_attributes(c_, window, XCB_CW_EVENT_MASK, &mask);
  Window &w = *windows_
                   .emplace(window, createWindow(window, x, y, width, height,
                                                 overrideRedirect))
                   .first->second;
  readProperties(w, {XCB_ATOM_WM_NAME, atoms_[Atom::NET_WM_NAME],
                     XCB_ATOM_WM_CLASS, atoms_[Atom::WM_WINDOW_ROLE],
                     XCB_ATOM_WM_TRANSIENT_FOR, atoms_[Atom::NET_WM_PID],
                     atoms_[Atom::NET_WM_WINDOW_TYPE], XCB_ATOM_WM_NORMAL_HINTS,
                     XCB_ATOM_WM_HINTS, atoms_[Atom::MOTIF_WM_HINTS],
                     atoms_[Atom::WM_PROTOCOLS], atoms_[Atom::NET_WM_STATE],
                     atoms_[Atom::NET_WM_STRUT_PARTIAL],
                     atoms_[Atom::NET_WM_STRUT]});
  // Transients made before their parent.
  for (auto &[id, other] : windows_)
    if (other->parentWindow_ == window && !other->parent_) {
      other->parent_ = &w;
      other->parentChanged.emit();
    }
  if (!overrideRedirect) {
    clients_.push_back(window);
    stacking_.push_back(window);
    writeClientLists();
  }
  windowAdded(w);
}

void WindowManager::ignore(xcb_window_t window) {
  ignored_.push_back(window);
  destroyed(window);
}

void WindowManager::destroyed(xcb_window_t window) {
  const auto it = windows_.find(window);
  if (it == windows_.end())
    return;
  Window &w = *it->second;
  if (focused_ == &w)
    focused_ = nullptr;
  windowRemoved(w);
  for (auto &[id, other] : windows_)
    if (other->parent_ == &w) {
      other->parent_ = nullptr;
      other->parentChanged.emit();
    }
  std::erase(clients_, window);
  std::erase(stacking_, window);
  w.destroying.emit();
  windows_.erase(it);
  writeClientLists();
}

void WindowManager::readProperties(
    Window &w, std::initializer_list<xcb_atom_t> properties) {
  std::vector<xcb_get_property_cookie_t> cookies;
  for (const xcb_atom_t property : properties)
    cookies.push_back(requestProperty(c_, w.window_, property));
  auto cookie = cookies.begin();
  for (const xcb_atom_t property : properties) {
    const auto reply = takeProperty(c_, *cookie++);
    apply(w, property, reply.get());
  }
}

void WindowManager::apply(Window &w, xcb_atom_t property,
                          const xcb_get_property_reply_t *reply) {
  const Atoms &a = atoms_;
  if (property == XCB_ATOM_WM_NAME || property == a[Atom::NET_WM_NAME]) {
    const bool utf8 = property == a[Atom::NET_WM_NAME];
    // _NET_WM_NAME wins over WM_NAME while it is set.
    if (!utf8 && w.utf8Title_)
      return;
    std::string title = text(reply);
    if (utf8)
      w.utf8Title_ = reply && reply->value_len;
    if (title != w.title_) {
      w.title_ = std::move(title);
      w.titleChanged.emit();
    }
  } else if (property == XCB_ATOM_WM_CLASS) {
    auto [instance, appClass] = wmClass(reply);
    w.instance_ = std::move(instance);
    w.class_ = std::move(appClass);
    w.classChanged.emit();
  } else if (property == a[Atom::WM_WINDOW_ROLE]) {
    w.role_ = text(reply);
    w.roleChanged.emit();
  } else if (property == XCB_ATOM_WM_TRANSIENT_FOR) {
    w.parentWindow_ = window(reply);
    Window *parent = find(w.parentWindow_);
    // A loop of transients is cut where it would close.
    for (Window *p = parent; p; p = p->parent_)
      if (p == &w)
        parent = nullptr;
    if (parent != w.parent_) {
      w.parent_ = parent;
      w.parentChanged.emit();
    }
  } else if (property == a[Atom::NET_WM_PID]) {
    w.pid_ = static_cast<pid_t>(cardinal(reply));
  } else if (property == a[Atom::NET_WM_WINDOW_TYPE]) {
    w.windowTypes_ = windowTypes(a, reply);
    w.hintsChanged.emit();
  } else if (property == XCB_ATOM_WM_NORMAL_HINTS) {
    w.sizeHints_ = sizeHints(reply);
    w.hintsChanged.emit();
  } else if (property == XCB_ATOM_WM_HINTS) {
    w.wmHints_ = wmHints(reply);
    w.hintsChanged.emit();
  } else if (property == a[Atom::MOTIF_WM_HINTS]) {
    w.decorations_ = motifDecorations(reply);
    w.hintsChanged.emit();
  } else if (property == a[Atom::WM_PROTOCOLS]) {
    const auto protocols = atomList(reply);
    auto has = [&](Atom atom) {
      return std::ranges::find(protocols, a[atom]) != protocols.end();
    };
    w.deletes_ = has(Atom::WM_DELETE_WINDOW);
    w.takesFocus_ = has(Atom::WM_TAKE_FOCUS);
  } else if (property == a[Atom::NET_WM_STATE]) {
    // Once mapped the window manager owns it; before, the client says how
    // the window starts.
    if (w.viewable_)
      return;
    const auto state = atomList(reply);
    auto has = [&](Atom atom) {
      return std::ranges::find(state, a[atom]) != state.end();
    };
    w.modal_ = has(Atom::NET_WM_STATE_MODAL);
    w.fullscreen_ = has(Atom::NET_WM_STATE_FULLSCREEN);
    w.maximized_ = has(Atom::NET_WM_STATE_MAXIMIZED_VERT) &&
                   has(Atom::NET_WM_STATE_MAXIMIZED_HORZ);
    w.minimized_ = has(Atom::NET_WM_STATE_HIDDEN);
  } else if (property == a[Atom::NET_WM_STRUT_PARTIAL] ||
             property == a[Atom::NET_WM_STRUT]) {
    const bool partial = property == a[Atom::NET_WM_STRUT_PARTIAL];
    const auto value = xproto::strut(reply);
    if (!partial && w.partialStrut_)
      return;
    if (partial)
      w.partialStrut_ = value.has_value();
    const Strut next = value.value_or(Strut{});
    if (next != w.strut_) {
      w.strut_ = next;
      w.strutChanged.emit();
    }
  } else if (property == a[Atom::NET_WM_ICON]) {
    w.iconChanged.emit();
  }
}

void WindowManager::setViewable(Window &w, bool viewable) {
  if (w.viewable_ == viewable)
    return;
  w.viewable_ = viewable;
  if (!viewable && !w.overrideRedirect_)
    setWmState(c_, atoms_, w.window_, WmState::Withdrawn);
  w.viewableChanged();
}

void WindowManager::focus(Window *w) {
  Window *previous = std::exchange(focused_, w);
  if (previous && previous != w) {
    previous->focused_ = false;
    previous->writeNetState();
  }
  xcb_window_t active = XCB_WINDOW_NONE;
  if (w) {
    active = w->window_;
    if (w->wmHints_.input)
      xcb_set_input_focus(c_, XCB_INPUT_FOCUS_POINTER_ROOT, active,
                          XCB_CURRENT_TIME);
    if (w->takesFocus_)
      sendProtocol(c_, atoms_, active, Atom::WM_TAKE_FOCUS, XCB_CURRENT_TIME);
    w->focused_ = true;
    w->writeNetState();
  } else {
    xcb_set_input_focus(c_, XCB_INPUT_FOCUS_POINTER_ROOT, XCB_NONE,
                        XCB_CURRENT_TIME);
  }
  setWindows(c_, root_, atoms_[Atom::NET_ACTIVE_WINDOW], {&active, 1});
}

void WindowManager::focusIn(const xcb_focus_in_event_t &event) {
  if (event.mode == XCB_NOTIFY_MODE_GRAB ||
      event.mode == XCB_NOTIFY_MODE_UNGRAB ||
      event.mode == XCB_NOTIFY_MODE_WHILE_GRABBED || !focused_ ||
      event.event == focused_->window_)
    return;
  // A client may move focus between its own windows, not take it from
  // another.
  const Window *requested = find(event.event);
  if (requested && requested->pid_ && requested->pid_ == focused_->pid_)
    return;
  focus(focused_);
}

void WindowManager::writeClientLists() {
  if (!wmWindow_)
    return;
  setWindows(c_, root_, atoms_[Atom::NET_CLIENT_LIST], clients_);
  setWindows(c_, root_, atoms_[Atom::NET_CLIENT_LIST_STACKING], stacking_);
}

void WindowManager::message(const xcb_client_message_event_t &e) {
  const Atoms &a = atoms_;
  Window *w = find(e.window);
  if (!w || clientMessage(*w, e))
    return;
  const std::uint32_t *data = e.data.data32;
  if (e.type == a[Atom::NET_WM_STATE]) {
    const std::uint32_t action = data[0];
    auto names = [&](Atom atom) {
      return data[1] == a[atom] || data[2] == a[atom];
    };
    const bool fullscreen = names(Atom::NET_WM_STATE_FULLSCREEN);
    const bool maximize = names(Atom::NET_WM_STATE_MAXIMIZED_VERT) ||
                          names(Atom::NET_WM_STATE_MAXIMIZED_HORZ);
    const bool hidden = names(Atom::NET_WM_STATE_HIDDEN);
    if (names(Atom::NET_WM_STATE_MODAL)) {
      w->modal_ = applyStateAction(action, w->modal_);
      w->writeNetState();
      w->hintsChanged.emit();
    }
    if (!w->viewable_) {
      // Before mapping the client chooses how it starts.
      if (fullscreen)
        w->fullscreen_ = applyStateAction(action, w->fullscreen_);
      if (maximize)
        w->maximized_ = applyStateAction(action, w->maximized_);
      if (hidden)
        w->minimized_ = applyStateAction(action, w->minimized_);
      w->writeNetState();
      return;
    }
    if (fullscreen)
      w->requestFullscreen.emit(applyStateAction(action, w->fullscreen_));
    if (maximize)
      w->requestMaximize.emit(applyStateAction(action, w->maximized_));
    if (hidden)
      w->requestMinimize.emit(applyStateAction(action, w->minimized_));
  } else if (e.type == a[Atom::NET_WM_MOVERESIZE]) {
    const auto request = moveResize(data[2]);
    if (request && request->kind == MoveResize::Move)
      w->requestMove.emit();
    else if (request && request->kind == MoveResize::Resize)
      w->requestResize.emit(request->edges);
  } else if (e.type == a[Atom::NET_ACTIVE_WINDOW]) {
    w->requestActivate.emit();
  } else if (e.type == a[Atom::WM_CHANGE_STATE]) {
    if (data[0] == static_cast<std::uint32_t>(WmState::Iconic))
      w->requestMinimize.emit(true);
    else if (data[0] == static_cast<std::uint32_t>(WmState::Normal))
      w->requestMinimize.emit(false);
  }
}

bool WindowManager::handle(const xcb_generic_event_t *event) {
  switch (event->response_type & 0x7f) {
  case XCB_CREATE_NOTIFY: {
    const auto &e = *reinterpret_cast<const xcb_create_notify_event_t *>(event);
    if (e.parent == root_)
      created(e.window, e.x, e.y, e.width, e.height, e.override_redirect);
    return true;
  }
  case XCB_DESTROY_NOTIFY:
    destroyed(
        reinterpret_cast<const xcb_destroy_notify_event_t *>(event)->window);
    return true;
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
    return true;
  }
  case XCB_CONFIGURE_REQUEST: {
    const auto &e =
        *reinterpret_cast<const xcb_configure_request_event_t *>(event);
    if (Window *w = find(e.window)) {
      const std::uint16_t mask = e.value_mask;
      w->requestConfigure.emit(
          {mask & XCB_CONFIG_WINDOW_X ? e.x : w->x_,
           mask & XCB_CONFIG_WINDOW_Y ? e.y : w->y_,
           mask & XCB_CONFIG_WINDOW_WIDTH ? e.width : w->width_,
           mask & XCB_CONFIG_WINDOW_HEIGHT ? e.height : w->height_, mask});
    }
    return true;
  }
  case XCB_CONFIGURE_NOTIFY: {
    const auto &e =
        *reinterpret_cast<const xcb_configure_notify_event_t *>(event);
    Window *w = find(e.window);
    if (!w || (w->x_ == e.x && w->y_ == e.y && w->width_ == e.width &&
               w->height_ == e.height))
      return w;
    w->x_ = e.x;
    w->y_ = e.y;
    w->width_ = e.width;
    w->height_ = e.height;
    w->geometryChanged.emit();
    return true;
  }
  case XCB_MAP_REQUEST: {
    const auto &e = *reinterpret_cast<const xcb_map_request_event_t *>(event);
    if (Window *w = find(e.window)) {
      setWmState(c_, atoms_, e.window,
                 w->minimized_ ? WmState::Iconic : WmState::Normal);
      w->writeNetState();
    }
    xcb_map_window(c_, e.window);
    return true;
  }
  case XCB_MAP_NOTIFY: {
    const auto &e = *reinterpret_cast<const xcb_map_notify_event_t *>(event);
    Window *w = find(e.window);
    if (!w)
      return false;
    if (w->overrideRedirect_ != static_cast<bool>(e.override_redirect)) {
      w->overrideRedirect_ = e.override_redirect;
      if (w->overrideRedirect_) {
        std::erase(clients_, e.window);
        std::erase(stacking_, e.window);
      } else {
        clients_.push_back(e.window);
        stacking_.push_back(e.window);
      }
      writeClientLists();
      w->overrideRedirectChanged.emit();
    }
    setViewable(*w, true);
    return true;
  }
  case XCB_UNMAP_NOTIFY: {
    const auto &e = *reinterpret_cast<const xcb_unmap_notify_event_t *>(event);
    Window *w = find(e.window);
    if (!w)
      return false;
    setViewable(*w, false);
    return true;
  }
  case XCB_PROPERTY_NOTIFY: {
    const auto &e =
        *reinterpret_cast<const xcb_property_notify_event_t *>(event);
    Window *w = find(e.window);
    if (!w)
      return false;
    readProperties(*w, {e.atom});
    return true;
  }
  case XCB_CLIENT_MESSAGE:
    message(*reinterpret_cast<const xcb_client_message_event_t *>(event));
    return true;
  case XCB_FOCUS_IN:
    focusIn(*reinterpret_cast<const xcb_focus_in_event_t *>(event));
    return true;
  default:
    return false;
  }
}

} // namespace kwx::xproto
