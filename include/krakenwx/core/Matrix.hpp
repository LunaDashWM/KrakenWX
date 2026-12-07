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
  // Maps the unit square's corners (0,0), (1,0), (1,1), (0,1) onto `quad`'s,
  // projectively (Heckbert).
  static constexpr Mat3
  squareTo(const std::array<std::array<float, 2>, 4> &quad) {
    const auto [x0, y0] = quad[0];
    const auto [x1, y1] = quad[1];
    const auto [x2, y2] = quad[2];
    const auto [x3, y3] = quad[3];
    const float dx1 = x1 - x2, dx2 = x3 - x2, dx3 = x0 - x1 + x2 - x3;
    const float dy1 = y1 - y2, dy2 = y3 - y2, dy3 = y0 - y1 + y2 - y3;
    const float denominator = dx1 * dy2 - dx2 * dy1;
    const float g =
        denominator != 0 ? (dx3 * dy2 - dx2 * dy3) / denominator : 0;
    const float h =
        denominator != 0 ? (dx1 * dy3 - dx3 * dy1) / denominator : 0;
    return {{x1 - x0 + g * x1, x3 - x0 + h * x3, x0, y1 - y0 + g * y1,
             y3 - y0 + h * y3, y0, g, h, 1}};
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

  // Rectangles stay axis-aligned rectangles (90° turns and flips included).
  constexpr bool rectilinear() const {
    return m[6] == 0 && m[7] == 0 &&
           ((m[1] == 0 && m[3] == 0) || (m[0] == 0 && m[4] == 0));
  }

  // False when the transform is singular (a quad seen edge-on).
  bool invert(Mat3 &inverse) const {
    const float a = m[0], b = m[1], c = m[2], d = m[3], e = m[4], f = m[5],
                g = m[6], h = m[7], i = m[8];
    const float A = e * i - f * h, B = -(d * i - f * g), C = d * h - e * g;
    const float determinant = a * A + b * B + c * C;
    if (std::abs(determinant) < 1e-12f)
      return false;
    const float k = 1.0f / determinant;
    inverse.m = {A * k, -(b * i - c * h) * k, (b * f - c * e) * k,
                 B * k, (a * i - c * g) * k,  -(a * f - c * d) * k,
                 C * k, -(a * h - b * g) * k, (a * e - b * d) * k};
    return true;
  }
};

// A 4×4 transform (row-major) of points (x, y, z, 1). Scene nodes use it for
// rotations about any axis and perspective.
struct Mat4 {
  std::array<float, 16> m{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};

  static constexpr Mat4 identity() { return {}; }
  // A transform of the plane, leaving z alone.
  static constexpr Mat4 fromPlane(const Mat3 &p) {
    return {{p.m[0], p.m[1], 0, p.m[2], p.m[3], p.m[4], 0, p.m[5], 0, 0, 1, 0,
             p.m[6], p.m[7], 0, p.m[8]}};
  }
  static constexpr Mat4 translate(float x, float y, float z = 0) {
    return {{1, 0, 0, x, 0, 1, 0, y, 0, 0, 1, z, 0, 0, 0, 1}};
  }
  static constexpr Mat4 scale(float x, float y, float z = 1) {
    return {{x, 0, 0, 0, 0, y, 0, 0, 0, 0, z, 0, 0, 0, 0, 1}};
  }
  static Mat4 rotateX(float radians) {
    const float c = std::cos(radians), s = std::sin(radians);
    return {{1, 0, 0, 0, 0, c, -s, 0, 0, s, c, 0, 0, 0, 0, 1}};
  }
  static Mat4 rotateY(float radians) {
    const float c = std::cos(radians), s = std::sin(radians);
    return {{c, 0, s, 0, 0, 1, 0, 0, -s, 0, c, 0, 0, 0, 0, 1}};
  }
  static Mat4 rotateZ(float radians) {
    const float c = std::cos(radians), s = std::sin(radians);
    return {{c, -s, 0, 0, s, c, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}};
  }
  // A viewer `distance` units in front of the z = 0 plane (CSS perspective).
  static constexpr Mat4 perspective(float distance) {
    return {{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, -1.0f / distance, 1}};
  }

  constexpr float operator()(int row, int column) const {
    return m[static_cast<std::size_t>(row * 4 + column)];
  }

  friend constexpr Mat4 operator*(const Mat4 &a, const Mat4 &b) {
    Mat4 r{{}};
    for (int i = 0; i < 4; ++i)
      for (int j = 0; j < 4; ++j) {
        float sum = 0;
        for (int k = 0; k < 4; ++k)
          sum += a(i, k) * b(k, j);
        r.m[static_cast<std::size_t>(i * 4 + j)] = sum;
      }
    return r;
  }

  // The transform restricted to the z = 0 plane, projected back onto it.
  constexpr Mat3 plane() const {
    return {{m[0], m[1], m[3], m[4], m[5], m[7], m[12], m[13], m[15]}};
  }
};

// How an output's buffer holds the image: rotated clockwise, optionally
// mirrored horizontally first.
enum class Transform {
  Normal,
  Rotate90,
  Rotate180,
  Rotate270,
  Flipped,
  Flipped90,
  Flipped180,
  Flipped270,
};

constexpr bool swapsAxes(Transform transform) {
  return transform == Transform::Rotate90 ||
         transform == Transform::Rotate270 ||
         transform == Transform::Flipped90 ||
         transform == Transform::Flipped270;
}

// Maps an image of `width`×`height` (before the transform) into the buffer.
constexpr Mat3 transformMatrix(Transform transform, float width, float height) {
  const auto rotation = static_cast<int>(transform) % 4;
  const bool flipped = static_cast<int>(transform) >= 4;
  Mat3 result = flipped ? Mat3{{-1, 0, width, 0, 1, 0, 0, 0, 1}} : Mat3{};
  switch (rotation) {
  case 1:
    return Mat3{{0, -1, height, 1, 0, 0, 0, 0, 1}} * result;
  case 2:
    return Mat3{{-1, 0, width, 0, -1, height, 0, 0, 1}} * result;
  case 3:
    return Mat3{{0, 1, 0, -1, 0, width, 0, 0, 1}} * result;
  default:
    return result;
  }
}

} // namespace kwx
