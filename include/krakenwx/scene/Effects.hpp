#pragma once

#include "krakenwx/render/Color.hpp"
#include "krakenwx/render/Types.hpp"

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace kwx::scene {

// A soft shadow behind a node's shape (its bounds, or a tree's clip), with
// its corners.
struct Shadow {
  render::Color color{0, 0, 0, 0.45f};
  // How far the shadow fades out, in the node's units.
  float radius = 24;
  float x = 0;
  float y = 6;
  // Grows the shape before blurring.
  float spread = 0;
  // Leave the area under the node clear, for translucent windows.
  bool clearInside = true;
};

// A border just inside the node's shape, following its corners; a gradient
// when `end` is set.
struct Border {
  float width = 1;
  render::Color color{1, 1, 1, 1};
  std::optional<render::Color> end;
  // The gradient's direction, in radians (0 runs left to right).
  float angle = 0;
};

// Frosted glass: what is behind the node, blurred (dual Kawase), shown in its
// shape. Recomputed only when what is behind changes.
struct Blur {
  int passes = 3;
  float offset = 2.5f;
  float saturation = 1.15f;
  float noise = 0.02f;
  float brightness = 1;
  // Laid over the blur (premultiplied).
  render::Color tint{};
};

// Dissolves the node into noise as `progress` goes from 0 to 1.
struct Dissolve {
  float progress = 0;
  // The glowing edge, in progress units.
  float edge = 0.08f;
  // Noise cell size in the node's units.
  float cell = 3;
  float seed = 0;
  render::Color edgeColor{1, 0.55f, 0.2f, 1};
};

// A custom effect: GLSL defining `vec4 effect()` against
// render/shaders/Effect.glsl. Each renderer compiles it once; the object's
// identity is the cache key.
class EffectSource {
public:
  explicit EffectSource(std::string glsl) : glsl_(std::move(glsl)) {}
  const std::string &glsl() const { return glsl_; }

private:
  std::string glsl_;
};

struct Shader {
  std::shared_ptr<const EffectSource> source;
  render::EffectUniforms uniforms{};
};

// A grid laid over the node whose points an effect moves: wobbly windows,
// genie minimise, page curls.
struct Mesh {
  int columns = 0;
  int rows = 0;
  // (columns + 1) × (rows + 1) points in the node's units, row by row.
  std::vector<std::array<float, 2>> points;

  // An undeformed grid over a `width`×`height` node.
  static Mesh grid(int columns, int rows, float width, float height);
  // The bounds of the deformed grid.
  render::Box bounds() const;
};

// What a node draws besides itself. Shadow and backdrop go behind it, the
// border over it; colour, dissolve, shader and mesh change the node's own
// pixels, in that order.
struct Effects {
  std::optional<Shadow> shadow;
  std::optional<Blur> backdrop;
  std::optional<Border> border;
  std::optional<render::ColorMatrix> color;
  std::optional<Dissolve> dissolve;
  std::optional<Shader> shader;
  std::optional<Mesh> mesh;

  // Whether the node's own pixels change.
  bool content() const { return color || dissolve || shader || mesh; }
  bool empty() const { return !shadow && !backdrop && !border && !content(); }
};

} // namespace kwx::scene
