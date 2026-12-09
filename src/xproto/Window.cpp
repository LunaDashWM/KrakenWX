#include "krakenwx/xproto/Window.hpp"

#include "krakenwx/xproto/WindowManager.hpp"

#include <algorithm>

namespace kwx::xproto {

Window::Window(WindowManager &manager, xcb_window_t window, int x, int y,
               int width, int height, bool overrideRedirect)
    : manager_(manager), window_(window), x_(x), y_(y), width_(width),
      height_(height), overrideRedirect_(overrideRedirect) {}

Window::~Window() = default;

std::vector<Icon> Window::icons() const {
  xcb_connection_t *c = manager_.c_;
  const auto reply = takeProperty(
      c, requestProperty(c, window_, manager_.atoms_[Atom::NET_WM_ICON]));
  return xproto::icons(reply.get());
}

void Window::configure(int x, int y, int width, int height) {
  const std::uint32_t values[] = {
      static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(y),
      static_cast<std::uint32_t>(std::max(width, 1)),
      static_cast<std::uint32_t>(std::max(height, 1)), 0};
  xcb_configure_window(manager_.c_, window_,
                       XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y |
                           XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT |
                           XCB_CONFIG_WINDOW_BORDER_WIDTH,
                       values);
}

void Window::activate(bool active) {
  if (active)
    manager_.focus(this);
  else if (manager_.focused_ == this)
    manager_.focus(nullptr);
}

void Window::close() {
  if (deletes_)
    sendProtocol(manager_.c_, manager_.atoms_, window_, Atom::WM_DELETE_WINDOW,
                 XCB_CURRENT_TIME);
  else
    xcb_kill_client(manager_.c_, window_);
}

void Window::setMaximized(bool maximized) {
  maximized_ = maximized;
  writeNetState();
}

void Window::setFullscreen(bool fullscreen) {
  fullscreen_ = fullscreen;
  writeNetState();
}

void Window::setMinimized(bool minimized) {
  minimized_ = minimized;
  if (viewable_ || minimized)
    setWmState(manager_.c_, manager_.atoms_, window_,
               minimized ? WmState::Iconic : WmState::Normal);
  writeNetState();
}

void Window::restack(Window *sibling, bool above) {
  const std::uint32_t mode =
      above ? XCB_STACK_MODE_ABOVE : XCB_STACK_MODE_BELOW;
  if (sibling) {
    const std::uint32_t values[] = {sibling->window_, mode};
    xcb_configure_window(
        manager_.c_, window_,
        XCB_CONFIG_WINDOW_SIBLING | XCB_CONFIG_WINDOW_STACK_MODE, values);
  } else {
    xcb_configure_window(manager_.c_, window_, XCB_CONFIG_WINDOW_STACK_MODE,
                         &mode);
  }
  if (overrideRedirect_)
    return;
  auto &stack = manager_.stacking_;
  std::erase(stack, window_);
  auto at = sibling ? std::ranges::find(stack, sibling->window_)
                    : (above ? stack.end() : stack.begin());
  if (sibling && above && at != stack.end())
    ++at;
  stack.insert(at, window_);
  manager_.writeClientLists();
}

void Window::writeNetState() {
  if (overrideRedirect_)
    return;
  const Atoms &a = manager_.atoms_;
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
  setAtoms(manager_.c_, window_, a[Atom::NET_WM_STATE], state);
}

} // namespace kwx::xproto
