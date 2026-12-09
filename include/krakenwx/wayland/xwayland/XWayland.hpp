#pragma once

#include "krakenwx/core/Signal.hpp"
#include "krakenwx/xproto/Properties.hpp"

#include <sys/types.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

struct wl_client;

namespace kwx::wayland {

class Compositor;
class Display;
class Seat;
class Surface;
class Xwm;
struct XWaylandServer;

// An X window of XWayland: its ICCCM and EWMH state, what the client asks
// for, and what the compositor decides. Shown once the X window is mapped
// and its wl_surface has a buffer.
class XWaylandSurface {
public:
  ~XWaylandSurface();
  XWaylandSurface(const XWaylandSurface &) = delete;
  XWaylandSurface &operator=(const XWaylandSurface &) = delete;

  std::uint32_t window() const { return window_; }
  // Its wl_surface, once XWayland associated one.
  Surface *surface() const { return surface_; }
  bool mapped() const { return mapped_; }
  // Menus and tooltips the compositor neither manages nor focuses.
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
  XWaylandSurface *parent() const { return parent_; }
  bool modal() const { return modal_; }
  std::uint32_t windowTypes() const { return windowTypes_; }
  const xproto::SizeHints &sizeHints() const { return sizeHints_; }
  const xproto::WmHints &wmHints() const { return wmHints_; }
  std::optional<bool> decorations() const { return decorations_; }
  // Whether activating it should give it keyboard focus (ICCCM input model).
  bool wantsFocus() const { return wmHints_.input || takesFocus_; }
  // _NET_WM_ICON, read now: every size it has.
  std::vector<xproto::Icon> icons() const;

  bool maximized() const { return maximized_; }
  bool fullscreen() const { return fullscreen_; }
  bool minimized() const { return minimized_; }

  void configure(int x, int y, int width, int height);
  void activate(bool active);
  // WM_DELETE_WINDOW, or the client is killed when it does not take it.
  void close();
  void setMaximized(bool maximized);
  void setFullscreen(bool fullscreen);
  void setMinimized(bool minimized);
  // Above or below `sibling`, or on top or at the bottom of every window.
  void restack(XWaylandSurface *sibling, bool above);

  struct ConfigureRequest {
    int x, y, width, height;
    // XCB_CONFIG_WINDOW_* bits of what the client asked for.
    std::uint16_t mask;
  };
  Signal<const ConfigureRequest &> requestConfigure;
  Signal<> requestMove;
  Signal<std::uint32_t> requestResize; // xproto::Edge bits
  Signal<bool> requestMaximize;
  Signal<bool> requestFullscreen;
  Signal<bool> requestMinimize;
  Signal<> requestActivate;

  Signal<> associated;
  Signal<> dissociated;
  Signal<> mapping;
  Signal<> unmapping;
  Signal<> geometryChanged;
  Signal<> titleChanged;
  Signal<> classChanged;
  Signal<> roleChanged;
  Signal<> parentChanged;
  Signal<> overrideRedirectChanged;
  // Size or WM hints, window type, decorations or modality.
  Signal<> hintsChanged;
  Signal<> iconChanged;
  Signal<> destroying;

private:
  friend Xwm;
  XWaylandSurface(Xwm &xwm, std::uint32_t window, int x, int y, int width,
                  int height, bool overrideRedirect);
  void writeNetState();
  void updateMapped();

  Xwm &xwm_;
  std::uint32_t window_;
  Surface *surface_ = nullptr;
  Signal<>::Connection surfaceCommitted_;
  Signal<>::Connection surfaceDestroying_;
  int x_, y_, width_, height_;
  bool overrideRedirect_;
  bool windowMapped_ = false;
  bool mapped_ = false;
  std::string title_;
  bool utf8Title_ = false;
  std::string class_;
  std::string instance_;
  std::string role_;
  pid_t pid_ = 0;
  std::uint32_t parentWindow_ = 0;
  XWaylandSurface *parent_ = nullptr;
  bool modal_ = false;
  std::uint32_t windowTypes_ = 0;
  xproto::SizeHints sizeHints_;
  xproto::WmHints wmHints_;
  std::optional<bool> decorations_;
  bool deletes_ = false;
  bool takesFocus_ = false;
  bool maximized_ = false;
  bool fullscreen_ = false;
  bool minimized_ = false;
  bool focused_ = false;
  std::uint64_t serial_ = 0;
};

struct XWaylandOptions {
  // Starts Xwayland when the first X client connects instead of at once.
  bool lazy = false;
  // Where the display's socket and lock file go (a private directory in
  // tests), and whether an abstract socket of the same name is made too.
  std::string socketDirectory = "/tmp/.X11-unix";
  std::string lockDirectory = "/tmp";
  bool abstractSocket = true;
  std::string program = "Xwayland";
};

// An X display served by a rootless Xwayland, and its window manager.
class XWayland {
public:
  static std::unique_ptr<XWayland> create(Display &display,
                                          Compositor &compositor,
                                          XWaylandOptions options = {});
  ~XWayland();
  XWayland(const XWayland &) = delete;
  XWayland &operator=(const XWayland &) = delete;

  // ":N", for DISPLAY.
  const std::string &displayName() const { return displayName_; }
  // Xwayland's Wayland client while it runs.
  wl_client *client() const;
  // The clipboard and primary selection are shared with `seat`'s.
  void setSeat(Seat *seat);
  // The root window's cursor: ARGB premultiplied, rows top to bottom.
  void setCursor(const std::uint32_t *pixels, int width, int height,
                 int hotspotX, int hotspotY);

  // Xwayland started and its window manager runs.
  Signal<> ready;
  Signal<XWaylandSurface &> newSurface;

private:
  friend XWaylandServer;
  friend Xwm;
  XWayland(Display &display, Compositor &compositor, XWaylandOptions options);

  Display &display_;
  Compositor &compositor_;
  XWaylandOptions options_;
  std::string displayName_;
  std::unique_ptr<XWaylandServer> server_;
  std::unique_ptr<Xwm> xwm_;
  Seat *seat_ = nullptr;
  struct Cursor {
    std::vector<std::uint32_t> pixels;
    int width, height, hotspotX, hotspotY;
  };
  std::optional<Cursor> cursor_;
};

} // namespace kwx::wayland
