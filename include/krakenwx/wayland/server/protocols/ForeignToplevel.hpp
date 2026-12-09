#pragma once

#include "krakenwx/core/Geometry.hpp"
#include "krakenwx/core/Signal.hpp"
#include "krakenwx/wayland/server/Display.hpp"

#include <wayland-server-core.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace kwx::wayland {

class OutputGlobal;
class Seat;
class Surface;
class ForeignToplevels;
struct ForeignToplevelProtocol;

// A window as taskbars and docks see it: published on
// ext_foreign_toplevel_list_v1 and zwlr_foreign_toplevel_manager_v1 (v3).
// Setters send at once; one `done` follows a batch of them.
class ForeignToplevel {
public:
  ~ForeignToplevel();
  ForeignToplevel(const ForeignToplevel &) = delete;
  ForeignToplevel &operator=(const ForeignToplevel &) = delete;

  // The toplevel of an ext_foreign_toplevel_handle_v1; nullptr once closed.
  static ForeignToplevel *fromExtHandle(wl_resource *handle);

  // Unique for the session (ext identifier).
  const std::string &identifier() const { return identifier_; }
  const std::string &title() const { return title_; }
  const std::string &appId() const { return appId_; }

  void setTitle(std::string title);
  void setAppId(std::string appId);
  void setMaximized(bool on) { setState(Maximized, on); }
  void setMinimized(bool on) { setState(Minimized, on); }
  void setActivated(bool on) { setState(Activated, on); }
  void setFullscreen(bool on) { setState(Fullscreen, on); }
  void outputEnter(OutputGlobal &output);
  void outputLeave(OutputGlobal &output);
  void setParent(ForeignToplevel *parent);

  // What wlr clients ask for; the compositor decides.
  Signal<bool> requestMaximize;
  Signal<bool> requestMinimize;
  // nullptr: the compositor picks the output.
  Signal<bool, OutputGlobal *> requestFullscreen;
  Signal<Seat &> requestActivate;
  Signal<> requestClose;
  // Where a client (a taskbar button) shows the window, for minimize
  // animations; an empty rect clears it.
  Signal<Surface &, const Rect &> setRectangle;

private:
  friend ForeignToplevels;
  friend ForeignToplevelProtocol;
  enum StateBit : std::uint32_t {
    Maximized = 1,
    Minimized = 2,
    Activated = 4,
    Fullscreen = 8,
  };
  ForeignToplevel(ForeignToplevels &owner, std::string identifier);
  void setState(StateBit bit, bool on);
  void sendState(wl_resource *handle) const;
  void scheduleDone();
  // Announces itself to a manager resource; `done` ends the batch at once.
  void announce(wl_resource *manager, bool done);
  void announceExt(wl_resource *list, bool done);
  wl_resource *handleFor(wl_resource *manager) const;

  ForeignToplevels *owner_;
  std::string identifier_;
  std::string title_;
  std::string appId_;
  std::uint32_t state_ = 0;
  ForeignToplevel *parent_ = nullptr;
  struct OnOutput {
    OutputGlobal *output;
    Signal<wl_resource *>::Connection bound;
    Signal<>::Connection destroying;
  };
  std::vector<std::unique_ptr<OnOutput>> outputs_;
  wl_list extHandles_;
  wl_list wlrHandles_;
  wl_event_source *done_ = nullptr;
};

// The two globals and the toplevels on them.
class ForeignToplevels {
public:
  static std::unique_ptr<ForeignToplevels> create(Display &display);
  ~ForeignToplevels();
  ForeignToplevels(const ForeignToplevels &) = delete;
  ForeignToplevels &operator=(const ForeignToplevels &) = delete;

  std::unique_ptr<ForeignToplevel> add();

private:
  friend ForeignToplevel;
  friend ForeignToplevelProtocol;
  explicit ForeignToplevels(Display &display) : display_(display) {}

  Display &display_;
  wl_global *extGlobal_ = nullptr;
  wl_global *wlrGlobal_ = nullptr;
  wl_list extLists_;
  wl_list wlrManagers_;
  std::vector<ForeignToplevel *> toplevels_;
  std::uint64_t nextId_ = 0;
};

} // namespace kwx::wayland
