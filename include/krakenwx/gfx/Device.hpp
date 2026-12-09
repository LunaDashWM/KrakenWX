#pragma once

#include "krakenwx/core/UniqueFd.hpp"
#include "krakenwx/gfx/Buffer.hpp"
#include "krakenwx/gfx/Format.hpp"

#include <cstdint>
#include <memory>
#include <span>
#include <string>

#include <sys/types.h>

struct gbm_device;

namespace kwx::gfx {

// A DRM device used to allocate buffers (GBM) and to create sync timelines.
class Device {
public:
  enum Usage : std::uint32_t {
    Render = 1 << 0,
    Scanout = 1 << 1,
    Linear = 1 << 2,
  };

  // Takes a DRM fd (primary or render node).
  static std::unique_ptr<Device> create(UniqueFd fd);
  // The first render node, for headless and nested sessions.
  static std::unique_ptr<Device> openRenderNode();
  // The render node of `device` (a host's, a DRI3 server's), else the first
  // render node.
  static std::unique_ptr<Device> openRenderNode(dev_t device);
  ~Device();
  Device(const Device &) = delete;
  Device &operator=(const Device &) = delete;

  int fd() const { return fd_.get(); }
  dev_t id() const { return id_; }
  gbm_device *gbm() const { return gbm_; }
  // The render node of this device, for clients (linux-dmabuf feedback).
  const std::string &renderNode() const { return renderNode_; }
  bool timelines() const { return timelines_; }

  // `modifiers` empty: the driver chooses (implicit modifier).
  std::shared_ptr<Buffer> allocate(int width, int height, std::uint32_t format,
                                   std::span<const std::uint64_t> modifiers,
                                   std::uint32_t usage);

private:
  Device(UniqueFd fd, gbm_device *gbm) : fd_(std::move(fd)), gbm_(gbm) {}

  UniqueFd fd_;
  gbm_device *gbm_;
  dev_t id_ = 0;
  std::string renderNode_;
  bool timelines_ = false;
};

} // namespace kwx::gfx
