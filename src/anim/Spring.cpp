#include "krakenwx/anim/Spring.hpp"

#include <algorithm>
#include <cmath>

namespace kwx::anim {

void Spring::step(double &offset, double &velocity, double seconds) const {
  if (seconds <= 0.0)
    return;
  const double omega = std::sqrt(std::max(1e-6, stiffness));
  const double zeta = std::max(0.0, dampingRatio);
  const double x = offset;
  const double v = velocity;
  if (std::abs(zeta - 1.0) < 1e-6) {
    const double b = v + omega * x;
    const double decay = std::exp(-omega * seconds);
    offset = (x + b * seconds) * decay;
    velocity = (b - omega * (x + b * seconds)) * decay;
  } else if (zeta < 1.0) {
    const double damped = omega * std::sqrt(1.0 - zeta * zeta);
    const double b = (v + zeta * omega * x) / damped;
    const double decay = std::exp(-zeta * omega * seconds);
    const double cosine = std::cos(damped * seconds);
    const double sine = std::sin(damped * seconds);
    offset = decay * (x * cosine + b * sine);
    velocity = decay * ((b * damped - zeta * omega * x) * cosine -
                        (x * damped + zeta * omega * b) * sine);
  } else {
    const double root = omega * std::sqrt(zeta * zeta - 1.0);
    const double r1 = -zeta * omega + root;
    const double r2 = -zeta * omega - root;
    const double c1 = (v - r2 * x) / (r1 - r2);
    const double c2 = x - c1;
    const double e1 = std::exp(r1 * seconds);
    const double e2 = std::exp(r2 * seconds);
    offset = c1 * e1 + c2 * e2;
    velocity = c1 * r1 * e1 + c2 * r2 * e2;
  }
}

bool Spring::settled(double offset, double velocity) const {
  return std::abs(offset) < restDistance && std::abs(velocity) < restSpeed;
}

} // namespace kwx::anim
