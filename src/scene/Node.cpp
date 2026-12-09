#include "krakenwx/scene/Node.hpp"

#include "krakenwx/scene/Scene.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace kwx::scene {

namespace {

constexpr float kEverywhere = 1e9f;

// The bounds of `box` under the z = 0 plane of `matrix`.
render::Box mapBox(const Mat4 &matrix, const render::Box &box) {
  const Mat3 plane = matrix.plane();
  float left = INFINITY, top = INFINITY, right = -INFINITY, bottom = -INFINITY;
  for (const auto &[x, y] : {std::array{box.x, box.y},
                             {box.x + box.width, box.y},
                             {box.x, box.y + box.height},
                             {box.x + box.width, box.y + box.height}}) {
    if (plane(2, 0) * x + plane(2, 1) * y + plane(2, 2) <= 1e-6f)
      return {-kEverywhere, -kEverywhere, 2 * kEverywhere, 2 * kEverywhere};
    const auto point = plane.apply(x, y);
    left = std::min(left, point[0]);
    top = std::min(top, point[1]);
    right = std::max(right, point[0]);
    bottom = std::max(bottom, point[1]);
  }
  return {left, top, right - left, bottom - top};
}

render::Box intersect(const render::Box &a, const render::Box &b) {
  const float left = std::max(a.x, b.x), top = std::max(a.y, b.y);
  const float right = std::min(a.x + a.width, b.x + b.width);
  const float bottom = std::min(a.y + a.height, b.y + b.height);
  return {left, top, std::max(0.0f, right - left),
          std::max(0.0f, bottom - top)};
}

render::Box unite(const render::Box &a, const render::Box &b) {
  if (a.empty())
    return b;
  if (b.empty())
    return a;
  const float left = std::min(a.x, b.x), top = std::min(a.y, b.y);
  return {left, top, std::max(a.x + a.width, b.x + b.width) - left,
          std::max(a.y + a.height, b.y + b.height) - top};
}

} // namespace

render::Box extent(const Node &node) {
  if (node.kind() != Node::Kind::Tree)
    return node.bounds();
  const auto &tree = static_cast<const Tree &>(node);
  return tree.clip() ? *tree.clip() : tree.contentBounds();
}

render::Box shadowBox(const Node &node, const Shadow &shadow) {
  const render::Box shape = extent(node);
  const float margin = 1.5f * shadow.radius + shadow.spread;
  return {shape.x - margin + shadow.x, shape.y - margin + shadow.y,
          shape.width + 2 * margin, shape.height + 2 * margin};
}

render::Box drawnExtent(const Node &node) {
  render::Box box = extent(node);
  const Effects &effects = node.effects();
  if (effects.mesh)
    box = unite(box, effects.mesh->bounds());
  if (effects.shadow)
    box = unite(box, shadowBox(node, *effects.shadow));
  return box;
}

render::Corners shape(const Node &node) {
  switch (node.kind()) {
  case Node::Kind::Buffer:
    return static_cast<const BufferNode &>(node).corners();
  case Node::Kind::Rect:
    return static_cast<const RectNode &>(node).corners();
  case Node::Kind::Tree:
    break;
  }
  const auto &tree = static_cast<const Tree &>(node);
  return tree.clip() ? tree.corners() : render::Corners{};
}

Node::Node(Kind kind, Tree *parent) : kind_(kind) {
  if (parent)
    link(*parent, parent->children_.size());
}

Node::~Node() {
  destroying.emit();
  unlink();
}

Scene *Node::scene() const {
  const Node *node = this;
  while (node->parent_)
    node = node->parent_;
  return node->kind_ == Kind::Tree ? static_cast<const Tree *>(node)->scene_
                                   : nullptr;
}

void Node::link(Tree &parent, std::size_t index) {
  parent_ = &parent;
  parent.children_.insert(
      parent.children_.begin() + static_cast<std::ptrdiff_t>(index), this);
}

void Node::unlink() {
  if (!parent_)
    return;
  std::erase(parent_->children_, this);
  parent_ = nullptr;
}

bool Node::shown() const {
  for (const Node *node = this; node; node = node->parent_) {
    if (!node->enabled_)
      return false;
    if (!node->parent_)
      return node->kind_ == Kind::Tree &&
             static_cast<const Tree *>(node)->scene_;
  }
  return false;
}

void Node::damage() {
  if (shown())
    damageSubtree();
}

void Node::damageSubtree() const {
  if (!enabled_)
    return;
  if (effects_)
    damage(drawnExtent(*this));
  if (kind_ != Kind::Tree) {
    if (!effects_)
      damage(bounds());
    return;
  }
  for (const Node *child : static_cast<const Tree *>(this)->children_)
    child->damageSubtree();
}

void Node::damage(const render::Box &box) const {
  render::Box area = box;
  const Node *node = this;
  // The root's child it comes from.
  const Node *from = nullptr;
  while (!area.empty()) {
    Tree *parent = node->parent_;
    if (!parent) {
      if (auto *scene = static_cast<const Tree *>(node)->scene_)
        scene->damage(area, from);
      return;
    }
    if (!parent->parent_)
      from = node;
    area = mapBox(node->localMatrix(), area);
    if (!parent->contentDamaged.empty())
      parent->contentDamaged.emit(area);
    if (parent->clip_)
      area = intersect(area, *parent->clip_);
    node = parent;
  }
}

void Node::setEnabled(bool enabled) {
  if (enabled_ == enabled)
    return;
  changing([&] { enabled_ = enabled; });
}

void Node::setPosition(float x, float y) {
  if (x_ == x && y_ == y)
    return;
  changing([&] {
    x_ = x;
    y_ = y;
  });
}

void Node::setTransform(const Mat4 &transform, float originX, float originY) {
  changing([&] {
    transform_ = transform;
    originX_ = originX;
    originY_ = originY;
  });
}

const Effects &Node::effects() const {
  static const Effects none;
  return effects_ ? *effects_ : none;
}

void Node::setEffects(Effects effects) {
  changing([&] {
    if (effects.empty())
      effects_.reset();
    else if (effects_)
      *effects_ = std::move(effects);
    else
      effects_ = std::make_unique<Effects>(std::move(effects));
  });
}

void Node::setOpacity(float opacity) {
  opacity = std::clamp(opacity, 0.0f, 1.0f);
  if (opacity_ == opacity)
    return;
  opacity_ = opacity;
  damage();
}

void Node::reparent(Tree &parent) {
  for (const Node *node = &parent; node; node = node->parent_)
    if (node == this)
      return;
  changing([&] {
    unlink();
    link(parent, parent.children_.size());
  });
}

void Node::raiseToTop() {
  if (!parent_ || parent_->children_.back() == this)
    return;
  auto &children = parent_->children_;
  const auto it = std::ranges::find(children, this);
  std::rotate(it, it + 1, children.end());
  damage();
}

void Node::lowerToBottom() {
  if (!parent_ || parent_->children_.front() == this)
    return;
  auto &children = parent_->children_;
  const auto it = std::ranges::find(children, this);
  std::rotate(children.begin(), it, it + 1);
  damage();
}

void Node::placeAbove(Node &sibling) {
  if (&sibling == this || !parent_ || sibling.parent_ != parent_)
    return;
  Tree &parent = *parent_;
  unlink();
  const auto index = std::ranges::find(parent.children_, &sibling) -
                     parent.children_.begin() + 1;
  link(parent, static_cast<std::size_t>(index));
  damage();
}

void Node::placeBelow(Node &sibling) {
  if (&sibling == this || !parent_ || sibling.parent_ != parent_)
    return;
  Tree &parent = *parent_;
  unlink();
  const auto index =
      std::ranges::find(parent.children_, &sibling) - parent.children_.begin();
  link(parent, static_cast<std::size_t>(index));
  damage();
}

Mat4 Node::localMatrix() const {
  if (transform_.m == Mat4::identity().m)
    return Mat4::translate(x_, y_);
  return Mat4::translate(x_ + originX_, y_ + originY_) * transform_ *
         Mat4::translate(-originX_, -originY_);
}

Mat4 Node::layoutMatrix() const {
  Mat4 matrix = localMatrix();
  for (const Node *node = parent_; node; node = node->parent_)
    matrix = node->localMatrix() * matrix;
  return matrix;
}

Tree::~Tree() {
  damage();
  for (Node *child : children_)
    child->parent_ = nullptr;
  children_.clear();
}

void Tree::setClip(std::optional<render::Box> clip) {
  changing([&] { clip_ = clip; });
}

void Tree::setCorners(const render::Corners &corners) {
  if (corners_ == corners)
    return;
  corners_ = corners;
  damage();
}

void Tree::setLayer(bool layer) {
  if (layer_ == layer)
    return;
  layer_ = layer;
  damage();
}

render::Box Tree::contentBounds() const {
  render::Box bounds;
  for (const Node *child : children_)
    if (child->enabled())
      if (const auto box = drawnExtent(*child); !box.empty())
        bounds = unite(bounds, mapBox(child->localMatrix(), box));
  return bounds;
}

BufferNode::~BufferNode() {
  for (Output *output : outputs_)
    std::erase(output->shown_, this);
  damage();
}

void BufferNode::setBuffer(std::shared_ptr<gfx::Buffer> buffer,
                           const Region *damaged) {
  acquire_.reset();
  const bool pixels = buffer && !buffer->dmabuf() && !buffer->solidColor();
  if (buffer && buffer == lock_.shared()) {
    const Region whole(Rect(0, 0, buffer->width(), buffer->height()));
    const Region &changed = damaged ? *damaged : whole;
    if (pixels)
      pendingUpload_.add(changed);
    if (!shown())
      return;
    // Buffer pixels to the node's own units.
    const render::Quad quad = leafQuad(*this, Mat3::identity());
    const render::Box source = textureSource(*this);
    const float sourceX = source.empty() ? 0 : source.x;
    const float sourceY = source.empty() ? 0 : source.y;
    const float sourceWidth =
        source.empty() ? static_cast<float>(buffer->width()) : source.width;
    const float sourceHeight =
        source.empty() ? static_cast<float>(buffer->height()) : source.height;
    const Mat4 toNode = Mat4::fromPlane(quad.transform) *
                        Mat4::scale(1 / sourceWidth, 1 / sourceHeight) *
                        Mat4::translate(-sourceX, -sourceY);
    for (const auto &box : changed.boxes())
      damage(intersect(mapBox(toNode, {static_cast<float>(box.x1),
                                       static_cast<float>(box.y1),
                                       static_cast<float>(box.x2 - box.x1),
                                       static_cast<float>(box.y2 - box.y1)}),
                       bounds()));
    return;
  }
  changing([&] {
    lock_ = gfx::BufferLock(std::move(buffer));
    pendingUpload_.clear();
    if (pixels)
      pendingUpload_.add(Rect(0, 0, lock_->width(), lock_->height()));
  });
}

void BufferNode::setSize(float width, float height) {
  if (width_ == width && height_ == height)
    return;
  changing([&] {
    width_ = width;
    height_ = height;
  });
}

void BufferNode::setSource(const render::Box &source) {
  changing([&] { source_ = source; });
}

void BufferNode::setBufferTransform(Transform transform) {
  if (bufferTransform_ == transform)
    return;
  changing([&] { bufferTransform_ = transform; });
}

void BufferNode::setFilter(render::Filter filter) {
  if (filter_ == filter)
    return;
  filter_ = filter;
  damage();
}

void BufferNode::setCorners(const render::Corners &corners) {
  if (corners_ == corners)
    return;
  corners_ = corners;
  damage();
}

void BufferNode::setTransfer(render::Transfer transfer) {
  if (transfer_ == transfer)
    return;
  transfer_ = transfer;
  damage();
}

void BufferNode::setOpaqueRegion(Region opaque) { opaque_ = std::move(opaque); }

std::pair<int, int> BufferNode::bufferSize() const {
  if (!lock_)
    return {0, 0};
  if (swapsAxes(bufferTransform_))
    return {lock_->height(), lock_->width()};
  return {lock_->width(), lock_->height()};
}

render::Box BufferNode::bounds() const {
  if (width_ > 0 && height_ > 0)
    return {0, 0, width_, height_};
  if (!lock_)
    return {};
  if (!source_.empty())
    return {0, 0, source_.width, source_.height};
  const auto [width, height] = bufferSize();
  return {0, 0, static_cast<float>(width), static_cast<float>(height)};
}

void RectNode::setSize(float width, float height) {
  if (width_ == width && height_ == height)
    return;
  changing([&] {
    width_ = width;
    height_ = height;
  });
}

void RectNode::setColor(const render::Color &color) {
  color_ = color;
  damage();
}

void RectNode::setCorners(const render::Corners &corners) {
  if (corners_ == corners)
    return;
  corners_ = corners;
  damage();
}

Snapshot::Snapshot(const Node &source, Tree &parent)
    : tree_(std::make_unique<Tree>(parent)) {
  if (source.kind() == Node::Kind::Tree) {
    const auto &tree = static_cast<const Tree &>(source);
    tree_->setClip(tree.clip());
    tree_->setCorners(tree.corners());
    tree_->setLayer(tree.layer());
    tree_->setPosition(source.x_, source.y_);
    tree_->setTransform(source.transform_, source.originX_, source.originY_);
    tree_->setOpacity(source.opacity_);
    tree_->setEffects(source.effects());
    for (const Node *child : tree.children())
      copy(*child, *tree_);
  } else {
    copy(source, *tree_);
  }
}

void Snapshot::copy(const Node &source, Tree &into) {
  if (!source.enabled())
    return;
  std::unique_ptr<Node> node;
  switch (source.kind()) {
  case Node::Kind::Tree: {
    const auto &from = static_cast<const Tree &>(source);
    auto tree = std::make_unique<Tree>(into);
    tree->setClip(from.clip());
    tree->setCorners(from.corners());
    tree->setLayer(from.layer());
    for (const Node *child : from.children())
      copy(*child, *tree);
    node = std::move(tree);
    break;
  }
  case Node::Kind::Buffer: {
    const auto &from = static_cast<const BufferNode &>(source);
    auto buffer = std::make_unique<BufferNode>(into);
    buffer->lock_ = from.lock_;
    buffer->acquire_ = from.acquire_.duplicate();
    buffer->width_ = from.width_;
    buffer->height_ = from.height_;
    buffer->source_ = from.source_;
    buffer->bufferTransform_ = from.bufferTransform_;
    buffer->filter_ = from.filter_;
    buffer->corners_ = from.corners_;
    buffer->transfer_ = from.transfer_;
    buffer->opaque_ = from.opaque_;
    buffer->setInput(false);
    node = std::move(buffer);
    break;
  }
  case Node::Kind::Rect: {
    const auto &from = static_cast<const RectNode &>(source);
    auto rect = std::make_unique<RectNode>(into, from.width_, from.height_,
                                           from.color_);
    rect->setCorners(from.corners_);
    rect->setInput(false);
    node = std::move(rect);
    break;
  }
  }
  node->x_ = source.x_;
  node->y_ = source.y_;
  node->transform_ = source.transform_;
  node->originX_ = source.originX_;
  node->originY_ = source.originY_;
  node->opacity_ = source.opacity_;
  if (source.effects_)
    node->effects_ = std::make_unique<Effects>(*source.effects_);
  node->damage();
  nodes_.push_back(std::move(node));
}

void BufferNode::requestFrame() const {
  Scene *owner = scene();
  if (!owner || !shown())
    return;
  const Mat4 toLayout = layoutMatrix();
  for (Output *output : owner->outputs()) {
    const Rect area =
        project((output->layoutToBuffer() * toLayout).plane(), bounds());
    if (!area.intersected(Rect(0, 0, output->width(), output->height()))
             .isEmpty())
      output->frameNeeded.emit();
  }
}

} // namespace kwx::scene
