#pragma once

#include "krakenwx/core/Matrix.hpp"
#include "krakenwx/render/Types.hpp"

#include <array>

namespace kwx::render {

// A colour transform on unpremultiplied RGB: rows of (r, g, b, offset).
struct ColorMatrix {
  std::array<float, 12> rows{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};

  static ColorMatrix identity() { return {}; }
  // Towards black by `amount` (0..1).
  static ColorMatrix dim(float amount);
  // 0 grey, 1 unchanged, above 1 more saturated.
  static ColorMatrix saturation(float saturation);
  // Towards `color` (unpremultiplied) by `amount`.
  static ColorMatrix tint(const Color &color, float amount);
  static ColorMatrix invert();
  // Warmer light: 6500 K is neutral, down to 2500 K.
  static ColorMatrix nightLight(int kelvin);

  // `b` then `a`.
  friend ColorMatrix operator*(const ColorMatrix &a, const ColorMatrix &b);
  bool isIdentity() const { return rows == ColorMatrix{}.rows; }
};

// Night light for an output's encoding (Encoding::matrix).
Mat3 nightLightMatrix(int kelvin);

} // namespace kwx::render
