#pragma once

#include "krakenwx/core/Signal.hpp"
#include "krakenwx/core/UniqueFd.hpp"

#include <array>
#include <chrono>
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
    // Waits for `events` from now on instead.
    bool setEvents(std::uint32_t events);

  private:
    friend EventLoop;
    Source(EventLoop &loop, int fd, Handler handler);
    EventLoop &loop_;
    int fd_;
    Handler handler_;
  };

  // Runs its handler once each time it is armed and its time comes.
  class Timer {
  public:
    ~Timer();
    Timer(const Timer &) = delete;
    Timer &operator=(const Timer &) = delete;

    // At `time` on CLOCK_MONOTONIC (from its epoch); a time passed fires at
    // the next dispatch.
    void armAt(std::chrono::nanoseconds time);
    void armAfter(std::chrono::nanoseconds delay);
    void disarm();
    bool armed() const { return armed_; }

  private:
    friend EventLoop;
    Timer(EventLoop &loop, UniqueFd fd, std::function<void()> handler);

    UniqueFd fd_;
    std::function<void()> handler_;
    std::unique_ptr<Source> source_;
    bool armed_ = false;
  };

  static std::unique_ptr<EventLoop> create();
  ~EventLoop();
  EventLoop(const EventLoop &) = delete;
  EventLoop &operator=(const EventLoop &) = delete;

  // Calls `handler` with the events that occur on `fd`. `fd` must stay open
  // until the source is destroyed: epoll keeps the registration of a closed
  // fd while a duplicate of it lives, and would report it to a freed source.
  [[nodiscard]] std::unique_ptr<Source> watch(int fd, std::uint32_t events,
                                              Handler handler);
  // nullptr when the system has no timer to give.
  [[nodiscard]] std::unique_ptr<Timer> timer(std::function<void()> handler);
  // Readable when the loop has something to dispatch: for embedding it in
  // another loop.
  int fd() const { return epollFd_; }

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
