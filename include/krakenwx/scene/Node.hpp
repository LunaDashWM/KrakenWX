#pragma once

#include "krakenwx/core/Matrix.hpp"
#include "krakenwx/core/Region.hpp"
#include "krakenwx/core/Signal.hpp"
#include "krakenwx/gfx/Buffer.hpp"
#include "krakenwx/render/Types.hpp"
#include "krakenwx/scene/Effects.hpp"

#include <memory>
#include <optional>
#include <vector>

namespace kwx::scene {

class Output;
class Scene;
class Snapshot;
class Tree;

// A node of the scene graph. Whoever creates a node owns it; destroying it
// takes it (and its subtree) off screen. A node whose tree goes first is
// detached until it is given a new parent.
class Node {
public:
  enum class Kind { Tree, Buffer, Rect };

  virtual ~Node();
  Node(const Node &) = delete;
  Node &operator=(const Node &) = delete;

  Kind kind() const { return kind_; }
  Tree *parent() const { return parent_; }
  Scene *scene() const;

  bool enabled() const { return enabled_; }
  void setEnabled(bool enabled);
  float x() const { return x_; }
  float y() const { return y_; }
  void setPosition(float x, float y);
  // Applied about (originX, originY), in the node's own units, before the
  // position: rotation, scale, skew, perspective.
  const Mat4 &transform() const { return transform_; }
  void setTransform(const Mat4 &transform, float originX = 0,
                    float originY = 0);
  float opacity() const { return opacity_; }
  void setOpacity(float opacity);
  // Shadow, backdrop blur, border, colour, dissolve, custom shader, mesh.
  const Effects &effects() const;
  void setEffects(Effects effects);

  // Whether hit-testing may return this node (a tree: anything in it).
  bool input() const { return input_; }
  void setInput(bool input) { input_ = input; }

  // Moves the node to the top of `parent`.
  void reparent(Tree &parent);
  void raiseToTop();
  void lowerToBottom();
  void placeAbove(Node &sibling);
  void placeBelow(Node &sibling);

  // The node's own units to its parent's.
  Mat4 localMatrix() const;
  // The node's own units to layout coordinates.
  Mat4 layoutMatrix() const;
  // Its own extent, in its own units (a tree has none of its own).
  virtual render::Box bounds() const { return {}; }

  void *data = nullptr;
  Signal<> destroying;

protected:
  Node(Kind kind, Tree *parent);
  // Whether it is in a scene, with every ancestor enabled.
  bool shown() const;
  // Damages what the subtree shows, wherever it is shown.
  void damage();
  // Damages `box` of a leaf, in its own units.
  void damage(const render::Box &box) const;
  // Runs `change` between damaging the old and the new appearance.
  template <typename Change> void changing(Change &&change) {
    damage();
    change();
    damage();
  }

private:
  friend Tree;
  friend Snapshot;
  void damageSubtree() const;
  void link(Tree &parent, std::size_t index);
  void unlink();

  Kind kind_;
  Tree *parent_ = nullptr;
  bool enabled_ = true;
  bool input_ = true;
  float x_ = 0;
  float y_ = 0;
  float originX_ = 0;
  float originY_ = 0;
  Mat4 transform_;
  float opacity_ = 1;
  std::unique_ptr<Effects> effects_;
};

// Groups children drawn in order, the last on top. A tree can clip its
// subtree, with rounded corners, and render it into an offscreen layer.
class Tree final : public Node {
public:
  explicit Tree(Tree &parent) : Node(Kind::Tree, &parent) {}
  ~Tree() override;

  const std::vector<Node *> &children() const { return children_; }

  // In the tree's own units; nullopt for no clip.
  const std::optional<render::Box> &clip() const { return clip_; }
  void setClip(std::optional<render::Box> clip);
  // Rounds the clip's corners (needs a clip).
  const render::Corners &corners() const { return corners_; }
  void setCorners(const render::Corners &corners);
  // Always render through a layer, for subtrees that change rarely but are
  // drawn transformed every frame.
  bool layer() const { return layer_; }
  void setLayer(bool layer);

  // What the subtree shows, in the tree's own units; for layers.
  render::Box contentBounds() const;

  // A part of the subtree changed, in the tree's own units. Emitted only while
  // connected (layer caches listen).
  Signal<const render::Box &> contentDamaged;

private:
  friend Node;
  friend Scene;
  explicit Tree(Scene &scene) : Node(Kind::Tree, nullptr), scene_(&scene) {}

  Scene *scene_ = nullptr;
  std::vector<Node *> children_;
  std::optional<render::Box> clip_;
  render::Corners corners_{};
  bool layer_ = false;
};

// A client surface or any other buffer.
class BufferNode final : public Node {
public:
  explicit BufferNode(Tree &parent) : Node(Kind::Buffer, &parent) {}
  ~BufferNode() override;

  const std::shared_ptr<gfx::Buffer> &buffer() const { return lock_.shared(); }
  // Shows `buffer` (null to show nothing). `damage`, in buffer pixels, says
  // what changed when the buffer stays the same; a new buffer is damaged
  // whole.
  void setBuffer(std::shared_ptr<gfx::Buffer> buffer,
                 const Region *damage = nullptr);
  // A sync file the GPU waits for before sampling the current buffer.
  void setAcquireFence(UniqueFd fence) { acquire_ = std::move(fence); }
  const UniqueFd &acquireFence() const { return acquire_; }

  // The size it is shown at, in its own units; 0 for the buffer's size.
  void setSize(float width, float height);
  // The part of the buffer shown, in buffer pixels after bufferTransform;
  // empty for all of it.
  const render::Box &source() const { return source_; }
  void setSource(const render::Box &source);
  // How the client rotated its buffer (wl_surface.set_buffer_transform).
  Transform bufferTransform() const { return bufferTransform_; }
  void setBufferTransform(Transform transform);
  render::Filter filter() const { return filter_; }
  void setFilter(render::Filter filter);
  const render::Corners &corners() const { return corners_; }
  void setCorners(const render::Corners &corners);
  // How the buffer's values relate to light.
  render::Transfer transfer() const { return transfer_; }
  void setTransfer(render::Transfer transfer);
  // Parts known to be opaque, in its own units; lets the scene skip what is
  // hidden behind them.
  const Region &opaqueRegion() const { return opaque_; }
  void setOpaqueRegion(Region opaque);
  // Where it takes input, in its own units; nullopt for everywhere.
  const std::optional<Region> &inputRegion() const { return inputRegion_; }
  void setInputRegion(std::optional<Region> region) {
    inputRegion_ = std::move(region);
  }

  render::Box bounds() const override;
  // The size of the buffer after bufferTransform.
  std::pair<int, int> bufferSize() const;

  // Pixels to upload before the next draw (pixel buffers only).
  Region &pendingUpload() { return pendingUpload_; }

  // Asks the outputs it shows on for a frame though nothing changed (a client
  // waits for a frame callback).
  void requestFrame() const;

  // After a frame showing it on `output` was submitted; clients get frame
  // callbacks from it.
  Signal<Output &> frameDone;
  // The outputs whose last submitted frame showed it.
  const std::vector<Output *> &outputs() const { return outputs_; }
  // A submitted frame of `output` showed it first, or no longer does (or the
  // output went).
  Signal<Output &> outputEnter;
  Signal<Output &> outputLeave;
  // When a frame sampling it was submitted, with that frame's sync file; the
  // buffer may be reused once it signals.
  Signal<int> sampled;

private:
  friend Output;
  friend Snapshot;
  gfx::BufferLock lock_;
  UniqueFd acquire_;
  float width_ = 0;
  float height_ = 0;
  render::Box source_;
  Transform bufferTransform_ = Transform::Normal;
  render::Filter filter_ = render::Filter::Linear;
  render::Corners corners_{};
  render::Transfer transfer_ = render::Transfer::Srgb;
  Region opaque_;
  std::optional<Region> inputRegion_;
  Region pendingUpload_;
  std::vector<Output *> outputs_;
};

// A solid, optionally rounded, rectangle.
class RectNode final : public Node {
public:
  RectNode(Tree &parent, float width, float height, render::Color color)
      : Node(Kind::Rect, &parent), width_(width), height_(height),
        color_(color) {
    damage();
  }
  ~RectNode() override { damage(); }

  void setSize(float width, float height);
  const render::Color &color() const { return color_; }
  void setColor(const render::Color &color);
  const render::Corners &corners() const { return corners_; }
  void setCorners(const render::Corners &corners);

  render::Box bounds() const override { return {0, 0, width_, height_}; }

private:
  friend Snapshot;
  float width_;
  float height_;
  render::Color color_;
  render::Corners corners_{};
};

// A frozen copy of a subtree that keeps its buffers (not their pixels) alive:
// open, close and workspace animations show it while the original changes or
// goes away. Buffers stay locked until the snapshot goes.
class Snapshot {
public:
  // Copies `source` and its enabled descendants under `parent`, with the
  // source's own transform relative to its parent.
  Snapshot(const Node &source, Tree &parent);

  Tree &tree() { return *tree_; }

private:
  void copy(const Node &source, Tree &into);

  std::unique_ptr<Tree> tree_;
  std::vector<std::unique_ptr<Node>> nodes_;
};

} // namespace kwx::scene
