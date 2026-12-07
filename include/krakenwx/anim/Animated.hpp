#pragma once

#include "krakenwx/anim/Animator.hpp"
#include "krakenwx/anim/Config.hpp"
#include "krakenwx/render/Types.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <memory>

namespace kwx::anim {

// How a value splits into the floats that animate independently.
template <typename T> struct Components;

template <> struct Components<float> {
  static constexpr std::size_t size = 1;
  static float get(const float &value, std::size_t) { return value; }
  static void set(float &value, std::size_t, float component) {
    value = component;
  }
};

template <std::size_t N> struct Components<std::array<float, N>> {
  static constexpr std::size_t size = N;
  static float get(const std::array<float, N> &value, std::size_t i) {
    return value[i];
  }
  static void set(std::array<float, N> &value, std::size_t i, float component) {
    value[i] = component;
  }
};

template <> struct Components<render::Color> {
  static constexpr std::size_t size = 4;
  static float get(const render::Color &color, std::size_t i) {
    return i == 0 ? color.r : i == 1 ? color.g : i == 2 ? color.b : color.a;
  }
  static void set(render::Color &color, std::size_t i, float component) {
    (i == 0   ? color.r
     : i == 1 ? color.g
     : i == 2 ? color.b
              : color.a) = component;
  }
};

// A value moving toward a target on a spring or a curve, as its config says.
// `apply` receives every new value (a scene property, an effect uniform).
// Retargeting a running spring keeps its velocity, so interrupted motions
// stay smooth.
template <typename T> class Animated final : public Animation {
  using C = Components<T>;

public:
  using Apply = std::function<void(const T &)>;

  Animated(Animator &animator, std::shared_ptr<const Config> config, T value,
           Apply apply = {})
      : Animation(animator), config_(std::move(config)),
        apply_(std::move(apply)), value_(value), target_(value), from_(value) {}

  const T &value() const { return value_; }
  const T &target() const { return target_; }

  void setConfig(std::shared_ptr<const Config> config) {
    config_ = std::move(config);
  }
  // The size of one unit of the value for a spring's rest thresholds (which
  // are in pixels): 1 for pixels, about 1/255 for opacity and colours.
  void setUnit(float unit) { unit_ = unit; }

  void setTarget(const T &target) {
    target_ = target;
    if (!config_->enabled()) {
      warp(target);
      return;
    }
    style_ = config_->style();
    slowdown_ = std::max(1e-3, config_->slowdown());
    const Time time = now();
    const bool moving = running();
    double distance = 0;
    for (std::size_t i = 0; i < C::size; ++i) {
      const double offset = C::get(value_, i) - C::get(target_, i);
      offset_[i] = offset;
      if (!moving)
        velocity_[i] = 0;
      distance += offset * offset;
    }
    distance_ = std::sqrt(distance);
    from_ = value_;
    start_ = time;
    if (!moving)
      last_ = time;
    if (distance_ == 0 &&
        std::ranges::all_of(velocity_, [](double v) { return v == 0; })) {
      stop();
      return;
    }
    start();
  }

  // Jumps to `value` and stops.
  void warp(const T &value) {
    stop();
    value_ = target_ = from_ = value;
    offset_.fill(0);
    velocity_.fill(0);
    if (apply_)
      apply_(value_);
  }

  // 0 at the start of the current motion, 1 at its target.
  float progress() const {
    if (!running())
      return 1;
    if (const auto *timed = std::get_if<Timed>(&style_))
      return std::clamp(elapsed(last_, *timed), 0.0f, 1.0f);
    double distance = 0;
    for (double offset : offset_)
      distance += offset * offset;
    return distance_ > 0 ? std::clamp(static_cast<float>(
                                          1 - std::sqrt(distance) / distance_),
                                      0.0f, 1.0f)
                         : 1.0f;
  }

  // The value reached its target.
  Signal<> finished;

private:
  float elapsed(Time time, const Timed &timed) const {
    const double duration =
        static_cast<double>(timed.duration.count()) * slowdown_;
    return duration > 0
               ? static_cast<float>(
                     static_cast<double>((time - start_).count()) / duration)
               : 1.0f;
  }

  bool advance(Time time) override {
    bool done = true;
    if (const auto *timed = std::get_if<Timed>(&style_)) {
      last_ = time;
      const float t = std::min(1.0f, elapsed(time, *timed));
      const float eased = timed->curve(t);
      for (std::size_t i = 0; i < C::size; ++i) {
        const float from = C::get(from_, i), to = C::get(target_, i);
        C::set(value_, i, from + (to - from) * eased);
        offset_[i] = C::get(value_, i) - to;
      }
      done = t >= 1;
    } else {
      const auto &spring = std::get<Spring>(style_);
      const double seconds =
          std::chrono::duration<double>(time - last_).count() / slowdown_;
      last_ = time;
      for (std::size_t i = 0; i < C::size; ++i) {
        spring.step(offset_[i], velocity_[i], seconds);
        C::set(value_, i, C::get(target_, i) + static_cast<float>(offset_[i]));
        done = done && spring.settled(offset_[i] / unit_, velocity_[i] / unit_);
      }
    }
    if (done) {
      value_ = target_;
      offset_.fill(0);
      velocity_.fill(0);
    }
    if (apply_)
      apply_(value_);
    if (!done)
      return true;
    stop();
    finished.emit();
    return false;
  }

  std::shared_ptr<const Config> config_;
  Apply apply_;
  T value_;
  T target_;
  T from_;
  Style style_;
  double slowdown_ = 1;
  Time start_{};
  Time last_{};
  std::array<double, C::size> offset_{};
  std::array<double, C::size> velocity_{};
  double distance_ = 0;
  float unit_ = 1;
};

} // namespace kwx::anim
