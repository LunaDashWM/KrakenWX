#include "krakenwx/scene/Painter.hpp"

#include "krakenwx/render/gles/Renderer.hpp"
#include "krakenwx/render/vulkan/Renderer.hpp"

#include <algorithm>
#include <cmath>

namespace kwx::scene {

namespace {

constexpr int kMaxLayerSize = 16384;
// Layers not drawn for this many frames are dropped.
constexpr std::uint64_t kLayerIdleFrames = 240;

// Target pixels fully inside `box` under a rectilinear `matrix`.
Rect inner(const Mat3 &matrix, const render::Box &box) {
  const auto a = matrix.apply(box.x, box.y);
  const auto b = matrix.apply(box.x + box.width, box.y + box.height);
  const int x0 = static_cast<int>(std::ceil(std::min(a[0], b[0])));
  const int y0 = static_cast<int>(std::ceil(std::min(a[1], b[1])));
  const int x1 = static_cast<int>(std::floor(std::max(a[0], b[0])));
  const int y1 = static_cast<int>(std::floor(std::max(a[1], b[1])));
  return {x0, y0, x1 - x0, y1 - y0};
}

float srgbToLinear(float value) {
  return value <= 0.04045f ? value / 12.92f
                           : std::pow((value + 0.055f) / 1.055f, 2.4f);
}

render::Color scaled(const render::Color &color, float opacity, bool linear) {
  render::Color result = color;
  if (linear && color.a > 0) {
    result.r = srgbToLinear(color.r / color.a) * color.a;
    result.g = srgbToLinear(color.g / color.a) * color.a;
    result.b = srgbToLinear(color.b / color.a) * color.a;
  }
  result.r *= opacity;
  result.g *= opacity;
  result.b *= opacity;
  result.a *= opacity;
  return result;
}

} // namespace

template <typename Renderer>
typename Painter<Renderer>::State &Painter<Renderer>::state(Output &output) {
  auto [it, added] = states_.try_emplace(&output);
  if (added)
    it->second.gone =
        output.destroying.connect([this, &output] { states_.erase(&output); });
  return it->second;
}

template <typename Renderer>
void Painter<Renderer>::prepare(State &state, const std::vector<Entry> &entries,
                                float scale, bool linear) {
  for (const Entry &entry : entries)
    if (entry.node->kind() == Node::Kind::Tree)
      prepareLayer(state, static_cast<const Tree &>(*entry.node), scale,
                   linear);
}

template <typename Renderer>
void Painter<Renderer>::prepareLayer(State &state, const Tree &tree,
                                     float scale, bool linear) {
  const render::Box box = extent(tree);
  if (box.empty())
    return;
  const int width =
      std::min(kMaxLayerSize, static_cast<int>(std::ceil(box.width * scale)));
  const int height =
      std::min(kMaxLayerSize, static_cast<int>(std::ceil(box.height * scale)));
  Layer &layer = state.layers[&tree];
  layer.used = frame_;
  if (!layer.texture || layer.texture->width() != width ||
      layer.texture->height() != height || layer.box.x != box.x ||
      layer.box.y != box.y || layer.box.width != box.width ||
      layer.box.height != box.height || layer.scale != scale ||
      layer.linear != linear) {
    layer.texture = renderer_.createTexture(width, height, linear);
    layer.box = box;
    layer.scale = scale;
    layer.linear = linear;
    layer.damage = Region(Rect(0, 0, width, height));
  }
  if (!layer.texture)
    return;
  if (!layer.damaged.connected())
    layer.damaged = const_cast<Tree &>(tree).contentDamaged.connect(
        [&layer](const render::Box &changed) {
          layer.damage.add(
              project(Mat3::scale(layer.scale, layer.scale) *
                          Mat3::translate(-layer.box.x, -layer.box.y),
                      changed));
        });
  if (!layer.gone.connected())
    layer.gone = const_cast<Tree &>(tree).destroying.connect(
        [&state, &tree] { state.layers.erase(&tree); });
  layer.damage.intersect(Rect(0, 0, width, height));
  if (layer.damage.empty())
    return;

  std::vector<Entry> entries;
  collect(tree, Mat4::scale(scale, scale) * Mat4::translate(-box.x, -box.y),
          Rect(0, 0, width, height), entries);
  prepare(state, entries, scale, linear);
  auto pass = renderer_.begin(*layer.texture, layer.damage);
  if (!pass)
    return;
  submit(pass, draw(pass, state, entries, layer.damage, {}, linear));
  layer.damage.clear();
}

template <typename Renderer>
std::vector<BufferNode *>
Painter<Renderer>::draw(Pass &pass, State &state,
                        const std::vector<Entry> &entries, const Region &damage,
                        const render::Color &clear, bool linear) {
  // Top to bottom: what each entry needs, and what opaque ones hide.
  std::vector<std::shared_ptr<Texture>> textures(entries.size());
  std::vector<bool> visible(entries.size());
  std::vector<BufferNode *> sampled;
  Region remaining = damage;
  for (std::size_t i = entries.size(); i-- > 0;) {
    const Entry &entry = entries[i];
    if (!remaining.intersects(entry.bounds))
      continue;
    visible[i] = true;
    const bool flat = entry.opacity >= 1 && entry.matrix.rectilinear();
    std::optional<Rect> opaque;
    Region opaqueRegion;
    switch (entry.node->kind()) {
    case Node::Kind::Rect: {
      const auto &node = static_cast<const RectNode &>(*entry.node);
      if (flat && node.color().a >= 1 && !render::rounded(node.corners()))
        opaque = inner(entry.matrix, node.bounds());
      break;
    }
    case Node::Kind::Buffer: {
      auto &node = static_cast<BufferNode &>(*entry.node);
      const auto &buffer = node.buffer();
      if (const auto color = buffer->solidColor()) {
        if (flat && (*color)[3] >= 1 && !render::rounded(node.corners()))
          opaque = inner(entry.matrix, node.bounds());
        break;
      }
      textures[i] = renderer_.texture(buffer);
      if (!textures[i]) {
        visible[i] = false;
        break;
      }
      if (!node.pendingUpload().empty()) {
        renderer_.upload(*textures[i], *buffer, node.pendingUpload());
        node.pendingUpload().clear();
      }
      if (!flat || render::rounded(node.corners()) ||
          node.bufferTransform() != Transform::Normal || !node.source().empty())
        break;
      if (!textures[i]->alpha())
        opaque = inner(entry.matrix, node.bounds());
      else
        for (const auto &box : node.opaqueRegion().boxes())
          opaqueRegion.add(
              inner(entry.matrix,
                    {static_cast<float>(box.x1), static_cast<float>(box.y1),
                     static_cast<float>(box.x2 - box.x1),
                     static_cast<float>(box.y2 - box.y1)}));
      break;
    }
    case Node::Kind::Tree:
      break;
    }
    if (opaque)
      opaqueRegion.add(*opaque);
    if (opaqueRegion.empty())
      continue;
    opaqueRegion.intersect(entry.clip ? entry.bounds.intersected(*entry.clip)
                                      : entry.bounds);
    remaining.subtract(opaqueRegion);
  }

  if (!remaining.empty())
    pass.clear(linear ? scaled(clear, 1, true) : clear);
  for (std::size_t i = 0; i < entries.size(); ++i) {
    if (!visible[i])
      continue;
    const Entry &entry = entries[i];
    pass.setClip(entry.clip);
    switch (entry.node->kind()) {
    case Node::Kind::Rect: {
      const auto &node = static_cast<const RectNode &>(*entry.node);
      pass.drawRect({leafQuad(node, entry.matrix),
                     scaled(node.color(), entry.opacity, linear)});
      break;
    }
    case Node::Kind::Buffer: {
      auto &node = static_cast<BufferNode &>(*entry.node);
      if (const auto color = node.buffer()->solidColor()) {
        pass.drawRect(
            {leafQuad(node, entry.matrix),
             scaled({(*color)[0], (*color)[1], (*color)[2], (*color)[3]},
                    entry.opacity, linear)});
        break;
      }
      if (node.acquireFence())
        pass.waitFor(node.acquireFence().duplicate());
      render::TextureDraw texture;
      texture.quad = leafQuad(node, entry.matrix);
      texture.source = textureSource(node);
      texture.opacity = entry.opacity;
      texture.filter = node.filter();
      texture.decode = linear ? node.transfer() : render::Transfer::Linear;
      pass.drawTexture(*textures[i], texture);
      sampled.push_back(&node);
      break;
    }
    case Node::Kind::Tree: {
      const auto &tree = static_cast<const Tree &>(*entry.node);
      const auto layer = state.layers.find(&tree);
      if (layer == state.layers.end() || !layer->second.texture)
        break;
      const render::Box &box = layer->second.box;
      render::TextureDraw texture;
      texture.quad = {entry.matrix * Mat3::translate(box.x, box.y) *
                          Mat3::scale(box.width, box.height),
                      box.width, box.height,
                      tree.clip() ? tree.corners() : render::Corners{}};
      const auto &layerTexture = *layer->second.texture;
      texture.source = {0, 0,
                        std::min(box.width * layer->second.scale,
                                 static_cast<float>(layerTexture.width())),
                        std::min(box.height * layer->second.scale,
                                 static_cast<float>(layerTexture.height()))};
      texture.opacity = entry.opacity;
      pass.drawTexture(*layer->second.texture, texture);
      break;
    }
    }
  }
  pass.setClip(std::nullopt);
  return sampled;
}

template <typename Renderer>
UniqueFd Painter<Renderer>::submit(Pass &pass,
                                   const std::vector<BufferNode *> &sampled) {
  UniqueFd fence = pass.submit();
  if (fence)
    for (BufferNode *node : sampled)
      node->sampled.emit(fence.get());
  return fence;
}

template <typename Renderer>
std::optional<UniqueFd> Painter<Renderer>::paint(Output &output,
                                                 const gfx::BufferLock &target,
                                                 int age) {
  State &state = this->state(output);
  ++frame_;
  const auto entries = output.collect();
  const auto &encoding = output.encoding();
  prepare(state, entries, output.scale(), encoding.has_value());
  std::erase_if(state.layers, [&](const auto &layer) {
    return frame_ - layer.second.used > kLayerIdleFrames;
  });

  const Region repaint = output.repaint(age);
  UniqueFd fence;
  if (encoding) {
    Region composed = output.damage();
    if (!state.linear || state.linear->width() != output.width() ||
        state.linear->height() != output.height()) {
      state.linear =
          renderer_.createTexture(output.width(), output.height(), true);
      if (!state.linear)
        return std::nullopt;
      composed = Region(Rect(0, 0, output.width(), output.height()));
    }
    if (!composed.empty())
      if (auto pass = renderer_.begin(*state.linear, composed))
        submit(pass, draw(pass, state, entries, composed, background_, true));
    auto pass = renderer_.begin(target, repaint);
    if (!pass)
      return std::nullopt;
    pass.encode(*state.linear, *encoding);
    fence = pass.submit();
  } else {
    state.linear.reset();
    auto pass = renderer_.begin(target, repaint);
    if (!pass)
      return std::nullopt;
    fence =
        submit(pass, draw(pass, state, entries, repaint, background_, false));
  }
  output.painted();
  return fence;
}

template <typename Renderer>
bool Painter<Renderer>::capture(const Node &node, gfx::MemoryBuffer &into) {
  const render::Box box = extent(node);
  if (box.empty())
    return false;
  auto texture = renderer_.createTexture(into.width(), into.height(), false);
  if (!texture)
    return false;
  const float scaleX = static_cast<float>(into.width()) / box.width;
  const float scaleY = static_cast<float>(into.height()) / box.height;
  const Mat4 toTarget =
      Mat4::scale(scaleX, scaleY) * Mat4::translate(-box.x, -box.y);
  const Rect whole(0, 0, into.width(), into.height());
  std::vector<Entry> entries;
  if (node.kind() == Node::Kind::Tree)
    collect(static_cast<const Tree &>(node), toTarget, whole, entries);
  else if (node.kind() != Node::Kind::Buffer ||
           static_cast<const BufferNode &>(node).buffer())
    entries.push_back(
        {const_cast<Node *>(&node), toTarget.plane(), 1, std::nullopt, whole});
  // Layers drawn for the capture alone, at its resolution.
  State state;
  ++frame_;
  prepare(state, entries, std::max(scaleX, scaleY), false);
  const Region damage(whole);
  auto pass = renderer_.begin(*texture, damage);
  if (!pass)
    return false;
  const auto sampled = draw(pass, state, entries, damage, {}, false);
  const bool read = pass.read(whole, into);
  submit(pass, sampled);
  return read;
}

template class Painter<render::gles::Renderer>;
template class Painter<render::vulkan::Renderer>;

} // namespace kwx::scene
