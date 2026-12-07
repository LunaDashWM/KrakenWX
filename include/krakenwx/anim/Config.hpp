#pragma once

#include "krakenwx/anim/Curve.hpp"
#include "krakenwx/anim/Spring.hpp"

#include <chrono>
#include <memory>
#include <optional>
#include <variant>

namespace kwx::anim {

// Moves along a curve for a fixed time.
struct Timed {
  Curve curve;
  std::chrono::nanoseconds duration{std::chrono::milliseconds(200)};
};

using Style = std::variant<Spring, Timed>;

// How a family of animations runs. Whatever a config leaves unset comes from
// its parent, so one setting can tune a whole family (window movement, all
// window animations, every animation).
class Config {
public:
  Config() = default;
  explicit Config(std::shared_ptr<const Config> parent)
      : parent_(std::move(parent)) {}

  void setEnabled(std::optional<bool> enabled) { enabled_ = enabled; }
  void setStyle(std::optional<Style> style) { style_ = std::move(style); }
  // Multiplies durations and spring time (2 runs twice as slow).
  void setSlowdown(std::optional<double> factor) { slowdown_ = factor; }

  bool enabled() const;
  Style style() const;
  double slowdown() const;

private:
  std::shared_ptr<const Config> parent_;
  std::optional<bool> enabled_;
  std::optional<Style> style_;
  std::optional<double> slowdown_;
};

} // namespace kwx::anim
