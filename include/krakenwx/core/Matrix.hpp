#pragma once

#include <array>
#include <cmath>

namespace kwx {

// A 3×3 projective transform of the plane (row-major), mapping (x, y, 1).
// A 4×4 scene transform restricted to the z = 0 plane reduces to one exactly,
// so renderers draw tilted and perspective quads with it.
struct Mat3 {
  std::array<float, 9> m{1, 0, 0, 0, 1, 0, 0, 0, 1};

  static constexpr Mat3 identity() { return {}; }
  static constexpr Mat3 translate(float x, float y) {
    return {{1, 0, x, 0, 1, y, 0, 0, 1}};
  }
  static constexpr Mat3 scale(float x, float y) {
    return {{x, 0, 0, 0, y, 0, 0, 0, 1}};
  }
  static Mat3 rotate(float radians) {
    const float c = std::cos(radians), s = std::sin(radians);
    return {{c, -s, 0, s, c, 0, 0, 0, 1}};
  }
  // Maps target pixels (origin top-left) to normalized device coordinates.
  static constexpr Mat3 projection(int width, int height) {
    return {{2.0f / static_cast<float>(width), 0, -1, 0,
             2.0f / static_cast<float>(height), -1, 0, 0, 1}};
  }

  constexpr float operator()(int row, int column) const {
    return m[static_cast<std::size_t>(row * 3 + column)];
  }

  friend constexpr Mat3 operator*(const Mat3 &a, const Mat3 &b) {
    Mat3 r{{}};
    for (int i = 0; i < 3; ++i)
      for (int j = 0; j < 3; ++j)
        r.m[static_cast<std::size_t>(i * 3 + j)] =
            a(i, 0) * b(0, j) + a(i, 1) * b(1, j) + a(i, 2) * b(2, j);
    return r;
  }

  // The image of (x, y), divided by w.
  constexpr std::array<float, 2> apply(float x, float y) const {
    const float w = m[6] * x + m[7] * y + m[8];
    return {(m[0] * x + m[1] * y + m[2]) / w, (m[3] * x + m[4] * y + m[5]) / w};
  }
};

} // namespace kwx
