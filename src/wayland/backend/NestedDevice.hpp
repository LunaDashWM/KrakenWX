#pragma once

#include "krakenwx/gfx/Device.hpp"

#include <fcntl.h>
#include <xf86drm.h>

#include <memory>

namespace kwx::wayland::nested {

// The render node of the host's `device`, else the first render node.
inline std::unique_ptr<gfx::Device> openDevice(dev_t device) {
  drmDevice *dev = nullptr;
  if (device && drmGetDeviceFromDevId(device, 0, &dev) == 0) {
    UniqueFd fd;
    if (dev->available_nodes & (1 << DRM_NODE_RENDER))
      fd = UniqueFd(open(dev->nodes[DRM_NODE_RENDER], O_RDWR | O_CLOEXEC));
    drmFreeDevice(&dev);
    if (fd)
      if (auto result = gfx::Device::create(std::move(fd)))
        return result;
  }
  return gfx::Device::openRenderNode();
}

} // namespace kwx::wayland::nested
