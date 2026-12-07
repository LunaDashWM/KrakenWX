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
};

// CPU-visible pixels, valid until Buffer::endAccess().
struct Pixels {
  const void *data;
  std::uint32_t format;
  int stride;
};

// A buffer shared between a producer (a client, an allocator) and consumers
// (renderers, KMS). The producer owns it through a Buffer::Owner; consumers hold
// a BufferLock. `released` fires when the last lock goes; the buffer is
// destroyed once the producer dropped it and no lock remains.
class Buffer {
public:
  struct Drop {
    void operator()(Buffer *buffer) const { buffer->drop(); }
  };
  using Owner = std::unique_ptr<Buffer, Drop>;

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
  // Before the buffer goes: renderers drop textures made from it.
  Signal<> destroying;

protected:
  Buffer(int width, int height) : width_(width), height_(height) {}
  virtual ~Buffer();

private:
  friend class BufferLock;
  void drop();
  void lock() { ++locks_; }
  void unlock();
  void destroyIfDone();

  int width_;
  int height_;
  int locks_ = 0;
  bool dropped_ = false;
};

class BufferLock {
public:
  BufferLock() = default;
  explicit BufferLock(Buffer *buffer) : buffer_(buffer) {
    if (buffer_)
      buffer_->lock();
  }
  BufferLock(const BufferLock &other) : BufferLock(other.buffer_) {}
  BufferLock(BufferLock &&other) noexcept
      : buffer_(std::exchange(other.buffer_, nullptr)) {}
  BufferLock &operator=(BufferLock other) noexcept {
    std::swap(buffer_, other.buffer_);
    return *this;
  }
  ~BufferLock() {
    if (buffer_)
      buffer_->unlock();
  }

  Buffer *get() const { return buffer_; }
  Buffer *operator->() const { return buffer_; }
  explicit operator bool() const { return buffer_; }
  void reset() { BufferLock().swap(*this); }
  void swap(BufferLock &other) noexcept { std::swap(buffer_, other.buffer_); }

private:
  Buffer *buffer_ = nullptr;
};

class DmabufBuffer final : public Buffer {
public:
  static Owner create(Dmabuf attributes);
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
  static Owner create(int width, int height, std::uint32_t format);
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
  static Owner create(std::array<float, 4> premultiplied);
  std::optional<std::array<float, 4>> solidColor() const override {
    return color_;
  }

private:
  explicit SolidBuffer(std::array<float, 4> color) : Buffer(1, 1), color_(color) {}
  std::array<float, 4> color_;
};

} // namespace kwx::gfx
