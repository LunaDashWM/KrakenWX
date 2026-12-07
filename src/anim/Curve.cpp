#include "krakenwx/anim/Curve.hpp"

#include <algorithm>
#include <cmath>

namespace kwx::anim {

namespace {

float cubic(float a, float b, float t) {
  const float u = 1 - t;
  return 3 * u * u * t * a + 3 * u * t * t * b + t * t * t;
}

} // namespace

Curve Curve::bezier(float x1, float y1, float x2, float y2) {
  x1 = std::clamp(x1, 0.0f, 1.0f);
  x2 = std::clamp(x2, 0.0f, 1.0f);
  auto table = std::make_shared<std::array<float, kSamples>>();
  for (std::size_t i = 0; i < kSamples; ++i) {
    // x(t) is monotonic for x1, x2 in [0, 1]: bisect for the t giving x.
    const float x = static_cast<float>(i) / static_cast<float>(kSamples - 1);
    float low = 0, high = 1;
    for (int iteration = 0; iteration < 32; ++iteration) {
      const float middle = (low + high) / 2;
      (cubic(x1, x2, middle) < x ? low : high) = middle;
    }
    (*table)[i] = cubic(y1, y2, (low + high) / 2);
  }
  table->front() = 0;
  table->back() = 1;
  Curve curve;
  curve.table_ = std::move(table);
  return curve;
}

Curve Curve::steps(int count) {
  Curve curve;
  curve.steps_ = std::max(1, count);
  return curve;
}

float Curve::operator()(float progress) const {
  progress = std::clamp(progress, 0.0f, 1.0f);
  if (steps_)
    return std::floor(progress * static_cast<float>(steps_)) /
           static_cast<float>(steps_);
  if (!table_)
    return progress;
  const float position = progress * static_cast<float>(kSamples - 1);
  const auto index = std::min(static_cast<std::size_t>(position), kSamples - 2);
  const float fraction = position - static_cast<float>(index);
  return (*table_)[index] +
         ((*table_)[index + 1] - (*table_)[index]) * fraction;
}

} // namespace kwx::anim
