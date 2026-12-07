#include "krakenwx/gfx/Swapchain.hpp"

namespace kwx::gfx {

Swapchain::Swapchain(Device &device, int width, int height,
                     std::uint32_t format, std::vector<std::uint64_t> modifiers,
                     std::uint32_t usage)
    : device_(device), width_(width), height_(height), format_(format),
      modifiers_(std::move(modifiers)), usage_(usage) {}

Swapchain::Image Swapchain::acquire() {
  Slot *chosen = nullptr;
  for (auto &slot : slots_) {
    if (slot.buffer && slot.buffer->locked())
      continue;
    // Prefer the most recently used free buffer: its age is smallest.
    if (!chosen || (slot.buffer && (!chosen->buffer ||
                                    slot.acquired > chosen->acquired)))
      chosen = &slot;
  }
  if (!chosen)
    return {};
  if (!chosen->buffer) {
    chosen->buffer =
        device_.allocate(width_, height_, format_, modifiers_, usage_);
    if (!chosen->buffer)
      return {};
    chosen->acquired = 0;
  }
  ++sequence_;
  const int age = chosen->acquired
                      ? static_cast<int>(sequence_ - chosen->acquired)
                      : 0;
  chosen->acquired = sequence_;
  return {BufferLock(chosen->buffer.get()), age};
}

} // namespace kwx::gfx
