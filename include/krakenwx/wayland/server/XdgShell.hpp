#pragma once

#include "krakenwx/core/Geometry.hpp"
#include "krakenwx/core/Signal.hpp"
#include "krakenwx/wayland/server/Display.hpp"
#include "krakenwx/wayland/server/Surface.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

struct wl_global;
struct wl_resource;

namespace kwx::wayland {

class LayerSurface;
class XdgPopup;
class XdgShell;
class XdgToplevel;
struct XdgBase;

// Where a popup goes, relative to its parent's window geometry.
struct XdgPositioner {
  enum Edge : std::uint32_t {
    None = 0,
    Top = 1,
    Bottom = 2,
    Left = 4,
    Right = 8
  };
  enum Adjust : std::uint32_t {
    SlideX = 1,
    SlideY = 2,
    FlipX = 4,
    FlipY = 8,
    ResizeX = 16,
    ResizeY = 32,
  };

  int width = 0;
  int height = 0;
  Rect anchorRect;
  // Edges of anchorRect the popup is anchored to (none: its centre), and the
  // direction it grows from there.
  std::uint32_t anchor = None;
  std::uint32_t gravity = None;
  std::uint32_t adjust = 0;
  int offsetX = 0;
  int offsetY = 0;
  bool reactive = false;

  // The box without constraints.
  Rect place() const;
  // The box moved, flipped or shrunk into `bounds` as `adjust` allows.
  Rect unconstrain(const Rect &bounds) const;
};

// An xdg_surface: the window part of a wl_surface, configured by serials.
class XdgSurface final : public SurfaceRole {
public:
  ~XdgSurface() override;
  const char *name() const override { return "xdg_surface"; }

  Surface &surface() const { return surface_; }
  XdgToplevel *toplevel() const { return toplevel_.get(); }
  XdgPopup *popup() const { return popup_.get(); }
  // Shown: configured and with a buffer.
  bool mapped() const { return mapped_; }
  // The window without its shadows, surface-local; the surface's size when
  // the client did not set it.
  Rect geometry() const;
  // Sends xdg_surface.configure after the role's configure event.
  std::uint32_t sendConfigure();

  // The client committed for the first time: configure it.
  Signal<> initialCommit;
  Signal<> mapping;
  Signal<> unmapping;
  // A commit while mapped, after `geometry()` and the role state updated.
  Signal<> committed;
  // The client acknowledged `serial`.
  Signal<std::uint32_t> acked;
  // A popup with this surface as its parent.
  Signal<XdgPopup &> newPopup;
  Signal<> destroying;

private:
  friend struct XdgProtocol;
  friend class XdgToplevel;
  friend class XdgPopup;
  XdgSurface(XdgShell &shell, Surface &surface, wl_resource *resource,
             XdgBase *base);
  bool precommit(const SurfaceState &state) override;
  void applied() override;
  void ack(std::uint32_t serial);
  // Unmapped (a null buffer, the role object went): back to unconfigured.
  void reset();

  XdgShell &shell_;
  Surface &surface_;
  wl_resource *resource_;
  XdgBase *base_;
  std::unique_ptr<XdgToplevel> toplevel_;
  std::unique_ptr<XdgPopup> popup_;
  std::optional<Rect> geometry_;
  std::optional<Rect> pendingGeometry_;
  // Configures sent and not acknowledged yet, oldest first.
  std::vector<std::uint32_t> configures_;
  bool configured_ = false;
  bool initialCommitted_ = false;
  bool mapped_ = false;
};

// What a toplevel is told to be.
struct XdgToplevelConfigure {
  // 0: the client chooses.
  int width = 0;
  int height = 0;
  bool maximized = false;
  bool fullscreen = false;
  bool resizing = false;
  bool activated = false;
  // XdgPositioner edges the window is tiled or constrained at.
  std::uint32_t tiled = 0;
  std::uint32_t constrained = 0;
  bool suspended = false;
  // The largest size worth having (the work area), sent when set.
  std::optional<Size> bounds;
  friend bool operator==(const XdgToplevelConfigure &,
                         const XdgToplevelConfigure &) = default;
};

class XdgToplevel {
public:
  static XdgToplevel *from(wl_resource *resource);
  ~XdgToplevel();

  XdgSurface &xdgSurface() const { return xdg_; }
  const std::string &title() const { return title_; }
  const std::string &appId() const { return appId_; }
  XdgToplevel *parent() const { return parent_; }
  // The layer surface this is a dialog of (a parent from xdg-foreign: a
  // shell's panel asked a portal for it); nullptr otherwise. Only one of
  // parent() and layerParent() is set.
  LayerSurface *layerParent() const { return layerParent_; }
  // Parents from another protocol (xdg-foreign). setParent() refuses a loop.
  bool setParent(XdgToplevel *parent);
  void setLayerParent(LayerSurface *parent);
  // 0: no limit.
  Size minSize() const { return minSize_; }
  Size maxSize() const { return maxSize_; }
  // What the client acknowledged and committed.
  const XdgToplevelConfigure &current() const { return current_; }

  // Sends the state; returns the serial the client acknowledges.
  std::uint32_t configure(const XdgToplevelConfigure &state);
  // Asks the client to close the window.
  void close();

  Signal<> titleChanged;
  Signal<> appIdChanged;
  Signal<> parentChanged;
  // Requests carry the input serial they answer.
  Signal<wl_resource *, std::uint32_t> requestMove;
  Signal<wl_resource *, std::uint32_t, std::uint32_t> requestResize;
  Signal<bool> requestMaximize;
  // The wl_output asked for, or nullptr.
  Signal<bool, wl_resource *> requestFullscreen;
  Signal<> requestMinimize;
  Signal<wl_resource *, std::uint32_t, int, int> requestWindowMenu;
  Signal<> destroying;

private:
  friend struct XdgProtocol;
  friend class XdgSurface;
  XdgToplevel(XdgSurface &xdg, wl_resource *resource);
  void acked(std::uint32_t serial);
  void applied();

  XdgSurface &xdg_;
  wl_resource *resource_;
  std::string title_;
  std::string appId_;
  XdgToplevel *parent_ = nullptr;
  LayerSurface *layerParent_ = nullptr;
  Signal<>::Connection parentDestroying_;
  Size minSize_;
  Size maxSize_;
  Size pendingMinSize_;
  Size pendingMaxSize_;
  XdgToplevelConfigure current_;
  std::optional<XdgToplevelConfigure> acked_;
  // Sent configures by serial, oldest first.
  std::vector<std::pair<std::uint32_t, XdgToplevelConfigure>> sent_;
};

class XdgPopup {
public:
  static XdgPopup *from(wl_resource *resource);
  ~XdgPopup();

  XdgSurface &xdgSurface() const { return xdg_; }
  // The parent's xdg_surface; nullptr for a popup whose parent comes from
  // another protocol (layer-shell), set through setParent().
  XdgSurface *parent() const { return parent_; }
  Surface *parentSurface() const { return parentSurface_; }
  void setParent(Surface &surface);
  const XdgPositioner &positioner() const { return positioner_; }
  // Relative to the parent's window geometry.
  const Rect &geometry() const { return geometry_; }

  // Sends `box` (relative to the parent's window geometry).
  std::uint32_t configure(const Rect &box);
  // Places the popup inside `bounds` (relative to the parent's window
  // geometry) and configures it.
  std::uint32_t unconstrain(const Rect &bounds);
  // The popup goes away (outside click, parent closed).
  void dismiss();

  Signal<wl_resource *, std::uint32_t> requestGrab;
  // The client changed the positioner; configure it again.
  Signal<> repositioned;
  Signal<> destroying;

private:
  friend struct XdgProtocol;
  friend class XdgSurface;
  XdgPopup(XdgSurface &xdg, XdgSurface *parent, wl_resource *resource,
           const XdgPositioner &positioner);
  void acked(std::uint32_t serial);
  void applied();

  XdgSurface &xdg_;
  XdgSurface *parent_;
  Surface *parentSurface_ = nullptr;
  wl_resource *resource_;
  XdgPositioner positioner_;
  Rect geometry_;
  std::optional<Rect> acked_;
  std::vector<std::pair<std::uint32_t, Rect>> sent_;
  std::uint32_t repositionToken_ = 0;
  bool repositionPending_ = false;
  bool dismissed_ = false;
  Signal<>::Connection parentDestroying_;
};

// xdg_wm_base. Lives as long as the Display.
class XdgShell {
public:
  static std::unique_ptr<XdgShell> create(Display &display);
  ~XdgShell();
  XdgShell(const XdgShell &) = delete;
  XdgShell &operator=(const XdgShell &) = delete;

  // Asks the client of `surface` whether it is alive; `pong` answers.
  void ping(XdgSurface &surface);

  Signal<XdgSurface &> newSurface;
  Signal<XdgToplevel &> newToplevel;
  Signal<XdgPopup &> newPopup;
  Signal<wl_client *> pong;

private:
  friend struct XdgProtocol;
  friend class XdgSurface;
  explicit XdgShell(wl_display *display);

  wl_display *display_;
  wl_global *global_ = nullptr;
  wl_list resources_;
};

} // namespace kwx::wayland
