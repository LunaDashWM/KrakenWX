#pragma once

#include "krakenwx/core/EventLoop.hpp"
#include "krakenwx/wayland/backend/Backend.hpp"

#include <memory>
#include <vector>

namespace kwx::wayland::headless {

class Output;

// Outputs without displays, refreshing on timers: tests, remote desktops,
// screen recording of virtual screens.
class Backend final : public wayland::Backend {
public:
  // Renders on the first render node.
  static std::unique_ptr<Backend> create(EventLoop &loop);
  ~Backend() override;

  bool start() override;
  gfx::Device &device() override { return *device_; }

  // An output with one mode, scanning out `formats`.
  wayland::Output &addOutput(const Mode &mode, gfx::FormatSet formats);

private:
  Backend(EventLoop &loop, std::unique_ptr<gfx::Device> device);

  EventLoop &loop_;
  std::unique_ptr<gfx::Device> device_;
  std::vector<std::unique_ptr<Output>> outputs_;
  bool started_ = false;
  int next_ = 1;
};

} // namespace kwx::wayland::headless
