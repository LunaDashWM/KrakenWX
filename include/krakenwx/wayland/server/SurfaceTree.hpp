#pragma once

#include "krakenwx/scene/Node.hpp"
#include "krakenwx/wayland/server/Surface.hpp"

#include <memory>
#include <vector>

namespace kwx::wayland {

// A surface and its subsurfaces in the scene, kept in step with their
// commits. The surface's node carries the Surface in `data` for hit-tests;
// frame callbacks go out when a frame showing it is submitted.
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

  Surface *surface_;
  scene::Tree tree_;
  scene::BufferNode node_;
  std::vector<Child> children_;
  Signal<>::Connection committed_;
  Signal<Subsurface &>::Connection newSubsurface_;
  Signal<>::Connection destroying_;
  Signal<scene::Output &>::Connection frameDone_;
};

} // namespace kwx::wayland
