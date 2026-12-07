#include "krakenwx/core/EventLoop.hpp"
#include "krakenwx/core/StallTrace.hpp"

#include <cerrno>
#include <utility>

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

bool EventLoop::dispatch(int timeoutMs) {
  beforeWait.emit();
  const int count =
      epoll_wait(epollFd_, ready_.data(), static_cast<int>(ready_.size()),
                 timeoutMs);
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
