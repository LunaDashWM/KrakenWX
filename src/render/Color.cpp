#include "krakenwx/render/Color.hpp"

#include <algorithm>
#include <cmath>

namespace kwx::render {

namespace {

// The green and blue gains of a black body at `kelvin` against 6500 K.
std::array<float, 2> nightGains(int kelvin) {
  kelvin = std::clamp(kelvin, 2500, 6500);
  if (kelvin == 6500)
    return {1, 1};
  const double temperature = kelvin / 100.0;
  return {static_cast<float>(std::min(
              1.0, (99.4708025861 * std::log(temperature) - 161.1195681661) /
                       255.0)),
          static_cast<float>(std::min(
              1.0,
              (138.5177312231 * std::log(temperature - 10.0) - 305.0447927307) /
                  255.0))};
}

} // namespace

ColorMatrix ColorMatrix::dim(float amount) {
  const float k = 1 - std::clamp(amount, 0.0f, 1.0f);
  return {{k, 0, 0, 0, 0, k, 0, 0, 0, 0, k, 0}};
}

ColorMatrix ColorMatrix::saturation(float s) {
  constexpr float r = 0.2126f, g = 0.7152f, b = 0.0722f;
  return {{r + (1 - r) * s, g - g * s, b - b * s, 0, //
           r - r * s, g + (1 - g) * s, b - b * s, 0, //
           r - r * s, g - g * s, b + (1 - b) * s, 0}};
}

ColorMatrix ColorMatrix::tint(const Color &color, float amount) {
  const float k = 1 - std::clamp(amount, 0.0f, 1.0f);
  const float t = 1 - k;
  return {{k, 0, 0, color.r * t, 0, k, 0, color.g * t, 0, 0, k, color.b * t}};
}

ColorMatrix ColorMatrix::invert() {
  return {{-1, 0, 0, 1, 0, -1, 0, 1, 0, 0, -1, 1}};
}

ColorMatrix ColorMatrix::nightLight(int kelvin) {
  const auto [green, blue] = nightGains(kelvin);
  return {{1, 0, 0, 0, 0, green, 0, 0, 0, 0, blue, 0}};
}

ColorMatrix operator*(const ColorMatrix &a, const ColorMatrix &b) {
  ColorMatrix result;
  for (int i = 0; i < 3; ++i) {
    for (int j = 0; j < 3; ++j) {
      float sum = 0;
      for (int k = 0; k < 3; ++k)
        sum += a.rows[static_cast<std::size_t>(i * 4 + k)] *
               b.rows[static_cast<std::size_t>(k * 4 + j)];
      result.rows[static_cast<std::size_t>(i * 4 + j)] = sum;
    }
    float offset = a.rows[static_cast<std::size_t>(i * 4 + 3)];
    for (int k = 0; k < 3; ++k)
      offset += a.rows[static_cast<std::size_t>(i * 4 + k)] *
                b.rows[static_cast<std::size_t>(k * 4 + 3)];
    result.rows[static_cast<std::size_t>(i * 4 + 3)] = offset;
  }
  return result;
}

Mat3 nightLightMatrix(int kelvin) {
  const auto [green, blue] = nightGains(kelvin);
  return {{1, 0, 0, 0, green, 0, 0, 0, blue}};
}

} // namespace kwx::render
