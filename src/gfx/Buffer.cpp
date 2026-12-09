#include "krakenwx/gfx/Buffer.hpp"
#include "krakenwx/gfx/Format.hpp"

#include <linux/dma-buf.h>
#include <linux/sync_file.h>
#include <sys/ioctl.h>

#include <cstdio>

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

namespace {

UniqueFd mergeSyncFiles(UniqueFd a, UniqueFd b) {
  if (!a)
    return b;
  if (!b)
    return a;
  sync_merge_data merge{};
  std::snprintf(merge.name, sizeof merge.name, "kwx merge");
  merge.fd2 = b.get();
  if (ioctl(a.get(), SYNC_IOC_MERGE, &merge) != 0)
    return {};
  return UniqueFd(merge.fence);
}

} // namespace

UniqueFd Dmabuf::exportSyncFile(bool write) const {
  UniqueFd merged;
  for (int i = 0; i < planeCount; ++i) {
    dma_buf_export_sync_file request{};
    request.flags = write ? DMA_BUF_SYNC_WRITE : DMA_BUF_SYNC_READ;
    request.fd = -1;
    if (ioctl(planes[i].fd.get(), DMA_BUF_IOCTL_EXPORT_SYNC_FILE, &request) !=
        0)
      return {};
    merged = mergeSyncFiles(std::move(merged), UniqueFd(request.fd));
  }
  return merged;
}

bool Dmabuf::importSyncFile(int syncFile, bool write) const {
  for (int i = 0; i < planeCount; ++i) {
    dma_buf_import_sync_file request{};
    request.flags = write ? DMA_BUF_SYNC_WRITE : DMA_BUF_SYNC_READ;
    request.fd = syncFile;
    if (ioctl(planes[i].fd.get(), DMA_BUF_IOCTL_IMPORT_SYNC_FILE, &request) !=
        0)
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
