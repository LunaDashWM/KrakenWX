#pragma once

#include "krakenwx/scene/Node.hpp"
#include "krakenwx/wayland/server/Surface.hpp"

#include <memory>
#include <vector>

namespace kwx::wayland {

// A surface and its subsurfaces in the scene, kept in step with their
// commits. The surface's node carries the Surface in `data` for hit-tests;
// frame callbacks go out when a frame showing it is submitted. Surfaces are
// told which outputs (with an OutputGlobal) show them, and take the largest
// of their scales as preferred.
class SurfaceTree {
public:
  SurfaceTree(Surface &surface, scene::Tree &parent);
  ~SurfaceTree();
  SurfaceTree(const SurfaceTree &) = delete;
  SurfaceTree &operator=(const SurfaceTree &) = delete;

  scene::Tree &tree() { return tree_; }
  scene::BufferNode &node() { return node_; }
  // nullptr once the surface is gone.
  Surface *surface() const { return surface_; }

private:
  struct Child {
    Subsurface *subsurface;
    std::unique_ptr<SurfaceTree> tree;
    Signal<>::Connection destroying;
  };
  void add(Subsurface &subsurface);
  void update();
  void restack();
  void outputChanged(scene::Output &output, bool entered);

  Surface *surface_;
  scene::Tree tree_;
  scene::BufferNode node_;
  std::vector<Child> children_;
  Signal<>::Connection committed_;
  Signal<Subsurface &>::Connection newSubsurface_;
  Signal<>::Connection refreshNeeded_;
  Signal<>::Connection destroying_;
  Signal<scene::Output &>::Connection frameDone_;
  Signal<scene::Output &>::Connection outputEnter_;
  Signal<scene::Output &>::Connection outputLeave_;
};

} // namespace kwx::wayland
