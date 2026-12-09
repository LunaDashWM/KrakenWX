#pragma once

#include "krakenwx/core/Geometry.hpp"
#include "krakenwx/core/Signal.hpp"
#include "krakenwx/wayland/server/Display.hpp"
#include "krakenwx/wayland/server/Surface.hpp"

#include <memory>
#include <string>
#include <vector>

namespace kwx::wayland {

class OutputGlobal;
class XdgPopup;
struct LayerShellProtocol;

// What a layer surface asks for; applied with the surface's commit.
struct LayerState {
  enum class Layer { Background, Bottom, Top, Overlay };
  enum Anchor : std::uint32_t { Top = 1, Bottom = 2, Left = 4, Right = 8 };
  enum class Keyboard { None, Exclusive, OnDemand };

  // 0: as large as the anchors allow.
  int width = 0;
  int height = 0;
  std::uint32_t anchor = 0;
  // >0 reserves that much from the anchored edge, 0 moves out of other
  // surfaces' zones, -1 ignores them.
  int exclusiveZone = 0;
  int marginTop = 0;
  int marginRight = 0;
  int marginBottom = 0;
  int marginLeft = 0;
  Keyboard keyboard = Keyboard::None;
  Layer layer = Layer::Background;
  friend bool operator==(const LayerState &, const LayerState &) = default;
};

// zwlr_layer_surface_v1: panels, docks, wallpapers, notifications.
class LayerSurface final : public SurfaceRole {
public:
  ~LayerSurface() override;
  const char *name() const override { return "zwlr_layer_surface_v1"; }

  Surface &surface() const { return surface_; }
  const std::string &nameSpace() const { return namespace_; }
  // The output the client asked for; nullptr: the compositor picks.
  OutputGlobal *output() const { return output_; }
  const LayerState &current() const { return current_; }
  // Configured and with a buffer.
  bool mapped() const { return mapped_; }
  // The size last acknowledged and committed.
  Size size() const { return size_; }

  // The box on an output of `outputBox`, inside `usable` (the area other
  // surfaces' exclusive zones left), which this surface's own zone shrinks.
  Rect place(const Rect &outputBox, Rect &usable) const;
  std::uint32_t configure(int width, int height);
  // The surface goes away (its output went); the client should destroy it.
  void close();

  Signal<> initialCommit;
  Signal<> mapping;
  Signal<> unmapping;
  // A commit while mapped, after `current()` updated.
  Signal<> committed;
  Signal<XdgPopup &> newPopup;
  Signal<> destroying;

private:
  friend LayerShellProtocol;
  LayerSurface(Surface &surface, wl_resource *resource, OutputGlobal *output,
               LayerState::Layer layer, std::string nameSpace);
  bool precommit(const SurfaceState &pending) override;
  void applied() override;
  void unmap();

  Surface &surface_;
  wl_resource *resource_;
  OutputGlobal *output_;
  Signal<>::Connection outputDestroying_;
  std::string namespace_;
  LayerState pending_;
  LayerState current_;
  std::vector<std::pair<std::uint32_t, Size>> sent_;
  std::optional<Size> acked_;
  Size size_;
  bool configured_ = false;
  bool initialCommitted_ = false;
  bool mapped_ = false;
};

// zwlr_layer_shell_v1 v4.
class LayerShell {
public:
  static std::unique_ptr<LayerShell> create(Display &display);
  ~LayerShell();
  LayerShell(const LayerShell &) = delete;
  LayerShell &operator=(const LayerShell &) = delete;

  Signal<LayerSurface &> newSurface;

private:
  friend LayerShellProtocol;
  explicit LayerShell(wl_display *display);

  wl_global *global_ = nullptr;
  wl_list resources_;
};

} // namespace kwx::wayland
