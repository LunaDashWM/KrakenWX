#pragma once

#include "krakenwx/core/Signal.hpp"
#include "krakenwx/gfx/Device.hpp"
#include "krakenwx/wayland/output/Output.hpp"

namespace kwx::wayland {

// Where outputs (and, for the DRM platform, input devices) come from.
class Platform {
public:
  virtual ~Platform() = default;
  Platform(const Platform &) = delete;
  Platform &operator=(const Platform &) = delete;

  // Announces the outputs present now, then those added later.
  virtual bool start() = 0;
  // The device to allocate output buffers on and render with.
  virtual gfx::Device &device() = 0;

  Signal<Output &> newOutput;

protected:
  Platform() = default;
};

} // namespace kwx::wayland
