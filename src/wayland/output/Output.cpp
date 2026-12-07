#include "krakenwx/wayland/output/Output.hpp"

namespace kwx::wayland {

void OutputState::setBuffer(gfx::BufferLock buffer, Region damage,
                            UniqueFd fence) {
  buffer_ = std::move(buffer);
  damage_ = std::move(damage);
  fence_ = std::move(fence);
  fields_ |= BufferField;
}

Output::~Output() = default;

bool Output::setCursor(std::shared_ptr<gfx::Buffer>, int, int) { return false; }

void Output::moveCursor(int, int) {}

void Output::applied(const OutputState &state) {
  if (state.has(OutputState::Enabled))
    current_.enabled = state.enabled();
  if (state.has(OutputState::ModeField)) {
    current_.mode = state.mode();
    refresh_ = state.mode().refresh > 0
                   ? std::chrono::nanoseconds(1'000'000'000'000LL /
                                              state.mode().refresh)
                   : std::chrono::nanoseconds(0);
  }
  if (state.has(OutputState::PresentModeField))
    current_.presentMode = state.presentMode();
  if (state.has(OutputState::FormatField))
    current_.format = state.format();
}

void Output::present(const Presentation &presentation) {
  if (presentation.presented)
    lastPresentation_ = presentation.when;
  if (presentation.refresh.count() > 0)
    refresh_ = presentation.refresh;
  presented.emit(presentation);
}

anim::Time Output::predictPresentation() const {
  const anim::Time now = anim::Clock::now();
  if (current_.presentMode == PresentMode::Tearing || refresh_.count() <= 0 ||
      lastPresentation_ == anim::Time{})
    return now;
  // The first refresh after now, on the output's vblank grid.
  const auto since = now - lastPresentation_;
  const auto periods = since / refresh_ + 1;
  return lastPresentation_ + periods * refresh_;
}

std::vector<std::uint64_t>
Output::scanoutModifiers(std::uint32_t format,
                         const gfx::FormatSet &renderable) const {
  std::vector<std::uint64_t> modifiers;
  const auto *scanout = formats_.find(format);
  const auto *render = renderable.find(format);
  if (!scanout || !render)
    return modifiers;
  for (const std::uint64_t modifier : scanout->modifiers)
    if (renderable.contains(format, modifier))
      modifiers.push_back(modifier);
  return modifiers;
}

} // namespace kwx::wayland
