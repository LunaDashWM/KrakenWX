#include "krakenwx/gfx/Device.hpp"

#include <fcntl.h>
#include <gbm.h>
#include <sys/stat.h>
#include <xf86drm.h>

namespace kwx::gfx {
namespace {

class GbmBuffer final : public Buffer {
public:
  // Takes ownership of `bo`.
  static std::shared_ptr<GbmBuffer> wrap(gbm_bo *bo) {
    Dmabuf attributes;
    attributes.width = static_cast<int>(gbm_bo_get_width(bo));
    attributes.height = static_cast<int>(gbm_bo_get_height(bo));
    attributes.format = gbm_bo_get_format(bo);
    attributes.modifier = gbm_bo_get_modifier(bo);
    attributes.planeCount = gbm_bo_get_plane_count(bo);
    for (int i = 0; i < attributes.planeCount; ++i) {
      attributes.planes[i].fd = UniqueFd(gbm_bo_get_fd_for_plane(bo, i));
      attributes.planes[i].offset = gbm_bo_get_offset(bo, i);
      attributes.planes[i].stride = gbm_bo_get_stride_for_plane(bo, i);
      if (!attributes.planes[i].fd) {
        gbm_bo_destroy(bo);
        return nullptr;
      }
    }
    return std::shared_ptr<GbmBuffer>(new GbmBuffer(bo, std::move(attributes)));
  }
  ~GbmBuffer() override {
    endAccess();
    gbm_bo_destroy(bo_);
  }
  const Dmabuf *dmabuf() const override { return &attributes_; }
  // Linear buffers only: others map through a staging copy, if at all.
  std::optional<Pixels> beginAccess() override {
    if (mapping_)
      return std::nullopt;
    std::uint32_t stride = 0;
    void *data =
        gbm_bo_map(bo_, 0, 0, gbm_bo_get_width(bo_), gbm_bo_get_height(bo_),
                   GBM_BO_TRANSFER_READ_WRITE, &stride, &mapping_);
    if (!data) {
      mapping_ = nullptr;
      return std::nullopt;
    }
    return Pixels{data, attributes_.format, static_cast<int>(stride)};
  }
  void endAccess() override {
    if (mapping_)
      gbm_bo_unmap(bo_, mapping_);
    mapping_ = nullptr;
  }

private:
  GbmBuffer(gbm_bo *bo, Dmabuf attributes)
      : Buffer(attributes.width, attributes.height), bo_(bo),
        attributes_(std::move(attributes)) {}

  gbm_bo *bo_;
  Dmabuf attributes_;
  void *mapping_ = nullptr;
};

} // namespace

std::unique_ptr<Device> Device::create(UniqueFd fd) {
  if (!fd)
    return nullptr;
  gbm_device *gbm = gbm_create_device(fd.get());
  if (!gbm)
    return nullptr;
  std::unique_ptr<Device> device(new Device(std::move(fd), gbm));
  struct stat info{};
  if (fstat(device->fd(), &info) == 0)
    device->id_ = info.st_rdev;
  if (char *node = drmGetRenderDeviceNameFromFd(device->fd())) {
    device->renderNode_ = node;
    free(node);
  }
  std::uint64_t capability = 0;
  device->timelines_ =
      drmGetCap(device->fd(), DRM_CAP_SYNCOBJ_TIMELINE, &capability) == 0 &&
      capability;
  return device;
}

std::unique_ptr<Device> Device::openRenderNode() {
  drmDevicePtr devices[64];
  const int count = drmGetDevices2(0, devices, 64);
  std::unique_ptr<Device> device;
  for (int i = 0; i < count && !device; ++i)
    if (devices[i]->available_nodes & (1 << DRM_NODE_RENDER))
      device = create(UniqueFd(
          open(devices[i]->nodes[DRM_NODE_RENDER], O_RDWR | O_CLOEXEC)));
  if (count > 0)
    drmFreeDevices(devices, count);
  return device;
}

std::unique_ptr<Device> Device::openRenderNode(dev_t device) {
  drmDevice *dev = nullptr;
  if (device && drmGetDeviceFromDevId(device, 0, &dev) == 0) {
    UniqueFd fd;
    if (dev->available_nodes & (1 << DRM_NODE_RENDER))
      fd = UniqueFd(open(dev->nodes[DRM_NODE_RENDER], O_RDWR | O_CLOEXEC));
    drmFreeDevice(&dev);
    if (fd)
      if (auto result = create(std::move(fd)))
        return result;
  }
  return openRenderNode();
}

Device::~Device() { gbm_device_destroy(gbm_); }

std::shared_ptr<Buffer>
Device::allocate(int width, int height, std::uint32_t format,
                 std::span<const std::uint64_t> modifiers,
                 std::uint32_t usage) {
  std::uint32_t flags = 0;
  if (usage & Render)
    flags |= GBM_BO_USE_RENDERING;
  if (usage & Scanout)
    flags |= GBM_BO_USE_SCANOUT;
  if (usage & Linear)
    flags |= GBM_BO_USE_LINEAR;
  const auto w = static_cast<std::uint32_t>(width);
  const auto h = static_cast<std::uint32_t>(height);
  gbm_bo *bo = modifiers.empty() || (usage & Linear)
                   ? gbm_bo_create(gbm_, w, h, format, flags)
                   : gbm_bo_create_with_modifiers2(
                         gbm_, w, h, format, modifiers.data(),
                         static_cast<unsigned>(modifiers.size()), flags);
  if (!bo)
    return nullptr;
  return GbmBuffer::wrap(bo);
}

} // namespace kwx::gfx
