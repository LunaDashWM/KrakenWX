#include "krakenwx/scene/Scene.hpp"

#include "krakenwx/gfx/Format.hpp"

#include <algorithm>
#include <climits>
#include <cmath>
#include <utility>

namespace kwx::scene {

namespace {

constexpr Rect kEverywhere(INT_MIN / 4, INT_MIN / 4, INT_MAX / 2, INT_MAX / 2);

int countLeaves(const Tree &tree, int limit) {
  int count = 0;
  for (const Node *child : tree.children()) {
    if (!child->enabled() || child->opacity() <= 0)
      continue;
    if (child->kind() == Node::Kind::Tree)
      count += countLeaves(static_cast<const Tree &>(*child), limit - count);
    else if (!child->bounds().empty())
      ++count;
    if (count >= limit)
      break;
  }
  return count;
}

void visit(const Node &node, const Mat4 &parent, float opacity,
           const std::optional<Rect> &clip, const Rect &bounds,
           std::vector<Entry> &entries) {
  if (!node.enabled())
    return;
  const float alpha = opacity * node.opacity();
  if (alpha <= 0)
    return;
  const Mat4 matrix = parent * node.localMatrix();
  const Mat3 plane = matrix.plane();
  const Rect limit = clip ? bounds.intersected(*clip) : bounds;
  const auto push = [&](const render::Box &box, Entry::Part part) {
    const Rect area = project(plane, box).intersected(limit);
    if (!area.isEmpty())
      entries.push_back(
          {const_cast<Node *>(&node), plane, alpha, clip, area, part});
  };
  const Effects &effects = node.effects();
  const render::Box own = extent(node);
  if (own.empty() || (node.kind() == Node::Kind::Buffer &&
                      !static_cast<const BufferNode &>(node).buffer()))
    return;
  if (effects.shadow)
    push(shadowBox(node, *effects.shadow), Entry::Part::Shadow);
  if (effects.backdrop)
    push(own, Entry::Part::Backdrop);
  if (node.kind() != Node::Kind::Tree ||
      needsLayer(static_cast<const Tree &>(node), matrix)) {
    push(effects.mesh ? effects.mesh->bounds() : own, Entry::Part::Content);
  } else {
    const auto &tree = static_cast<const Tree &>(node);
    std::optional<Rect> inner = clip;
    if (tree.clip()) {
      const Rect area = project(plane, *tree.clip());
      inner = inner ? inner->intersected(area) : area;
    }
    if (!inner || !inner->isEmpty())
      for (const Node *child : tree.children())
        visit(*child, matrix, alpha, inner, bounds, entries);
  }
  if (effects.border)
    push(own, Entry::Part::Border);
}

void forEachBuffer(const Node &node, auto &&callback) {
  if (!node.enabled())
    return;
  if (node.kind() == Node::Kind::Buffer)
    callback(const_cast<BufferNode &>(static_cast<const BufferNode &>(node)));
  else if (node.kind() == Node::Kind::Tree)
    for (const Node *child : static_cast<const Tree &>(node).children())
      forEachBuffer(*child, callback);
}

// The image size an output's buffer holds before its transform.
std::pair<int, int> imageSize(int width, int height, Transform transform) {
  return swapsAxes(transform) ? std::pair{height, width}
                              : std::pair{width, height};
}

} // namespace

Rect project(const Mat3 &matrix, const render::Box &box) {
  float left = INFINITY, top = INFINITY, right = -INFINITY, bottom = -INFINITY;
  for (const auto &[x, y] : {std::array{box.x, box.y},
                             {box.x + box.width, box.y},
                             {box.x, box.y + box.height},
                             {box.x + box.width, box.y + box.height}}) {
    if (matrix(2, 0) * x + matrix(2, 1) * y + matrix(2, 2) <= 1e-6f)
      return kEverywhere;
    const auto point = matrix.apply(x, y);
    left = std::min(left, point[0]);
    top = std::min(top, point[1]);
    right = std::max(right, point[0]);
    bottom = std::max(bottom, point[1]);
  }
  const auto clamp = [](float v) {
    constexpr float limit = 1 << 29;
    return std::clamp(v, -limit, limit);
  };
  const int x0 = static_cast<int>(std::floor(clamp(left)));
  const int y0 = static_cast<int>(std::floor(clamp(top)));
  const int x1 = static_cast<int>(std::ceil(clamp(right)));
  const int y1 = static_cast<int>(std::ceil(clamp(bottom)));
  return {x0, y0, x1 - x0, y1 - y0};
}

bool needsLayer(const Tree &tree, const Mat4 &toTarget) {
  if (tree.layer() || tree.effects().content())
    return true;
  if (tree.clip() &&
      (render::rounded(tree.corners()) || !toTarget.plane().rectilinear()))
    return true;
  return tree.opacity() < 1 && countLeaves(tree, 2) > 1;
}

void collect(const Tree &tree, const Mat4 &toTarget, const Rect &bounds,
             std::vector<Entry> &entries, const Node *skip) {
  for (const Node *child : tree.children())
    if (child != skip)
      visit(*child, toTarget, 1, std::nullopt, bounds, entries);
}

render::Quad leafQuad(const Node &leaf, const Mat3 &matrix) {
  const render::Box box = leaf.bounds();
  if (leaf.kind() == Node::Kind::Rect)
    return {matrix * Mat3::scale(box.width, box.height), box.width, box.height,
            static_cast<const RectNode &>(leaf).corners()};
  const auto &node = static_cast<const BufferNode &>(leaf);
  const Transform transform = node.bufferTransform();
  if (transform == Transform::Normal)
    return {matrix * Mat3::scale(box.width, box.height), box.width, box.height,
            node.corners()};
  // Quad units are texture units; the node's own units are rotated from them.
  Mat3 toNode;
  transformMatrix(transform, 1, 1).invert(toNode);
  render::Quad quad{matrix * Mat3::scale(box.width, box.height) * toNode,
                    box.width,
                    box.height,
                    {}};
  if (swapsAxes(transform))
    std::swap(quad.width, quad.height);
  constexpr std::array<std::array<float, 2>, 4> corners{
      {{0, 0}, {1, 0}, {1, 1}, {0, 1}}};
  for (std::size_t i = 0; i < 4; ++i) {
    const auto shown = toNode.apply(corners[i][0], corners[i][1]);
    const auto at = std::ranges::find_if(corners, [&](const auto &c) {
      return std::abs(c[0] - shown[0]) < 0.5f &&
             std::abs(c[1] - shown[1]) < 0.5f;
    });
    quad.radii[i] =
        node.corners()[static_cast<std::size_t>(at - corners.begin())];
  }
  return quad;
}

render::Box textureSource(const BufferNode &node) {
  const render::Box &source = node.source();
  if (source.empty() || node.bufferTransform() == Transform::Normal)
    return source;
  const auto [width, height] = node.bufferSize();
  const Mat3 toTexels =
      transformMatrix(node.bufferTransform(), static_cast<float>(width),
                      static_cast<float>(height));
  const auto a = toTexels.apply(source.x, source.y);
  const auto b =
      toTexels.apply(source.x + source.width, source.y + source.height);
  return {std::min(a[0], b[0]), std::min(a[1], b[1]), std::abs(b[0] - a[0]),
          std::abs(b[1] - a[1])};
}

Output::Output(Scene &scene) : scene_(&scene) {
  scene.outputs_.push_back(this);
}

Output::~Output() {
  destroying.emit();
  for (BufferNode *node : std::exchange(shown_, {})) {
    std::erase(node->outputs_, this);
    node->outputLeave.emit(*this);
  }
  if (scene_)
    std::erase(scene_->outputs_, this);
}

void Output::setPosition(int x, int y) {
  x_ = x;
  y_ = y;
  damageWhole();
}

void Output::setSize(int width, int height) {
  width_ = width;
  height_ = height;
  damageWhole();
}

void Output::setScale(float scale) {
  scale_ = scale;
  damageWhole();
}

void Output::setTransform(Transform transform) {
  transform_ = transform;
  damageWhole();
}

void Output::setEncoding(std::optional<render::Encoding> encoding) {
  encoding_ = encoding;
  damageWhole();
}

render::Box Output::layoutBox() const {
  const auto [width, height] = imageSize(width_, height_, transform_);
  return {static_cast<float>(x_), static_cast<float>(y_),
          static_cast<float>(width) / scale_,
          static_cast<float>(height) / scale_};
}

Mat4 Output::layoutToBuffer() const {
  const auto [width, height] = imageSize(width_, height_, transform_);
  return Mat4::fromPlane(transformMatrix(transform_, static_cast<float>(width),
                                         static_cast<float>(height))) *
         Mat4::scale(scale_, scale_) *
         Mat4::translate(static_cast<float>(-x_), static_cast<float>(-y_));
}

void Output::add(const Rect &rect) {
  const Rect visible = rect.intersected(Rect(0, 0, width_, height_));
  if (visible.isEmpty())
    return;
  const bool idle = damage_.empty();
  damage_.add(visible);
  if (idle)
    frameNeeded.emit();
}

void Output::damageWhole() { add(Rect(0, 0, width_, height_)); }

void Output::setExcluded(const Node *rootChild) {
  if (excluded_ == rootChild)
    return;
  excluded_ = rootChild;
  // Rare (a cursor plane appearing or failing): repaint it all.
  damageWhole();
}

void Output::damageLayout(const render::Box &box) {
  add(project(layoutToBuffer().plane(), box));
}

void Output::damageBuffer(const Region &damage) {
  for (const auto &box : damage.boxes())
    add(Rect(box.x1, box.y1, box.x2 - box.x1, box.y2 - box.y1));
}

Region Output::repaint(int age) const {
  if (age <= 0 || age > static_cast<int>(history_.size()) + 1)
    return Region(Rect(0, 0, width_, height_));
  Region region = damage_;
  for (int i = 0; i < age - 1; ++i)
    region.add(history_[static_cast<std::size_t>(i)]);
  return region;
}

void Output::painted() {
  for (std::size_t i = history_.size() - 1; i > 0; --i)
    history_[i].swap(history_[i - 1]);
  history_[0].swap(damage_);
  damage_.clear();
}

std::vector<Entry> Output::collect() const {
  std::vector<Entry> entries;
  if (scene_)
    scene::collect(scene_->root(), layoutToBuffer(),
                   Rect(0, 0, width_, height_), entries, excluded_);
  return entries;
}

std::shared_ptr<gfx::Buffer> Output::scanoutCandidate() const {
  if (encoding_)
    return nullptr;
  const auto entries = collect();
  if (entries.empty())
    return nullptr;
  const Entry &top = entries.back();
  if (top.node->kind() != Node::Kind::Buffer ||
      top.part != Entry::Part::Content || !top.node->effects().empty() ||
      top.opacity < 1 || top.bounds != Rect(0, 0, width_, height_) ||
      (top.clip && !top.clip->contains(top.bounds)))
    return nullptr;
  const auto &node = static_cast<const BufferNode &>(*top.node);
  const auto &buffer = node.buffer();
  const gfx::Dmabuf *dmabuf = buffer ? buffer->dmabuf() : nullptr;
  if (!dmabuf || buffer->width() != width_ || buffer->height() != height_)
    return nullptr;
  const auto *info = gfx::formatInfo(dmabuf->format);
  if (!info)
    return nullptr;
  if (info->alpha) {
    const render::Box box = node.bounds();
    Region uncovered(Rect(0, 0, static_cast<int>(std::ceil(box.width)),
                          static_cast<int>(std::ceil(box.height))));
    uncovered.subtract(node.opaqueRegion());
    if (!uncovered.empty())
      return nullptr;
  }
  const render::Box source = textureSource(node);
  if (!source.empty() &&
      (source.x != 0 || source.y != 0 || source.width != buffer->width() ||
       source.height != buffer->height()))
    return nullptr;
  // The buffer must land on the output texel for texel, unrounded.
  const render::Quad quad = leafQuad(node, top.matrix);
  if (render::rounded(quad.radii))
    return nullptr;
  const Mat3 exact =
      Mat3::scale(static_cast<float>(width_), static_cast<float>(height_));
  for (std::size_t i = 0; i < 9; ++i)
    if (std::abs(quad.transform.m[i] - exact.m[i]) > 1e-3f)
      return nullptr;
  return buffer;
}

void Output::sendFrameDone() {
  std::vector<BufferNode *> shown;
  for (const Entry &entry : collect())
    if (entry.part == Entry::Part::Content)
      forEachBuffer(*entry.node, [&](BufferNode &node) {
        if (std::ranges::find(shown, &node) == shown.end())
          shown.push_back(&node);
      });
  const std::vector<BufferNode *> before = std::exchange(shown_, shown);
  // Signals may change the scene: each node is looked for again first.
  for (BufferNode *node : before)
    if (std::ranges::find(shown, node) == shown.end() &&
        std::ranges::find(node->outputs_, this) != node->outputs_.end()) {
      std::erase(node->outputs_, this);
      node->outputLeave.emit(*this);
    }
  for (BufferNode *node : shown)
    if (std::ranges::find(shown_, node) != shown_.end() &&
        std::ranges::find(node->outputs_, this) == node->outputs_.end()) {
      node->outputs_.push_back(this);
      node->outputEnter.emit(*this);
    }
  for (BufferNode *node : std::vector(shown_))
    if (std::ranges::find(shown_, node) != shown_.end())
      node->frameDone.emit(*this);
}

Scene::Scene() : root_(new Tree(*this)) {}

Scene::~Scene() {
  for (Output *output : outputs_)
    output->scene_ = nullptr;
  outputs_.clear();
  root_.reset();
}

void Scene::damage(const render::Box &box, const Node *from) {
  for (Output *output : outputs_)
    if (!from || output->excluded_ != from)
      output->damageLayout(box);
}

namespace {

std::optional<Scene::Hit> hitTest(const Node &node, const Mat4 &parent,
                                  double x, double y) {
  if (!node.enabled())
    return std::nullopt;
  const Mat4 matrix = parent * node.localMatrix();
  const auto local = [&]() -> std::optional<std::array<float, 2>> {
    const Mat3 plane = matrix.plane();
    Mat3 inverse;
    if (!plane.invert(inverse))
      return std::nullopt;
    const auto fx = static_cast<float>(x), fy = static_cast<float>(y);
    if (inverse(2, 0) * fx + inverse(2, 1) * fy + inverse(2, 2) <= 0)
      return std::nullopt;
    return inverse.apply(fx, fy);
  };
  const auto inside = [](const render::Box &box,
                         const std::array<float, 2> &p) {
    return p[0] >= box.x && p[1] >= box.y && p[0] < box.x + box.width &&
           p[1] < box.y + box.height;
  };
  if (!node.input())
    return std::nullopt;
  if (node.kind() == Node::Kind::Tree) {
    const auto &tree = static_cast<const Tree &>(node);
    if (tree.clip()) {
      const auto point = local();
      if (!point || !inside(*tree.clip(), *point))
        return std::nullopt;
    }
    const auto &children = tree.children();
    for (auto it = children.rbegin(); it != children.rend(); ++it)
      if (auto hit = hitTest(**it, matrix, x, y))
        return hit;
    return std::nullopt;
  }
  const auto point = local();
  if (!point || !inside(node.bounds(), *point))
    return std::nullopt;
  if (node.kind() == Node::Kind::Buffer) {
    const auto &region = static_cast<const BufferNode &>(node).inputRegion();
    if (region &&
        !region->contains(Point(static_cast<int>(std::floor((*point)[0])),
                                static_cast<int>(std::floor((*point)[1])))))
      return std::nullopt;
  }
  return Scene::Hit{const_cast<Node *>(&node), (*point)[0], (*point)[1]};
}

} // namespace

std::optional<Scene::Hit> Scene::nodeAt(double x, double y) const {
  return hitTest(*root_, Mat4::identity(), x, y);
}

} // namespace kwx::scene
