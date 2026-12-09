#pragma once

#include "krakenwx/core/Signal.hpp"
#include "krakenwx/xproto/Window.hpp"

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

// An X window of XWayland, with the wl_surface XWayland shows it through.
// Shown once the X window is mapped and its wl_surface has a buffer.
class XWaylandSurface final : public xproto::Window {
public:
  // Its wl_surface, once XWayland associated one.
  Surface *surface() const { return surface_; }
  bool mapped() const { return mapped_; }
  XWaylandSurface *parent() const {
    return static_cast<XWaylandSurface *>(Window::parent());
  }

  Signal<> associated;
  Signal<> dissociated;
  Signal<> mapping;
  Signal<> unmapping;

private:
  friend Xwm;
  XWaylandSurface(Xwm &xwm, std::uint32_t window, int x, int y, int width,
                  int height, bool overrideRedirect);
  void viewableChanged() override;
  void updateMapped();

  Xwm &xwm_;
  Surface *surface_ = nullptr;
  Signal<>::Connection surfaceCommitted_;
  Signal<>::Connection surfaceDestroying_;
  bool mapped_ = false;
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
