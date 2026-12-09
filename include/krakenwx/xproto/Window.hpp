#pragma once

#include "krakenwx/core/Signal.hpp"
#include "krakenwx/xproto/Properties.hpp"

#include <sys/types.h>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace kwx::xproto {

class WindowManager;

// A top-level X window as a window manager sees it: its ICCCM and EWMH
// state, what the client asks for, and what the window manager decides.
class Window {
public:
  virtual ~Window();
  Window(const Window &) = delete;
  Window &operator=(const Window &) = delete;

  xcb_window_t window() const { return window_; }
  // The X window is mapped.
  bool viewable() const { return viewable_; }
  // Menus and tooltips the window manager neither manages nor focuses.
  bool overrideRedirect() const { return overrideRedirect_; }
  int x() const { return x_; }
  int y() const { return y_; }
  int width() const { return width_; }
  int height() const { return height_; }

  const std::string &title() const { return title_; }
  const std::string &appClass() const { return class_; }
  const std::string &instance() const { return instance_; }
  const std::string &role() const { return role_; }
  pid_t pid() const { return pid_; }
  Window *parent() const { return parent_; }
  bool modal() const { return modal_; }
  std::uint32_t windowTypes() const { return windowTypes_; }
  const SizeHints &sizeHints() const { return sizeHints_; }
  const WmHints &wmHints() const { return wmHints_; }
  std::optional<bool> decorations() const { return decorations_; }
  // The screen edges it reserves (docks and panels).
  const Strut &strut() const { return strut_; }
  // Whether activating it should give it keyboard focus (ICCCM input model).
  bool wantsFocus() const { return wmHints_.input || takesFocus_; }
  // _NET_WM_ICON, read now: every size it has.
  std::vector<Icon> icons() const;

  bool maximized() const { return maximized_; }
  bool fullscreen() const { return fullscreen_; }
  bool minimized() const { return minimized_; }
  bool focused() const { return focused_; }

  void configure(int x, int y, int width, int height);
  void activate(bool active);
  // WM_DELETE_WINDOW, or the client is killed when it does not take it.
  void close();
  void setMaximized(bool maximized);
  void setFullscreen(bool fullscreen);
  void setMinimized(bool minimized);
  // Above or below `sibling`, or on top or at the bottom of every window.
  void restack(Window *sibling, bool above);

  struct ConfigureRequest {
    int x, y, width, height;
    // XCB_CONFIG_WINDOW_* bits of what the client asked for.
    std::uint16_t mask;
  };
  Signal<const ConfigureRequest &> requestConfigure;
  Signal<> requestMove;
  Signal<std::uint32_t> requestResize; // Edge bits
  Signal<bool> requestMaximize;
  Signal<bool> requestFullscreen;
  Signal<bool> requestMinimize;
  Signal<> requestActivate;

  Signal<> geometryChanged;
  Signal<> titleChanged;
  Signal<> classChanged;
  Signal<> roleChanged;
  Signal<> parentChanged;
  Signal<> overrideRedirectChanged;
  // Size or WM hints, window type, decorations or modality.
  Signal<> hintsChanged;
  Signal<> iconChanged;
  Signal<> strutChanged;
  Signal<> destroying;

protected:
  Window(WindowManager &manager, xcb_window_t window, int x, int y, int width,
         int height, bool overrideRedirect);
  // The X window was mapped or unmapped.
  virtual void viewableChanged() {}

  WindowManager &manager_;

private:
  friend WindowManager;
  void writeNetState();

  xcb_window_t window_;
  int x_, y_, width_, height_;
  bool overrideRedirect_;
  bool viewable_ = false;
  std::string title_;
  bool utf8Title_ = false;
  std::string class_;
  std::string instance_;
  std::string role_;
  pid_t pid_ = 0;
  xcb_window_t parentWindow_ = 0;
  Window *parent_ = nullptr;
  bool modal_ = false;
  std::uint32_t windowTypes_ = 0;
  SizeHints sizeHints_;
  WmHints wmHints_;
  std::optional<bool> decorations_;
  Strut strut_;
  // _NET_WM_STRUT_PARTIAL is set: it wins over _NET_WM_STRUT.
  bool partialStrut_ = false;
  bool deletes_ = false;
  bool takesFocus_ = false;
  bool maximized_ = false;
  bool fullscreen_ = false;
  bool minimized_ = false;
  bool focused_ = false;
};

} // namespace kwx::xproto
