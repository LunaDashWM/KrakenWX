#pragma once

#include <array>
#include <memory>

namespace kwx::anim {

// Easing from progress (0..1) to an eased progress, which may overshoot.
// Bézier curves are baked into a lookup table once; copies share it.
class Curve {
public:
  static Curve linear() { return {}; }
  // A CSS cubic-bezier(x1, y1, x2, y2).
  static Curve bezier(float x1, float y1, float x2, float y2);
  // `count` equal jumps, the last at the end.
  static Curve steps(int count);

  float operator()(float progress) const;

private:
  static constexpr std::size_t kSamples = 256;
  std::shared_ptr<const std::array<float, kSamples>> table_;
  int steps_ = 0;
};

} // namespace kwx::anim
