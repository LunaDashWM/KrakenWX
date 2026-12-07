#pragma once

#include "krakenwx/gfx/Device.hpp"

#include <array>
#include <cstdint>
#include <vector>

namespace kwx::gfx {

// A small ring of render targets for one output or layer. A slot is free when
// nobody holds a lock on its buffer.
class Swapchain {
public:
  struct Image {
    BufferLock buffer;
    // Frames since this buffer was last acquired; 0 when its content is new.
    int age;
  };

  Swapchain(Device &device, int width, int height, std::uint32_t format,
            std::vector<std::uint64_t> modifiers, std::uint32_t usage);

  int width() const { return width_; }
  int height() const { return height_; }
  std::uint32_t format() const { return format_; }

  // Empty when every slot is in use or allocation fails.
  Image acquire();

private:
  struct Slot {
    std::shared_ptr<Buffer> buffer;
    std::uint64_t acquired = 0;
  };
  static constexpr int kSlots = 4;

  Device &device_;
  int width_;
  int height_;
  std::uint32_t format_;
  std::vector<std::uint64_t> modifiers_;
  std::uint32_t usage_;
  std::array<Slot, kSlots> slots_;
  std::uint64_t sequence_ = 0;
};

} // namespace kwx::gfx
