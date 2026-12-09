#include "krakenwx/core/EventLoop.hpp"
#include "krakenwx/core/StallTrace.hpp"

#include <algorithm>
#include <cerrno>
#include <ctime>
#include <utility>

#include <sys/timerfd.h>
#include <unistd.h>

namespace kwx {

std::unique_ptr<EventLoop> EventLoop::create() {
  const int fd = epoll_create1(EPOLL_CLOEXEC);
  if (fd < 0)
    return nullptr;
  return std::unique_ptr<EventLoop>(new EventLoop(fd));
}

EventLoop::~EventLoop() { close(epollFd_); }

EventLoop::Source::Source(EventLoop &loop, int fd, Handler handler)
    : loop_(loop), fd_(fd), handler_(std::move(handler)) {}

EventLoop::Source::~Source() {
  epoll_ctl(loop_.epollFd_, EPOLL_CTL_DEL, fd_, nullptr);
  loop_.forget(this);
}

bool EventLoop::Source::setEvents(std::uint32_t events) {
  epoll_event event{};
  event.events = events;
  event.data.ptr = this;
  return epoll_ctl(loop_.epollFd_, EPOLL_CTL_MOD, fd_, &event) == 0;
}

void EventLoop::forget(Source *source) {
  for (int i = 0; i < readyCount_; ++i)
    if (ready_[i].data.ptr == source)
      ready_[i].data.ptr = nullptr;
}

std::unique_ptr<EventLoop::Source>
EventLoop::watch(int fd, std::uint32_t events, Handler handler) {
  std::unique_ptr<Source> source(new Source(*this, fd, std::move(handler)));
  epoll_event event{};
  event.events = events;
  event.data.ptr = source.get();
  if (epoll_ctl(epollFd_, EPOLL_CTL_ADD, fd, &event) < 0) {
    source->fd_ = -1;
    return nullptr;
  }
  return source;
}

std::unique_ptr<EventLoop::Timer>
EventLoop::timer(std::function<void()> handler) {
  UniqueFd fd(timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC));
  if (!fd)
    return nullptr;
  std::unique_ptr<Timer> timer(
      new Timer(*this, std::move(fd), std::move(handler)));
  if (!timer->source_)
    return nullptr;
  return timer;
}

EventLoop::Timer::Timer(EventLoop &loop, UniqueFd fd,
                        std::function<void()> handler)
    : fd_(std::move(fd)), handler_(std::move(handler)) {
  source_ = loop.watch(fd_.get(), Readable, [this](std::uint32_t) {
    std::uint64_t expirations = 0;
    if (read(fd_.get(), &expirations, sizeof expirations) < 0 || !armed_)
      return;
    armed_ = false;
    // Copied: the handler may destroy the timer.
    auto handler = handler_;
    handler();
  });
}

EventLoop::Timer::~Timer() = default;

void EventLoop::Timer::armAt(std::chrono::nanoseconds time) {
  // Zero would disarm.
  const auto ns = std::max<std::int64_t>(time.count(), 1);
  itimerspec spec{};
  spec.it_value.tv_sec = static_cast<time_t>(ns / 1'000'000'000);
  spec.it_value.tv_nsec = static_cast<long>(ns % 1'000'000'000);
  armed_ = timerfd_settime(fd_.get(), TFD_TIMER_ABSTIME, &spec, nullptr) == 0;
}

void EventLoop::Timer::armAfter(std::chrono::nanoseconds delay) {
  timespec now{};
  clock_gettime(CLOCK_MONOTONIC, &now);
  armAt(std::chrono::seconds(now.tv_sec) +
        std::chrono::nanoseconds(now.tv_nsec) +
        std::max(delay, std::chrono::nanoseconds(0)));
}

void EventLoop::Timer::disarm() {
  const itimerspec spec{};
  timerfd_settime(fd_.get(), 0, &spec, nullptr);
  armed_ = false;
}

bool EventLoop::dispatch(int timeoutMs) {
  beforeWait.emit();
  const int count = epoll_wait(epollFd_, ready_.data(),
                               static_cast<int>(ready_.size()), timeoutMs);
  if (count < 0)
    return errno == EINTR;
  readyCount_ = count;
  StallTrace::beginDispatch();
  for (int i = 0; i < count; ++i) {
    auto *source = static_cast<Source *>(ready_[i].data.ptr);
    if (!source)
      continue;
    // A handler may destroy its own source.
    auto handler = std::move(source->handler_);
    handler(ready_[i].events);
    if (ready_[i].data.ptr)
      source->handler_ = std::move(handler);
  }
  readyCount_ = 0;
  StallTrace::endDispatch("event loop");
  return true;
}

void EventLoop::run() {
  running_ = true;
  while (running_ && dispatch(-1)) {
  }
}

} // namespace kwx
