#pragma once

namespace kwx::anim {

// A damped spring (unit mass). Interrupted motions keep their velocity.
struct Spring {
  double stiffness = 800.0;
  // 1 is critically damped; below 1 overshoots.
  double dampingRatio = 1.0;
  // Settled once the remaining distance (logical pixels) and the speed
  // (pixels per second) are below these.
  double restDistance = 0.5;
  double restSpeed = 10.0;

  // Advances by `seconds`: `offset` is the value minus its target. Exact for
  // any step length, so the motion does not depend on the frame rate.
  void step(double &offset, double &velocity, double seconds) const;
  bool settled(double offset, double velocity) const;
};

} // namespace kwx::anim
