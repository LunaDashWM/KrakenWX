#pragma once

#include "krakenwx/core/Region.hpp"
#include "krakenwx/gfx/Buffer.hpp"
#include "krakenwx/xproto/WindowManager.hpp"

#include <memory>

namespace kwx::x11 {

class Connection;
class WindowManager;

// A top-level window of the X11 session, composited: what it shows is a
// dmabuf shared with the X server, and Damage says what changed.
class Window final : public xproto::Window {
public:
  // Its content while mapped; it changes as the client draws.
  const std::shared_ptr<gfx::Buffer> &buffer() const { return buffer_; }
  // Mapped and its content is there.
  bool mapped() const { return buffer_ != nullptr; }
  bool redirected() const { return redirected_; }
  Window *parent() const {
    return static_cast<Window *>(xproto::Window::parent());
  }

  Signal<> mapping;
  Signal<> unmapping;
  // A new buffer: the window was resized.
  Signal<> bufferChanged;
  // What the client drew, window-local.
  Signal<const Region &> damaged;

private:
  friend WindowManager;
  Window(WindowManager &manager, xcb_window_t window, int x, int y, int width,
         int height, bool overrideRedirect);
  void viewableChanged() override;
  void nameBuffer();
  void releaseBuffer();

  WindowManager &wm_;
  std::uint32_t damage_ = 0;
  xcb_pixmap_t pixmap_ = 0;
  std::shared_ptr<gfx::Buffer> buffer_;
  bool redirected_ = true;
  Signal<>::Connection resized_;
};

// The X11 session's window manager and compositing: every top-level window
// is redirected and shown through the compositor's scene.
class WindowManager final : public xproto::WindowManager {
public:
  // Fails when another window manager or compositor runs.
  static std::unique_ptr<WindowManager> create(Connection &connection);
  ~WindowManager() override;

  Window *find(xcb_window_t window) const {
    return static_cast<Window *>(xproto::WindowManager::find(window));
  }

  // Lets `window` reach the screen without the compositor (a fullscreen game
  // that tears or flips directly), or takes it back. Its buffer goes while
  // unredirected.
  void setRedirected(Window &window, bool redirected);

  Signal<Window &> newWindow;

private:
  friend Window;
  explicit WindowManager(Connection &connection);
  bool init();
  void damaged(const xcb_generic_event_t &event);

  std::unique_ptr<xproto::Window> createWindow(xcb_window_t window, int x,
                                               int y, int width, int height,
                                               bool overrideRedirect) override;
  void windowAdded(xproto::Window &window) override;
  void windowRemoved(xproto::Window &window) override;

  Connection &connection_;
  std::uint8_t damageEvent_ = 0;
  Signal<const xcb_generic_event_t &>::Connection events_;
};

} // namespace kwx::x11
