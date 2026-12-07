#include "krakenwx/gfx/Buffer.hpp"
#include "krakenwx/gfx/Format.hpp"

namespace kwx::gfx {

bool Dmabuf::duplicate(Dmabuf &copy) const {
  copy.width = width;
  copy.height = height;
  copy.format = format;
  copy.modifier = modifier;
  copy.planeCount = planeCount;
  for (int i = 0; i < planeCount; ++i) {
    copy.planes[i].fd = planes[i].fd.duplicate();
    copy.planes[i].offset = planes[i].offset;
    copy.planes[i].stride = planes[i].stride;
    if (!copy.planes[i].fd)
      return false;
  }
  return true;
}

Buffer::~Buffer() = default;

void Buffer::drop() {
  dropped_ = true;
  destroyIfDone();
}

void Buffer::unlock() {
  if (--locks_ > 0)
    return;
  released.emit();
  destroyIfDone();
}

void Buffer::destroyIfDone() {
  if (!dropped_ || locks_ > 0)
    return;
  destroying.emit();
  delete this;
}

Buffer::Owner DmabufBuffer::create(Dmabuf attributes) {
  if (attributes.width <= 0 || attributes.height <= 0 ||
      attributes.planeCount < 1 || attributes.planeCount > 4)
    return nullptr;
  return Owner(new DmabufBuffer(std::move(attributes)));
}

Buffer::Owner MemoryBuffer::create(int width, int height,
                                   std::uint32_t format) {
  const auto *info = formatInfo(format);
  if (!info || width <= 0 || height <= 0)
    return nullptr;
  return Owner(new MemoryBuffer(width, height, format,
                                width * info->bytesPerPixel));
}

std::optional<Pixels> MemoryBuffer::beginAccess() {
  return Pixels{data_.get(), format_, stride_};
}

Buffer::Owner SolidBuffer::create(std::array<float, 4> premultiplied) {
  return Owner(new SolidBuffer(premultiplied));
}

} // namespace kwx::gfx
