#pragma once

#include "krakenwx/scene/Node.hpp"

#include <array>
#include <memory>
#include <optional>
#include <vector>

namespace kwx::scene {

// What one target shows, back to front: leaves, and trees drawn through a
// layer (whose own subtree is collected separately).
struct Entry {
  // What of the node it draws.
  enum class Part { Content, Shadow, Backdrop, Border };
  Node *node;
  // The node's own units to target pixels (the z = 0 plane of its 4×4
  // transform).
  Mat3 matrix;
  float opacity;
  std::optional<Rect> clip;
  // Its pixels on the target, clipped.
  Rect bounds;
  Part part = Part::Content;
};

// A display in layout coordinates. It collects damage in buffer pixels and
// remembers recent frames' damage so a buffer of any age is repainted
// correctly.
class Output {
public:
  explicit Output(Scene &scene);
  ~Output();
  Output(const Output &) = delete;
  Output &operator=(const Output &) = delete;

  Scene *scene() const { return scene_; }
  int x() const { return x_; }
  int y() const { return y_; }
  void setPosition(int x, int y);
  // The size of its buffers, in pixels.
  int width() const { return width_; }
  int height() const { return height_; }
  void setSize(int width, int height);
  float scale() const { return scale_; }
  void setScale(float scale);
  Transform transform() const { return transform_; }
  void setTransform(Transform transform);
  // Compose in linear light and encode for the output (HDR, colour
  // management, night light); nullopt to blend sRGB values directly.
  const std::optional<render::Encoding> &encoding() const { return encoding_; }
  void setEncoding(std::optional<render::Encoding> encoding);

  // Leaves out one of the root's children (nullptr for none): what is drawn
  // on the output some other way, such as a cursor on its cursor plane.
  const Node *excluded() const { return excluded_; }
  void setExcluded(const Node *rootChild);

  // Its area in layout coordinates.
  render::Box layoutBox() const;
  // Layout coordinates to buffer pixels.
  Mat4 layoutToBuffer() const;

  void damageWhole();
  // Adds `box` in layout coordinates.
  void damageLayout(const render::Box &box);
  // Adds pixels of its buffers.
  void damageBuffer(const Region &damage);
  bool needsFrame() const { return !damage_.empty(); }
  // What must be repainted in a buffer last painted `age` frames ago (0 for
  // unknown).
  Region repaint(int age) const;
  // What changed since the last frame.
  const Region &damage() const { return damage_; }
  // The frame was painted: its damage moves into history.
  void painted();

  // Back to front, everything that shows on the output, and the trees among
  // them drawn through layers.
  std::vector<Entry> collect() const;
  // The buffer to scan out instead of compositing, when one opaque buffer
  // covers the whole output untouched.
  std::shared_ptr<gfx::Buffer> scanoutCandidate() const;
  // After a frame was submitted: emits frameDone on every buffer node it
  // shows, and outputEnter or outputLeave on those it shows first or no
  // longer.
  void sendFrameDone();

  // Damage appeared while there was none.
  Signal<> frameNeeded;
  Signal<> destroying;

private:
  friend Scene;
  friend BufferNode;
  void add(const Rect &rect);

  Scene *scene_;
  int x_ = 0;
  int y_ = 0;
  int width_ = 0;
  int height_ = 0;
  float scale_ = 1;
  Transform transform_ = Transform::Normal;
  std::optional<render::Encoding> encoding_;
  const Node *excluded_ = nullptr;
  Region damage_;
  std::array<Region, 3> history_;
  // The buffer nodes its last submitted frame showed.
  std::vector<BufferNode *> shown_;
};

class Scene {
public:
  Scene();
  ~Scene();
  Scene(const Scene &) = delete;
  Scene &operator=(const Scene &) = delete;

  Tree &root() { return *root_; }
  const std::vector<Output *> &outputs() const { return outputs_; }

  struct Hit {
    Node *node;
    // In the node's own units.
    double x;
    double y;
  };
  // The topmost enabled leaf taking input at (x, y) in layout coordinates,
  // through every transform and clip.
  std::optional<Hit> nodeAt(double x, double y) const;

  // Damages `box`, in layout coordinates, on every output but those leaving
  // out `from`, the root's child it comes from.
  void damage(const render::Box &box, const Node *from = nullptr);

private:
  friend Output;
  std::unique_ptr<Tree> root_;
  std::vector<Output *> outputs_;
};

// Collects what `tree`'s subtree shows through `toTarget` (the tree's own
// units to target pixels) inside `bounds`, back to front. Trees needing a
// layer are entries of their own. `skip` is a child of `tree` left out.
void collect(const Tree &tree, const Mat4 &toTarget, const Rect &bounds,
             std::vector<Entry> &entries, const Node *skip = nullptr);

// What a node shows, in its own units: a leaf's bounds, a tree's clip or
// content.
render::Box extent(const Node &node);
// The extent with what its effects draw outside it (shadow, mesh).
render::Box drawnExtent(const Node &node);
// Where a node's shadow is drawn, in its own units.
render::Box shadowBox(const Node &node, const Shadow &shadow);
// The corners of a node's shape.
render::Corners shape(const Node &node);

// Whether `tree` is drawn through an offscreen layer when shown through
// `toTarget`.
bool needsLayer(const Tree &tree, const Mat4 &toTarget);

// The quad of a leaf: its matrix applied to its whole extent, with the buffer
// transform and corners folded in.
render::Quad leafQuad(const Node &leaf, const Mat3 &matrix);
// The texels a buffer node samples; empty for all of them.
render::Box textureSource(const BufferNode &node);
// Target pixels covered by `box` under `matrix`, rounded out; everything when
// part of it is behind the viewer.
Rect project(const Mat3 &matrix, const render::Box &box);

} // namespace kwx::scene
