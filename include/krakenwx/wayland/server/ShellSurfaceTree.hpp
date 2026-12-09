#pragma once

#include "krakenwx/wayland/server/SurfaceTree.hpp"
#include "krakenwx/wayland/server/XdgShell.hpp"
#include "krakenwx/wayland/server/protocols/LayerShell.hpp"

#include <memory>
#include <vector>

namespace kwx::wayland {

// A toplevel's, popup's or layer surface's SurfaceTree with its popups above
// it, each placed where its geometry says and shown while it is mapped. The
// tree's origin is the surface's.
class ShellSurfaceTree {
public:
  ShellSurfaceTree(XdgSurface &xdg, scene::Tree &parent);
  ShellSurfaceTree(LayerSurface &layer, scene::Tree &parent);
  ~ShellSurfaceTree();
  ShellSurfaceTree(const ShellSurfaceTree &) = delete;
  ShellSurfaceTree &operator=(const ShellSurfaceTree &) = delete;

  scene::Tree &tree() { return tree_; }
  SurfaceTree &surfaceTree() { return surface_; }

private:
  struct Popup {
    XdgPopup *popup;
    std::unique_ptr<ShellSurfaceTree> tree;
    Signal<>::Connection committed;
    Signal<>::Connection repositioned;
    Signal<>::Connection mapping;
    Signal<>::Connection unmapping;
    Signal<>::Connection destroying;
  };
  void add(XdgPopup &popup);
  void place(Popup &popup) const;

  scene::Tree tree_;
  SurfaceTree surface_;
  // Popups are placed from its window geometry; nullptr for a layer surface.
  XdgSurface *xdg_ = nullptr;
  std::vector<std::unique_ptr<Popup>> popups_;
  Signal<XdgPopup &>::Connection newPopup_;
  Signal<>::Connection committed_;
};

} // namespace kwx::wayland
