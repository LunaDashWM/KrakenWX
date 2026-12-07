#pragma once

#include "krakenwx/core/Signal.hpp"

#include <chrono>
#include <cstddef>
#include <functional>
#include <vector>

namespace kwx::anim {

// CLOCK_MONOTONIC, the clock of presentation timestamps.
using Clock = std::chrono::steady_clock;
using Time = Clock::time_point;

class Animator;

// Something advanced by an Animator while it runs.
class Animation {
public:
  virtual ~Animation() { stop(); }
  Animation(const Animation &) = delete;
  Animation &operator=(const Animation &) = delete;

  bool running() const { return index_ != kStopped; }

protected:
  explicit Animation(Animator &animator) : animator_(animator) {}
  void start();
  void stop();
  // Advances to `time`; returns false once finished (the animator then
  // stops it).
  virtual bool advance(Time time) = 0;
  // The time an animation started now begins from.
  Time now() const;

private:
  friend Animator;
  static constexpr std::size_t kStopped = static_cast<std::size_t>(-1);
  Animator &animator_;
  std::size_t index_ = kStopped;
};

// Runs animations on the presentation clock: each output calls tick() with
// the time its next frame reaches the screen, so motion is evaluated where it
// is seen, at any refresh rate, with VRR and with tearing. With nothing
// running it costs nothing.
class Animator {
public:
  Animator() = default;
  ~Animator();
  Animator(const Animator &) = delete;
  Animator &operator=(const Animator &) = delete;

  // Advances everything running to `time`; earlier times than the last are
  // ignored, so outputs may tick in any order.
  void tick(Time time);
  bool running() const { return live_ > 0; }
  // The latest of the clock and the last tick.
  Time now() const;

  // The first animation started: outputs showing it need frames.
  Signal<> started;

private:
  friend Animation;
  void add(Animation &animation);
  void remove(Animation &animation);

  std::vector<Animation *> animations_;
  std::size_t live_ = 0;
  Time last_{};
};

// Calls `callback` once the presentation clock passes `delay` from now, for
// sequencing animations. Destroying it cancels it.
class Timer final : public Animation {
public:
  Timer(Animator &animator, std::chrono::nanoseconds delay,
        std::function<void()> callback);

private:
  bool advance(Time time) override;
  Time deadline_;
  std::function<void()> callback_;
};

} // namespace kwx::anim
