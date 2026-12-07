#pragma once

#include "krakenwx/gfx/Buffer.hpp"

#include <memory>

struct wl_resource;

namespace kwx::wayland {

// The buffer of a wl_buffer resource: one per resource, released to the
// client when the last lock on it goes. nullptr for unknown buffer types.
std::shared_ptr<gfx::Buffer> clientBuffer(wl_resource *resource);

// Ties a wl_buffer made by a protocol (linux-dmabuf, single-pixel) to its
// buffer.
void attachClientBuffer(wl_resource *resource,
                        std::shared_ptr<gfx::Buffer> buffer);

} // namespace kwx::wayland
