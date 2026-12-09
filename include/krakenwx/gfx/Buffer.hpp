#pragma once

#include "krakenwx/core/Signal.hpp"
#include "krakenwx/core/UniqueFd.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>

namespace kwx::gfx {

struct Dmabuf {
  struct Plane {
    UniqueFd fd;
    std::uint32_t offset = 0;
    std::uint32_t stride = 0;
  };
  int width = 0;
  int height = 0;
  std::uint32_t format = 0;
  std::uint64_t modifier = 0;
  int planeCount = 0;
  std::array<Plane, 4> planes;

  // False when an fd could not be duplicated.
  bool duplicate(Dmabuf &copy) const;

  // Implicit synchronization, for users that track fences themselves
  // (Vulkan): the fences a reader (`write` false) or a writer (`write` true)
  // must wait for, merged into one sync file.
  UniqueFd exportSyncFile(bool write) const;
  // Adds `syncFile` to the buffer as a read or write fence.
  bool importSyncFile(int syncFile, bool write) const;
};

// CPU-visible pixels, valid until Buffer::endAccess(). Writable: screen
// capture fills client buffers through it.
struct Pixels {
  void *data;
  std::uint32_t format;
  int stride;
};

// A buffer shared between a producer (a client, an allocator) and consumers
// (renderers, KMS). Everyone keeps it alive through a shared_ptr; consumers
// using its content also hold a BufferLock, and `released` fires when the last
// lock goes so the producer may reuse or release it.
class Buffer {
public:
  virtual ~Buffer();
  Buffer(const Buffer &) = delete;
  Buffer &operator=(const Buffer &) = delete;

  int width() const { return width_; }
  int height() const { return height_; }
  bool locked() const { return locks_ > 0; }

  virtual const Dmabuf *dmabuf() const { return nullptr; }
  virtual std::optional<Pixels> beginAccess() { return std::nullopt; }
  virtual void endAccess() {}
  // A buffer of one colour (premultiplied RGBA, 0..1), drawn as a solid rect.
  virtual std::optional<std::array<float, 4>> solidColor() const {
    return std::nullopt;
  }

  Signal<> released;
  // When the buffer goes: renderers drop textures made from it.
  Signal<> destroying;

protected:
  Buffer(int width, int height) : width_(width), height_(height) {}

private:
  friend class BufferLock;
  void unlock();

  int width_;
  int height_;
  int locks_ = 0;
};

class BufferLock {
public:
  BufferLock() = default;
  explicit BufferLock(std::shared_ptr<Buffer> buffer)
      : buffer_(std::move(buffer)) {
    if (buffer_)
      ++buffer_->locks_;
  }
  BufferLock(const BufferLock &other) : BufferLock(other.buffer_) {}
  BufferLock(BufferLock &&other) noexcept = default;
  BufferLock &operator=(BufferLock other) noexcept {
    swap(other);
    return *this;
  }
  ~BufferLock() {
    if (buffer_)
      buffer_->unlock();
  }

  Buffer *get() const { return buffer_.get(); }
  Buffer *operator->() const { return buffer_.get(); }
  const std::shared_ptr<Buffer> &shared() const { return buffer_; }
  explicit operator bool() const { return buffer_ != nullptr; }
  void reset() { BufferLock().swap(*this); }
  void swap(BufferLock &other) noexcept { buffer_.swap(other.buffer_); }

private:
  std::shared_ptr<Buffer> buffer_;
};

class DmabufBuffer final : public Buffer {
public:
  static std::shared_ptr<DmabufBuffer> create(Dmabuf attributes);
  const Dmabuf *dmabuf() const override { return &attributes_; }

private:
  explicit DmabufBuffer(Dmabuf attributes)
      : Buffer(attributes.width, attributes.height),
        attributes_(std::move(attributes)) {}
  Dmabuf attributes_;
};

// Pixels in memory the buffer owns; for tests, cursors and readback.
class MemoryBuffer final : public Buffer {
public:
  static std::shared_ptr<MemoryBuffer> create(int width, int height,
                                              std::uint32_t format);
  std::optional<Pixels> beginAccess() override;
  std::uint8_t *data() { return data_.get(); }
  int stride() const { return stride_; }

private:
  MemoryBuffer(int width, int height, std::uint32_t format, int stride)
      : Buffer(width, height), format_(format), stride_(stride),
        data_(new std::uint8_t[static_cast<std::size_t>(stride) * height]{}) {}
  std::uint32_t format_;
  int stride_;
  std::unique_ptr<std::uint8_t[]> data_;
};

class SolidBuffer final : public Buffer {
public:
  static std::shared_ptr<SolidBuffer>
  create(std::array<float, 4> premultiplied);
  std::optional<std::array<float, 4>> solidColor() const override {
    return color_;
  }

private:
  explicit SolidBuffer(std::array<float, 4> color)
      : Buffer(1, 1), color_(color) {}
  std::array<float, 4> color_;
};

} // namespace kwx::gfx
