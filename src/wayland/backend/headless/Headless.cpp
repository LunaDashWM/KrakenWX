#include "krakenwx/wayland/backend/headless/Headless.hpp"

#include <sys/timerfd.h>

#include <ctime>
#include <string>

namespace kwx::wayland::headless {

// Refreshes on a timer aligned to its own vblank grid.
class Output final : public wayland::Output {
public:
  Output(EventLoop &loop, int number, const Mode &mode, gfx::FormatSet formats)
      : loop_(loop),
        timer_(timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC)) {
    name_ = "HEADLESS-" + std::to_string(number);
    description_ = "Headless output " + std::to_string(number);
    make_ = "KrakenWX";
    model_ = "Headless";
    modes_ = {mode};
    modes_.front().preferred = true;
    formats_ = std::move(formats);
    capabilities_.adaptiveSync = true;
    capabilities_.tearing = true;
    capabilities_.hdr = true;
    capabilities_.gamma = true;
    capabilities_.colorMatrix = true;
    timerSource_ = loop_.watch(timer_.get(), EventLoop::Readable,
                               [this](std::uint32_t) { tick(); });
  }

  ~Output() override { destroying.emit(); }

  bool test(const OutputState &state) override {
    const Mode &mode =
        state.has(OutputState::ModeField) ? state.mode() : this->mode();
    if (state.has(OutputState::ModeField) &&
        (mode.width <= 0 || mode.height <= 0))
      return false;
    if (state.has(OutputState::BufferField) && state.buffer() &&
        (state.buffer()->width() != mode.width ||
         state.buffer()->height() != mode.height))
      return false;
    const bool enabled =
        state.has(OutputState::Enabled) ? state.enabled() : this->enabled();
    return !(state.has(OutputState::BufferField) && state.buffer() && !enabled);
  }

  bool commit(const OutputState &state) override {
    if (!test(state))
      return false;
    applied(state);
    if (!state.has(OutputState::BufferField) || !state.buffer())
      return true;
    pending_ = state.buffer();
    tearing_ = presentMode() == PresentMode::Tearing;
    // Shown once rendering into it is done.
    fence_ = state.fence() ? state.fence().duplicate() : UniqueFd();
    if (fence_)
      fenceSource_ =
          loop_.watch(fence_.get(), EventLoop::Readable, [this](std::uint32_t) {
            fenceSource_.reset();
            fence_.reset();
            arm();
          });
    else
      arm();
    return true;
  }

  void scheduleFrame() override {
    frameRequested_ = true;
    if (!pending_)
      arm();
  }

private:
  std::chrono::nanoseconds period() const {
    const int refresh = mode().refresh > 0 ? mode().refresh : 60000;
    return std::chrono::nanoseconds(1'000'000'000'000LL / refresh);
  }

  // Wakes at the next vblank (at once when tearing).
  void arm() {
    const auto now = anim::Clock::now();
    auto at = now;
    if (!tearing_ || !pending_) {
      if (grid_ == anim::Time{})
        grid_ = now;
      at = grid_ + ((now - grid_) / period() + 1) * period();
    }
    const auto ns = at.time_since_epoch().count();
    itimerspec spec{};
    spec.it_value.tv_sec = static_cast<time_t>(ns / 1'000'000'000);
    spec.it_value.tv_nsec = static_cast<long>(ns % 1'000'000'000);
    if (spec.it_value.tv_sec == 0 && spec.it_value.tv_nsec == 0)
      spec.it_value.tv_nsec = 1;
    timerfd_settime(timer_.get(), TFD_TIMER_ABSTIME, &spec, nullptr);
  }

  void tick() {
    std::uint64_t expirations = 0;
    if (read(timer_.get(), &expirations, sizeof expirations) < 0)
      return;
    if (pending_ && !fenceSource_) {
      shown_ = std::move(pending_);
      pending_.reset();
      Presentation presentation;
      presentation.when = anim::Clock::now();
      presentation.sequence = ++sequence_;
      presentation.refresh = presentMode() == PresentMode::Vsync
                                 ? period()
                                 : std::chrono::nanoseconds(0);
      presentation.vsync = !tearing_;
      presentation.zeroCopy = true;
      present(presentation);
    }
    if (frameRequested_) {
      frameRequested_ = false;
      frame.emit();
    }
  }

  EventLoop &loop_;
  UniqueFd timer_;
  std::unique_ptr<EventLoop::Source> timerSource_;
  std::unique_ptr<EventLoop::Source> fenceSource_;
  UniqueFd fence_;
  gfx::BufferLock pending_;
  gfx::BufferLock shown_;
  anim::Time grid_{};
  std::uint64_t sequence_ = 0;
  bool tearing_ = false;
  bool frameRequested_ = false;
};

Backend::Backend(EventLoop &loop, std::unique_ptr<gfx::Device> device)
    : loop_(loop), device_(std::move(device)) {}

std::unique_ptr<Backend> Backend::create(EventLoop &loop) {
  auto device = gfx::Device::openRenderNode();
  if (!device)
    return nullptr;
  return std::unique_ptr<Backend>(new Backend(loop, std::move(device)));
}

Backend::~Backend() { outputs_.clear(); }

bool Backend::start() {
  started_ = true;
  for (auto &output : outputs_)
    newOutput.emit(*output);
  return true;
}

wayland::Output &Backend::addOutput(const Mode &mode, gfx::FormatSet formats) {
  outputs_.push_back(
      std::make_unique<Output>(loop_, next_++, mode, std::move(formats)));
  if (started_)
    newOutput.emit(*outputs_.back());
  return *outputs_.back();
}

} // namespace kwx::wayland::headless
