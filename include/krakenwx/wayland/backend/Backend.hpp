#pragma once

#include "krakenwx/core/Signal.hpp"
#include "krakenwx/gfx/Device.hpp"
#include "krakenwx/wayland/output/Output.hpp"

namespace kwx::wayland {

// Where outputs (and, for the DRM backend, input devices) come from.
class Backend {
public:
  virtual ~Backend() = default;
  Backend(const Backend &) = delete;
  Backend &operator=(const Backend &) = delete;

  // Announces the outputs present now, then those added later.
  virtual bool start() = 0;
  // The device to allocate output buffers on and render with.
  virtual gfx::Device &device() = 0;

  Signal<Output &> newOutput;

protected:
  Backend() = default;
};

} // namespace kwx::wayland
