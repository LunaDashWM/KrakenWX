#include "krakenwx/scene/Painter.hpp"

#include "krakenwx/render/gles/Renderer.hpp"
#include "krakenwx/render/vulkan/Renderer.hpp"

#include "ShaderSources.hpp"

#include <algorithm>
#include <cmath>

namespace kwx::scene {

namespace {

constexpr int kMaxLayerSize = 16384;
// Layers and effect results not drawn for this many frames are dropped.
constexpr std::uint64_t kIdleFrames = 240;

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

// A premultiplied sRGB colour for the target, faded by `opacity`.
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

render::Color transformed(const render::Color &color,
                          const std::optional<render::ColorMatrix> &matrix) {
  if (!matrix || color.a <= 0)
    return color;
  const float straight[3] = {color.r / color.a, color.g / color.a,
                             color.b / color.a};
  float result[3];
  for (std::size_t i = 0; i < 3; ++i) {
    const float *row = &matrix->rows[i * 4];
    result[i] = std::clamp(row[0] * straight[0] + row[1] * straight[1] +
                               row[2] * straight[2] + row[3],
                           0.0f, 1.0f) *
                color.a;
  }
  return {result[0], result[1], result[2], color.a};
}

void put(render::EffectUniforms &uniforms, std::size_t at,
         std::initializer_list<float> values) {
  std::ranges::copy(values, uniforms.begin() + static_cast<std::ptrdiff_t>(at));
}

void put(render::EffectUniforms &uniforms, std::size_t at,
         const render::Color &color) {
  put(uniforms, at, {color.r, color.g, color.b, color.a});
}

void put(render::EffectUniforms &uniforms, std::size_t at,
         const render::Box &box) {
  put(uniforms, at, {box.x, box.y, box.width, box.height});
}

void put(render::EffectUniforms &uniforms, std::size_t at,
         const render::Corners &corners) {
  put(uniforms, at, {corners[0], corners[1], corners[2], corners[3]});
}

render::Quad boxQuad(const Mat3 &matrix, const render::Box &box,
                     const render::Corners &corners) {
  return {matrix * Mat3::translate(box.x, box.y) *
              Mat3::scale(box.width, box.height),
          box.width, box.height, corners};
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
typename Painter<Renderer>::Effect *Painter<Renderer>::builtin(Builtin which) {
  static constexpr std::string_view kSources[BuiltinCount] = {
      render::shaders::Shadow_glsl,      render::shaders::Border_glsl,
      render::shaders::ColorMatrix_glsl, render::shaders::Dissolve_glsl,
      render::shaders::KawaseDown_glsl,  render::shaders::KawaseUp_glsl,
      render::shaders::Backdrop_glsl};
  if (!builtins_[which] && !failed_[which]) {
    builtins_[which] = renderer_.createEffect(kSources[which]);
    failed_[which] = !builtins_[which];
  }
  return builtins_[which].get();
}

template <typename Renderer>
typename Painter<Renderer>::Effect *
Painter<Renderer>::custom(const std::shared_ptr<const EffectSource> &source) {
  if (!source)
    return nullptr;
  Custom &custom = customs_[source.get()];
  if (custom.source.lock() != source) {
    custom.source = source;
    custom.effect = renderer_.createEffect(source->glsl());
  }
  return custom.effect.get();
}

template <typename Renderer>
std::vector<typename Painter<Renderer>::Step>
Painter<Renderer>::chain(const Node &node, bool linear) {
  std::vector<Step> steps;
  const Effects &effects = node.effects();
  if (effects.color)
    if (Effect *effect = builtin(ColorEffect)) {
      Step step{effect, {}};
      std::ranges::copy(effects.color->rows, step.uniforms.begin());
      steps.push_back(step);
    }
  if (effects.dissolve)
    if (Effect *effect = builtin(DissolveEffect)) {
      const Dissolve &dissolve = *effects.dissolve;
      Step step{effect, {}};
      put(step.uniforms, 0,
          {dissolve.progress, dissolve.edge, dissolve.cell, dissolve.seed});
      put(step.uniforms, 4, scaled(dissolve.edgeColor, 1, linear));
      steps.push_back(step);
    }
  if (effects.shader)
    if (Effect *effect = custom(effects.shader->source))
      steps.push_back({effect, effects.shader->uniforms});
  return steps;
}

template <typename Renderer>
std::shared_ptr<typename Painter<Renderer>::Texture>
Painter<Renderer>::texture(BufferNode &node) {
  auto texture = renderer_.texture(node.buffer());
  if (texture && !node.pendingUpload().empty()) {
    renderer_.upload(*texture, *node.buffer(), node.pendingUpload());
    node.pendingUpload().clear();
  }
  return texture;
}

template <typename Renderer>
bool Painter<Renderer>::input(State &state, const Entry &entry, bool linear,
                              Input &input) {
  if (entry.node->kind() == Node::Kind::Buffer) {
    auto &node = static_cast<BufferNode &>(*entry.node);
    if (node.buffer()->solidColor())
      return false;
    input.hold = texture(node);
    if (!input.hold)
      return false;
    input.texture = input.hold.get();
    input.quad = leafQuad(node, entry.matrix);
    input.source = textureSource(node);
    input.decode = linear ? node.transfer() : render::Transfer::Linear;
    input.filter = node.filter();
    return true;
  }
  if (entry.node->kind() != Node::Kind::Tree)
    return false;
  const auto &tree = static_cast<const Tree &>(*entry.node);
  const auto layer = state.layers.find(&tree);
  if (layer == state.layers.end() || !layer->second.texture)
    return false;
  const render::Box &box = layer->second.box;
  input.texture = layer->second.texture.get();
  input.quad = boxQuad(entry.matrix, box, shape(tree));
  input.source = {0, 0,
                  std::min(box.width * layer->second.scale,
                           static_cast<float>(input.texture->width())),
                  std::min(box.height * layer->second.scale,
                           static_cast<float>(input.texture->height()))};
  return true;
}

template <typename Renderer>
void Painter<Renderer>::prepare(State &state, const std::vector<Entry> &entries,
                                float scale, bool linear, const Region &changed,
                                const Rect &bounds) {
  for (const Entry &entry : entries)
    if (entry.part == Entry::Part::Content &&
        entry.node->kind() == Node::Kind::Tree)
      prepareLayer(state, static_cast<const Tree &>(*entry.node), scale,
                   linear);
  for (const Entry &entry : entries) {
    if (entry.part != Entry::Part::Content || !entry.node->effects().content())
      continue;
    const auto stage = state.stages.find(entry.node);
    if (stage == state.stages.end() || !stage->second.result ||
        changed.intersects(entry.bounds))
      prepareStage(state, entry, linear);
    else
      stage->second.used = frame_;
  }
  // Bottom up: a backdrop shows the blurred backdrops below it.
  for (std::size_t i = 0; i < entries.size(); ++i)
    if (entries[i].part == Entry::Part::Backdrop)
      prepareBackdrop(state, entries, i, linear, changed, bounds);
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
  const Rect whole(0, 0, width, height);
  layer.damage.intersect(whole);
  if (layer.damage.empty())
    return;

  std::vector<Entry> entries;
  collect(tree, Mat4::scale(scale, scale) * Mat4::translate(-box.x, -box.y),
          whole, entries);
  const Region damage = std::move(layer.damage);
  layer.damage.clear();
  prepare(state, entries, scale, linear, damage, whole);
  auto pass = renderer_.begin(*layer.texture, damage);
  if (!pass)
    return;
  submit(pass, draw(pass, state, entries, damage, {}, linear));
}

template <typename Renderer>
void Painter<Renderer>::prepareStage(State &state, const Entry &entry,
                                     bool linear) {
  Input in;
  if (!input(state, entry, linear, in) || in.texture->external())
    return;
  const auto steps = chain(*entry.node, linear);
  if (steps.size() < 2)
    return;
  const int width = std::clamp(
      in.source.empty() ? in.texture->width()
                        : static_cast<int>(std::ceil(in.source.width)),
      1, kMaxLayerSize);
  const int height = std::clamp(
      in.source.empty() ? in.texture->height()
                        : static_cast<int>(std::ceil(in.source.height)),
      1, kMaxLayerSize);
  Stage &stage = state.stages[entry.node];
  stage.used = frame_;
  stage.result = nullptr;
  if (!stage.gone.connected())
    stage.gone = entry.node->destroying.connect(
        [&state, node = entry.node] { state.stages.erase(node); });
  for (auto &texture : stage.textures)
    if (!texture || texture->width() != width || texture->height() != height) {
      texture = renderer_.createTexture(width, height, linear);
      if (!texture)
        return;
    }

  Texture *from = in.texture;
  render::Box source = in.source;
  render::Transfer decode = in.decode;
  const Region whole(Rect(0, 0, width, height));
  for (std::size_t k = 0; k + 1 < steps.size(); ++k) {
    Texture &to = *stage.textures[k % 2];
    auto pass = renderer_.begin(to, whole);
    if (!pass)
      return;
    std::vector<BufferNode *> sampled;
    if (k == 0 && entry.node->kind() == Node::Kind::Buffer) {
      auto &node = static_cast<BufferNode &>(*entry.node);
      if (node.acquireFence())
        pass.waitFor(node.acquireFence().duplicate());
      sampled.push_back(&node);
    }
    render::EffectDraw draw;
    draw.quad = {
        Mat3::scale(static_cast<float>(width), static_cast<float>(height)),
        in.quad.width,
        in.quad.height,
        {}};
    draw.source = source;
    draw.filter = in.filter;
    draw.decode = decode;
    draw.uniforms = steps[k].uniforms;
    draw.blend = false;
    pass.drawEffect(*steps[k].effect, from, nullptr, draw);
    submit(pass, sampled);
    from = &to;
    source = {};
    decode = render::Transfer::Linear;
  }
  stage.result = from;
}

template <typename Renderer>
void Painter<Renderer>::prepareBackdrop(State &state,
                                        const std::vector<Entry> &entries,
                                        std::size_t index, bool linear,
                                        const Region &changed,
                                        const Rect &bounds) {
  const Entry &entry = entries[index];
  const Blur &blur = *entry.node->effects().backdrop;
  const int passes = std::clamp(blur.passes, 1, 6);
  const int margin = static_cast<int>(
      std::ceil(blur.offset * static_cast<float>(1 << passes)));
  const Rect area = Rect(entry.bounds.x() - margin, entry.bounds.y() - margin,
                         entry.bounds.width() + 2 * margin,
                         entry.bounds.height() + 2 * margin)
                        .intersected(bounds);
  if (area.isEmpty())
    return;
  Backdrop &backdrop = state.backdrops[entry.node];
  backdrop.used = frame_;
  if (!backdrop.gone.connected())
    backdrop.gone = entry.node->destroying.connect(
        [&state, node = entry.node] { state.backdrops.erase(node); });
  const bool fresh =
      backdrop.levels.size() != static_cast<std::size_t>(passes) + 1 ||
      backdrop.area != area || backdrop.linear != linear;
  if (!fresh && !changed.intersects(area))
    return;
  if (fresh) {
    backdrop.levels.clear();
    for (int k = 0; k <= passes; ++k) {
      auto level =
          renderer_.createTexture(std::max(1, area.width() >> k),
                                  std::max(1, area.height() >> k), linear);
      if (!level) {
        backdrop.levels.clear();
        return;
      }
      backdrop.levels.push_back(std::move(level));
    }
    backdrop.area = area;
    backdrop.linear = linear;
  }

  // What is behind, moved to the backdrop's origin.
  std::vector<Entry> behind;
  const Mat3 shift = Mat3::translate(static_cast<float>(-area.x()),
                                     static_cast<float>(-area.y()));
  for (std::size_t j = 0; j < index; ++j) {
    if (!entries[j].bounds.intersects(area))
      continue;
    Entry moved = entries[j];
    moved.matrix = shift * moved.matrix;
    moved.bounds.translate(-area.x(), -area.y());
    if (moved.clip)
      moved.clip->translate(-area.x(), -area.y());
    behind.push_back(moved);
  }
  const Region whole(Rect(0, 0, area.width(), area.height()));
  {
    auto pass = renderer_.begin(*backdrop.levels[0], whole);
    if (!pass)
      return;
    submit(pass, draw(pass, state, behind, whole, background_, linear));
  }

  Effect *down = builtin(KawaseDown);
  Effect *up = builtin(KawaseUp);
  if (!down || !up)
    return;
  const auto step = [&](Effect &effect, Texture &from, Texture &to) {
    auto pass =
        renderer_.begin(to, Region(Rect(0, 0, to.width(), to.height())));
    if (!pass)
      return;
    const auto width = static_cast<float>(to.width());
    const auto height = static_cast<float>(to.height());
    render::EffectDraw draw;
    draw.quad = {Mat3::scale(width, height), width, height, {}};
    draw.blend = false;
    put(draw.uniforms, 0,
        {blur.offset * 0.5f / static_cast<float>(from.width()),
         blur.offset * 0.5f / static_cast<float>(from.height())});
    pass.drawEffect(effect, &from, nullptr, draw);
    pass.submit();
  };
  auto &levels = backdrop.levels;
  for (std::size_t k = 1; k < levels.size(); ++k)
    step(*down, *levels[k - 1], *levels[k]);
  for (std::size_t k = levels.size() - 1; k-- > 0;)
    step(*up, *levels[k + 1], *levels[k]);
}

template <typename Renderer> void Painter<Renderer>::evict(State &state) {
  const auto idle = [&](const auto &entry) {
    return frame_ - entry.second.used > kIdleFrames;
  };
  std::erase_if(state.layers, idle);
  std::erase_if(state.backdrops, idle);
  std::erase_if(state.stages, idle);
}

template <typename Renderer>
std::vector<BufferNode *>
Painter<Renderer>::draw(Pass &pass, State &state,
                        const std::vector<Entry> &entries, const Region &damage,
                        const render::Color &clear, bool linear) {
  // Top to bottom: what each entry needs, and what opaque ones hide.
  std::vector<bool> visible(entries.size());
  Region remaining = damage;
  for (std::size_t i = entries.size(); i-- > 0;) {
    const Entry &entry = entries[i];
    if (!remaining.intersects(entry.bounds))
      continue;
    visible[i] = true;
    if (entry.part != Entry::Part::Content || entry.opacity < 1 ||
        !entry.matrix.rectilinear() || entry.node->effects().content())
      continue;
    std::optional<Rect> opaque;
    Region opaqueRegion;
    switch (entry.node->kind()) {
    case Node::Kind::Rect: {
      const auto &node = static_cast<const RectNode &>(*entry.node);
      if (node.color().a >= 1 && !render::rounded(node.corners()))
        opaque = inner(entry.matrix, node.bounds());
      break;
    }
    case Node::Kind::Buffer: {
      auto &node = static_cast<BufferNode &>(*entry.node);
      if (render::rounded(node.corners()))
        break;
      if (const auto color = node.buffer()->solidColor()) {
        if ((*color)[3] >= 1)
          opaque = inner(entry.matrix, node.bounds());
        break;
      }
      const auto texture = this->texture(node);
      if (!texture) {
        visible[i] = false;
        break;
      }
      if (node.bufferTransform() != Transform::Normal || !node.source().empty())
        break;
      if (!texture->alpha())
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
    pass.clear(scaled(clear, 1, linear));
  std::vector<BufferNode *> sampled;
  for (std::size_t i = 0; i < entries.size(); ++i) {
    if (!visible[i])
      continue;
    const Entry &entry = entries[i];
    pass.setClip(entry.clip);
    if (entry.part == Entry::Part::Content)
      drawContent(pass, state, entry, linear, sampled);
    else
      drawPart(pass, state, entry, linear);
  }
  pass.setClip(std::nullopt);
  return sampled;
}

template <typename Renderer>
void Painter<Renderer>::drawContent(Pass &pass, State &state,
                                    const Entry &entry, bool linear,
                                    std::vector<BufferNode *> &sampled) {
  const Effects &effects = entry.node->effects();
  if (entry.node->kind() == Node::Kind::Rect) {
    const auto &node = static_cast<const RectNode &>(*entry.node);
    pass.drawRect({leafQuad(node, entry.matrix),
                   scaled(transformed(node.color(), effects.color),
                          entry.opacity, linear)});
    return;
  }
  if (entry.node->kind() == Node::Kind::Buffer) {
    auto &node = static_cast<BufferNode &>(*entry.node);
    if (const auto color = node.buffer()->solidColor()) {
      pass.drawRect({leafQuad(node, entry.matrix),
                     scaled(transformed({(*color)[0], (*color)[1], (*color)[2],
                                         (*color)[3]},
                                        effects.color),
                            entry.opacity, linear)});
      return;
    }
  }
  Input in;
  if (!input(state, entry, linear, in))
    return;
  if (entry.node->kind() == Node::Kind::Buffer) {
    auto &node = static_cast<BufferNode &>(*entry.node);
    if (node.acquireFence())
      pass.waitFor(node.acquireFence().duplicate());
    sampled.push_back(&node);
  }

  auto steps =
      in.texture->external() ? std::vector<Step>{} : chain(*entry.node, linear);
  Texture *texture = in.texture;
  render::Box source = in.source;
  render::Transfer decode = in.decode;
  if (steps.size() > 1) {
    const auto stage = state.stages.find(entry.node);
    if (stage != state.stages.end() && stage->second.result) {
      texture = stage->second.result;
      source = {};
      decode = render::Transfer::Linear;
      steps.erase(steps.begin(), steps.end() - 1);
    } else {
      steps.clear();
    }
  }
  const auto drawQuad = [&](const render::Quad &quad, const render::Box &from) {
    if (steps.empty()) {
      render::TextureDraw draw;
      draw.quad = quad;
      draw.source = from;
      draw.opacity = entry.opacity;
      draw.filter = in.filter;
      draw.decode = decode;
      pass.drawTexture(*texture, draw);
      return;
    }
    render::EffectDraw draw;
    draw.quad = quad;
    draw.source = from;
    draw.opacity = entry.opacity;
    draw.filter = in.filter;
    draw.decode = decode;
    draw.uniforms = steps.back().uniforms;
    pass.drawEffect(*steps.back().effect, texture, nullptr, draw);
  };

  const auto &mesh = effects.mesh;
  if (!mesh || mesh->columns <= 0 || mesh->rows <= 0 ||
      mesh->points.size() !=
          static_cast<std::size_t>((mesh->columns + 1) * (mesh->rows + 1))) {
    drawQuad(in.quad, source);
    return;
  }
  // Each cell is the unit square mapped onto its four moved points.
  const render::Box full =
      source.empty() ? render::Box{0, 0, static_cast<float>(texture->width()),
                                   static_cast<float>(texture->height())}
                     : source;
  const render::Box own = extent(*entry.node);
  const auto columns = static_cast<float>(mesh->columns);
  const auto rows = static_cast<float>(mesh->rows);
  const auto point = [&](int row, int column) {
    return mesh
        ->points[static_cast<std::size_t>(row * (mesh->columns + 1) + column)];
  };
  for (int row = 0; row < mesh->rows; ++row)
    for (int column = 0; column < mesh->columns; ++column) {
      const Mat3 cell =
          Mat3::squareTo({point(row, column), point(row, column + 1),
                          point(row + 1, column + 1), point(row + 1, column)});
      drawQuad(
          {entry.matrix * cell, own.width / columns, own.height / rows, {}},
          {full.x + full.width * static_cast<float>(column) / columns,
           full.y + full.height * static_cast<float>(row) / rows,
           full.width / columns, full.height / rows});
    }
}

template <typename Renderer>
void Painter<Renderer>::drawPart(Pass &pass, State &state, const Entry &entry,
                                 bool linear) {
  const Node &node = *entry.node;
  const Effects &effects = node.effects();
  const render::Box own = extent(node);
  const render::Corners corners = shape(node);
  render::EffectDraw draw;
  draw.opacity = entry.opacity;
  switch (entry.part) {
  case Entry::Part::Shadow: {
    Effect *effect = builtin(ShadowEffect);
    if (!effect)
      return;
    const Shadow &shadow = *effects.shadow;
    const render::Box box = shadowBox(node, shadow);
    const render::Box caster{own.x - shadow.spread + shadow.x - box.x,
                             own.y - shadow.spread + shadow.y - box.y,
                             own.width + 2 * shadow.spread,
                             own.height + 2 * shadow.spread};
    render::Corners grown = corners;
    for (float &radius : grown)
      if (radius > 0)
        radius += shadow.spread;
    draw.quad = boxQuad(entry.matrix, box, {});
    put(draw.uniforms, 0, caster);
    put(draw.uniforms, 4, grown);
    put(draw.uniforms, 8, scaled(shadow.color, 1, linear));
    put(draw.uniforms, 12,
        {std::max(shadow.radius / 2, 0.01f), shadow.clearInside ? 1.0f : 0.0f});
    put(draw.uniforms, 16,
        render::Box{own.x - box.x, own.y - box.y, own.width, own.height});
    put(draw.uniforms, 20, corners);
    pass.drawEffect(*effect, nullptr, nullptr, draw);
    return;
  }
  case Entry::Part::Border: {
    Effect *effect = builtin(BorderEffect);
    if (!effect)
      return;
    const Border &border = *effects.border;
    draw.quad = boxQuad(entry.matrix, own, corners);
    put(draw.uniforms, 0,
        {border.width, border.angle, border.end ? 1.0f : 0.0f});
    put(draw.uniforms, 4, scaled(border.color, 1, linear));
    put(draw.uniforms, 8, scaled(border.end.value_or(border.color), 1, linear));
    pass.drawEffect(*effect, nullptr, nullptr, draw);
    return;
  }
  case Entry::Part::Backdrop: {
    Effect *effect = builtin(BackdropEffect);
    const auto backdrop = state.backdrops.find(&node);
    if (!effect || backdrop == state.backdrops.end() ||
        backdrop->second.levels.empty())
      return;
    const Blur &blur = *effects.backdrop;
    const Rect &area = backdrop->second.area;
    draw.quad = boxQuad(entry.matrix, own, corners);
    put(draw.uniforms, 0,
        {static_cast<float>(area.x()), static_cast<float>(area.y()),
         1.0f / static_cast<float>(area.width()),
         1.0f / static_cast<float>(area.height())});
    put(draw.uniforms, 4, {blur.saturation, blur.noise, blur.brightness});
    put(draw.uniforms, 8, scaled(blur.tint, 1, linear));
    pass.drawEffect(*effect, backdrop->second.levels[0].get(), nullptr, draw);
    return;
  }
  case Entry::Part::Content:
    return;
  }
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
  std::erase_if(customs_, [](const auto &custom) {
    return custom.second.source.expired();
  });
  const auto entries = output.collect();
  const auto &encoding = output.encoding();
  const Rect whole(0, 0, output.width(), output.height());
  Region changed = output.damage();
  if (!encoding) {
    state.linear.reset();
  } else if (!state.linear || state.linear->width() != output.width() ||
             state.linear->height() != output.height()) {
    state.linear =
        renderer_.createTexture(output.width(), output.height(), true);
    if (!state.linear)
      return std::nullopt;
    changed = Region(whole);
  }
  prepare(state, entries, output.scale(), encoding.has_value(), changed, whole);
  evict(state);

  const Region repaint = output.repaint(age);
  UniqueFd fence;
  if (encoding) {
    if (!changed.empty())
      if (auto pass = renderer_.begin(*state.linear, changed))
        submit(pass, draw(pass, state, entries, changed, background_, true));
    auto pass = renderer_.begin(target, repaint);
    if (!pass)
      return std::nullopt;
    pass.encode(*state.linear, *encoding);
    fence = pass.submit();
  } else {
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
  // Layers and effects drawn for the capture alone, at its resolution.
  State state;
  ++frame_;
  const Region damage(whole);
  prepare(state, entries, std::max(scaleX, scaleY), false, damage, whole);
  auto pass = renderer_.begin(*texture, damage);
  if (!pass)
    return false;
  const auto sampled = draw(pass, state, entries, damage, {}, false);
  const bool read = pass.read(whole, into);
  submit(pass, sampled);
  return read;
}

template <typename Renderer>
bool Painter<Renderer>::read(Output &output, gfx::MemoryBuffer &into) {
  if (into.width() != output.width() || into.height() != output.height())
    return false;
  auto texture =
      renderer_.createTexture(output.width(), output.height(), false);
  if (!texture)
    return false;
  State &state = this->state(output);
  ++frame_;
  const auto entries = output.collect();
  const Rect whole(0, 0, output.width(), output.height());
  const Region damage(whole);
  prepare(state, entries, output.scale(), false, damage, whole);
  auto pass = renderer_.begin(*texture, damage);
  if (!pass)
    return false;
  const auto sampled = draw(pass, state, entries, damage, background_, false);
  const bool read = pass.read(whole, into);
  submit(pass, sampled);
  return read;
}

template class Painter<render::gles::Renderer>;
template class Painter<render::vulkan::Renderer>;

} // namespace kwx::scene
