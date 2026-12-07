#include "krakenwx/anim/Animator.hpp"

#include <algorithm>

namespace kwx::anim {

void Animation::start() {
  if (!running())
    animator_.add(*this);
}

void Animation::stop() {
  if (running())
    animator_.remove(*this);
}

Time Animation::now() const { return animator_.now(); }

Animator::~Animator() {
  for (Animation *animation : animations_)
    if (animation)
      animation->index_ = Animation::kStopped;
}

Time Animator::now() const { return std::max(Clock::now(), last_); }

void Animator::add(Animation &animation) {
  animation.index_ = animations_.size();
  animations_.push_back(&animation);
  if (live_++ == 0)
    started.emit();
}

// Slots are cleared, not erased, so tick() may run while animations stop.
void Animator::remove(Animation &animation) {
  animations_[animation.index_] = nullptr;
  animation.index_ = Animation::kStopped;
  --live_;
}

void Animator::tick(Time time) {
  if (time <= last_)
    return;
  last_ = time;
  // Animations started by callbacks wait for the next tick. One that stops or
  // goes inside advance() has cleared its slot and is not touched again.
  const std::size_t count = animations_.size();
  for (std::size_t i = 0; i < count; ++i) {
    Animation *animation = animations_[i];
    if (animation && !animation->advance(time) && animations_[i] == animation)
      remove(*animation);
  }
  std::size_t kept = 0;
  for (Animation *animation : animations_)
    if (animation) {
      animation->index_ = kept;
      animations_[kept++] = animation;
    }
  animations_.resize(kept);
}

Timer::Timer(Animator &animator, std::chrono::nanoseconds delay,
             std::function<void()> callback)
    : Animation(animator), callback_(std::move(callback)) {
  deadline_ = now() + delay;
  start();
}

bool Timer::advance(Time time) {
  if (time < deadline_)
    return true;
  stop();
  callback_();
  return false;
}

} // namespace kwx::anim
