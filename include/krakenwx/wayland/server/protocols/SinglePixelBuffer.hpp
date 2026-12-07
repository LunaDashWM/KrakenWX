#pragma once

#include "krakenwx/wayland/server/Display.hpp"

#include <memory>

struct wl_global;

namespace kwx::wayland {

// wp_single_pixel_buffer_manager_v1: one-colour buffers (backgrounds, dims),
// drawn as solid rectangles.
class SinglePixelBuffer {
public:
  static std::unique_ptr<SinglePixelBuffer> create(Display &display);
  ~SinglePixelBuffer();
  SinglePixelBuffer(const SinglePixelBuffer &) = delete;
  SinglePixelBuffer &operator=(const SinglePixelBuffer &) = delete;

private:
  SinglePixelBuffer() = default;
  wl_global *global_ = nullptr;
};

} // namespace kwx::wayland
