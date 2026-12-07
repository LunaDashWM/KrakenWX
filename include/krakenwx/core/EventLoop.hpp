#pragma once

#include "krakenwx/core/Signal.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>

#include <sys/epoll.h>

namespace kwx {

// The single event loop of a session. Every fd the library or LunaDash waits
// on is a source here; the Wayland and X11 areas add their own fds.
class EventLoop {
public:
  enum Events : std::uint32_t {
    Readable = EPOLLIN,
    Writable = EPOLLOUT,
    Hangup = EPOLLHUP,
    Error = EPOLLERR,
  };
  using Handler = std::function<void(std::uint32_t events)>;

  // Stops watching its fd when destroyed, also from inside its own handler.
  class Source {
  public:
    ~Source();
    Source(const Source &) = delete;
    Source &operator=(const Source &) = delete;

  private:
    friend EventLoop;
    Source(EventLoop &loop, int fd, Handler handler);
    EventLoop &loop_;
    int fd_;
    Handler handler_;
  };

  static std::unique_ptr<EventLoop> create();
  ~EventLoop();
  EventLoop(const EventLoop &) = delete;
  EventLoop &operator=(const EventLoop &) = delete;

  [[nodiscard]] std::unique_ptr<Source> watch(int fd, std::uint32_t events,
                                              Handler handler);

  // Waits up to timeoutMs (-1: no limit) and runs the handlers of ready fds.
  bool dispatch(int timeoutMs);
  void run();
  void stop() { running_ = false; }

  Signal<> beforeWait;

private:
  explicit EventLoop(int epollFd) : epollFd_(epollFd) {}
  void forget(Source *source);

  int epollFd_;
  bool running_ = false;
  std::array<epoll_event, 64> ready_{};
  int readyCount_ = 0;
};

} // namespace kwx
