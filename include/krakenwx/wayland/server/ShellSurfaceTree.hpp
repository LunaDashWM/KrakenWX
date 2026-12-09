#pragma once

#include "krakenwx/wayland/server/SurfaceTree.hpp"
#include "krakenwx/wayland/server/XdgShell.hpp"
#include "krakenwx/wayland/server/protocols/LayerShell.hpp"

#include <memory>
#include <optional>
#include <vector>

namespace kwx::wayland {

// A toplevel's, popup's or layer surface's SurfaceTree with its popups above
// it, each configured inside the popup bounds, placed where its geometry
// says and shown while it is mapped. The tree's origin is the surface's.
class ShellSurfaceTree {
public:
  ShellSurfaceTree(XdgSurface &xdg, scene::Tree &parent);
  ShellSurfaceTree(LayerSurface &layer, scene::Tree &parent);
  ~ShellSurfaceTree();
  ShellSurfaceTree(const ShellSurfaceTree &) = delete;
  ShellSurfaceTree &operator=(const ShellSurfaceTree &) = delete;

  scene::Tree &tree() { return tree_; }
  SurfaceTree &surfaceTree() { return surface_; }
  // Where popups (and theirs) must fit, relative to this surface's origin
  // (an output's area); unset, they go where they ask. Applies when a popup
  // is first configured or repositioned.
  void setPopupBounds(std::optional<Rect> bounds) { bounds_ = bounds; }

private:
  struct Popup {
    XdgPopup *popup;
    std::unique_ptr<ShellSurfaceTree> tree;
    Signal<>::Connection initialCommit;
    Signal<>::Connection committed;
    Signal<>::Connection repositioned;
    Signal<>::Connection mapping;
    Signal<>::Connection unmapping;
    Signal<>::Connection destroying;
  };
  void add(XdgPopup &popup);
  void place(Popup &popup) const;
  // Configures `popup` inside the root's popup bounds.
  void constrain(Popup &popup) const;
  // This surface's origin relative to the root's.
  Point offset() const;

  scene::Tree tree_;
  SurfaceTree surface_;
  // Popups are placed from its window geometry; nullptr for a layer surface.
  XdgSurface *xdg_ = nullptr;
  // The tree this one is a popup of; nullptr for the root.
  ShellSurfaceTree *parent_ = nullptr;
  std::optional<Rect> bounds_;
  std::vector<std::unique_ptr<Popup>> popups_;
  Signal<XdgPopup &>::Connection newPopup_;
  Signal<>::Connection committed_;
};

} // namespace kwx::wayland
