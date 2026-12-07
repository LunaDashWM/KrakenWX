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

Buffer::~Buffer() { destroying.emit(); }

void Buffer::unlock() {
  if (--locks_ == 0)
    released.emit();
}

std::shared_ptr<DmabufBuffer> DmabufBuffer::create(Dmabuf attributes) {
  if (attributes.width <= 0 || attributes.height <= 0 ||
      attributes.planeCount < 1 || attributes.planeCount > 4)
    return nullptr;
  return std::shared_ptr<DmabufBuffer>(new DmabufBuffer(std::move(attributes)));
}

std::shared_ptr<MemoryBuffer> MemoryBuffer::create(int width, int height,
                                                  std::uint32_t format) {
  const auto *info = formatInfo(format);
  if (!info || width <= 0 || height <= 0)
    return nullptr;
  return std::shared_ptr<MemoryBuffer>(
      new MemoryBuffer(width, height, format, width * info->bytesPerPixel));
}

std::optional<Pixels> MemoryBuffer::beginAccess() {
  return Pixels{data_.get(), format_, stride_};
}

std::shared_ptr<SolidBuffer>
SolidBuffer::create(std::array<float, 4> premultiplied) {
  return std::shared_ptr<SolidBuffer>(new SolidBuffer(premultiplied));
}

} // namespace kwx::gfx
