#pragma once

#include "krakenwx/core/Geometry.hpp"
#include "krakenwx/render/Types.hpp"

#include <algorithm>
#include <array>
#include <cmath>

// Shader parameter blocks shared by both renderers: std140 (GLES uniform
// buffer) and push-constant (Vulkan) layouts agree for vec4 members.
namespace kwx::render::detail {

struct QuadParams {
  float column0[4], column1[4], column2[4];
  float source[4];
  float shape[4];
  float radii[4];
  float color[4];
};

struct EffectParams {
  QuadParams quad;
  float uniforms[32];
};
static_assert(sizeof(EffectParams) == 240);

struct EncodeParams {
  float column0[4], column1[4], column2[4];
  float options[4];
};

template <typename Params> void setColumns(Params &params, const Mat3 &m) {
  float *columns[3] = {params.column0, params.column1, params.column2};
  for (int j = 0; j < 3; ++j) {
    columns[j][0] = m(0, j);
    columns[j][1] = m(1, j);
    columns[j][2] = m(2, j);
    columns[j][3] = 0;
  }
}

inline void set4(float *to, float a, float b, float c, float d) {
  to[0] = a;
  to[1] = b;
  to[2] = c;
  to[3] = d;
}

inline QuadParams textureParams(const Mat3 &projection, const TextureDraw &draw,
                                int textureWidth, int textureHeight) {
  const auto width = static_cast<float>(textureWidth);
  const auto height = static_cast<float>(textureHeight);
  const Box source =
      draw.source.empty() ? Box{0, 0, width, height} : draw.source;
  QuadParams params{};
  setColumns(params, projection * draw.quad.transform);
  set4(params.source, source.x / width, source.y / height, source.width / width,
       source.height / height);
  set4(params.shape, draw.quad.width, draw.quad.height, draw.opacity,
       static_cast<float>(draw.decode));
  std::copy_n(draw.quad.radii.data(), 4, params.radii);
  return params;
}

inline EffectParams effectParams(const Mat3 &projection, const EffectDraw &draw,
                                 int textureWidth, int textureHeight) {
  TextureDraw texture;
  texture.quad = draw.quad;
  texture.source = draw.source;
  texture.opacity = draw.opacity;
  texture.decode = draw.decode;
  EffectParams params{};
  params.quad = textureParams(projection, texture, textureWidth, textureHeight);
  std::copy_n(draw.uniforms.data(), 32, params.uniforms);
  return params;
}

inline QuadParams rectParams(const Mat3 &projection, const RectDraw &draw) {
  QuadParams params{};
  setColumns(params, projection * draw.quad.transform);
  set4(params.shape, draw.quad.width, draw.quad.height, 1, 0);
  std::copy_n(draw.quad.radii.data(), 4, params.radii);
  set4(params.color, draw.color.r, draw.color.g, draw.color.b, draw.color.a);
  return params;
}

inline EncodeParams encodeParams(const Encoding &encoding) {
  EncodeParams params{};
  setColumns(params, encoding.matrix);
  set4(params.options, static_cast<float>(encoding.transfer), encoding.scale, 0,
       0);
  return params;
}

// Target-pixel bounds of the unit square under `transform`.
inline Rect quadBounds(const Mat3 &transform) {
  float left = INFINITY, top = INFINITY, right = -INFINITY, bottom = -INFINITY;
  for (const auto &[x, y] :
       {std::array<float, 2>{0, 0}, {1, 0}, {0, 1}, {1, 1}}) {
    const auto point = transform.apply(x, y);
    left = std::min(left, point[0]);
    top = std::min(top, point[1]);
    right = std::max(right, point[0]);
    bottom = std::max(bottom, point[1]);
  }
  if (!std::isfinite(left) || !std::isfinite(top) || !std::isfinite(right) ||
      !std::isfinite(bottom))
    return {};
  const int x = static_cast<int>(std::floor(left));
  const int y = static_cast<int>(std::floor(top));
  return {x, y, static_cast<int>(std::ceil(right)) - x,
          static_cast<int>(std::ceil(bottom)) - y};
}

} // namespace kwx::render::detail
