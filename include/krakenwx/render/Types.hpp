#pragma once

#include "krakenwx/core/Matrix.hpp"

#include <algorithm>
#include <array>

namespace kwx::render {

// Premultiplied RGBA.
struct Color {
  float r = 0, g = 0, b = 0, a = 0;
};

struct Box {
  float x = 0, y = 0, width = 0, height = 0;
  bool empty() const { return width <= 0 || height <= 0; }
};

// Corner radii in the quad's own units: top-left, top-right, bottom-right,
// bottom-left.
using Corners = std::array<float, 4>;

inline bool rounded(const Corners &radii) {
  return std::ranges::any_of(radii, [](float r) { return r > 0; });
}

enum class Filter { Linear, Nearest };

// How stored values relate to light.
enum class Transfer {
  Srgb,   // SDR content and SDR outputs
  Linear, // FP16 composition buffers
  Pq,     // HDR10 outputs (SMPTE ST 2084)
};

// A quad is the unit square mapped by `transform` into target pixels; `width`
// and `height` are its size in its own units, used for corners.
struct Quad {
  Mat3 transform;
  float width = 0;
  float height = 0;
  Corners radii{};
};

struct TextureDraw {
  Quad quad;
  // Texels of the texture to show; empty for all of it.
  Box source;
  float opacity = 1;
  Filter filter = Filter::Linear;
  // Decode the texture's values with this transfer before drawing (Srgb when
  // composing SDR content into a linear target, Linear to draw as stored).
  Transfer decode = Transfer::Linear;
};

// An effect's own parameters: the shader reads them as `p.u[0..7]`.
using EffectUniforms = std::array<float, 32>;

struct EffectDraw {
  Quad quad;
  // Texels of the first input to show; empty for all of it.
  Box source;
  float opacity = 1;
  Filter filter = Filter::Linear;
  // Decode applied by the shader's sampleImage().
  Transfer decode = Transfer::Linear;
  EffectUniforms uniforms{};
  // Blend over the target, or replace what is there.
  bool blend = true;
};

struct RectDraw {
  Quad quad;
  Color color;
};

// The final pass from a linear composition to an output's encoding.
struct Encoding {
  Transfer transfer = Transfer::Srgb;
  // Applied to linear values: primaries conversion, colour transform, night
  // light.
  Mat3 matrix;
  // Linear 1.0 in nits divided by the transfer's peak (PQ: 10000 nits).
  float scale = 1;
};

} // namespace kwx::render
