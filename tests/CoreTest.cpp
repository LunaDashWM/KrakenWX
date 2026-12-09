#include "Check.hpp"

#include "krakenwx/core/EventLoop.hpp"
#include "krakenwx/core/LoopTask.hpp"
#include "krakenwx/core/Signal.hpp"

#include <cmath>
#include <memory>
#include <optional>

#include <poll.h>
#include <unistd.h>

using namespace kwx;

static void signals() {
  Signal<int> signal;
  int sum = 0;
  auto first = signal.connect([&](int value) { sum += value; });
  {
    auto second = signal.connect([&](int value) { sum += 10 * value; });
    signal.emit(1);
    KWX_CHECK(sum == 11);
  }
  signal.emit(1);
  KWX_CHECK(sum == 12);

  // A handler disconnects itself and the next one.
  Signal<> chain;
  int calls = 0;
  Signal<>::Connection a, b;
  a = chain.connect([&] {
    ++calls;
    a.disconnect();
    b.disconnect();
  });
  b = chain.connect([&] { ++calls; });
  chain.emit();
  chain.emit();
  KWX_CHECK(calls == 1 && !a.connected() && !b.connected());

  // A handler destroys the signal.
  auto owned = std::make_unique<Signal<>>();
  auto last = owned->connect([&] { owned.reset(); });
  owned->emit();
  KWX_CHECK(!owned && !last.connected());
}

static void eventLoop() {
  auto loop = EventLoop::create();
  KWX_CHECK(loop);
  int fds[2];
  KWX_CHECK(pipe(fds) == 0);
  int reads = 0;
  std::unique_ptr<EventLoop::Source> source;
  source = loop->watch(fds[0], EventLoop::Readable, [&](std::uint32_t events) {
    KWX_CHECK(events & EventLoop::Readable);
    char byte;
    KWX_CHECK(read(fds[0], &byte, 1) == 1);
    ++reads;
    source.reset();
  });
  KWX_CHECK(source);
  int waits = 0;
  auto hook = loop->beforeWait.connect([&] { ++waits; });
  KWX_CHECK(write(fds[1], "x", 1) == 1);
  KWX_CHECK(loop->dispatch(1000));
  KWX_CHECK(reads == 1 && !source && waits == 1);

  // A source waits for other events once told to.
  std::uint32_t seen = 0;
  source = loop->watch(fds[1], EventLoop::Readable,
                       [&](std::uint32_t events) { seen |= events; });
  KWX_CHECK(source);
  KWX_CHECK(loop->dispatch(0) && seen == 0);
  KWX_CHECK(source->setEvents(EventLoop::Writable));
  KWX_CHECK(loop->dispatch(1000) && (seen & EventLoop::Writable));
  source.reset();
  close(fds[0]);
  close(fds[1]);

  bool worked = false, done = false;
  std::optional<LoopTask> task;
  task.emplace(
      *loop, [&] { worked = true; },
      [&] {
        done = true;
        task.reset();
      });
  KWX_CHECK(task->started());
  while (!done)
    KWX_CHECK(loop->dispatch(1000));
  KWX_CHECK(worked && !task);
}

static void timers() {
  auto loop = EventLoop::create();
  int fired = 0;
  std::unique_ptr<EventLoop::Timer> timer;
  timer = loop->timer([&] { ++fired; });
  KWX_CHECK(timer && !timer->armed());
  timer->armAfter(std::chrono::milliseconds(5));
  KWX_CHECK(timer->armed());
  while (!fired)
    KWX_CHECK(loop->dispatch(1000));
  KWX_CHECK(fired == 1 && !timer->armed());
  // Once per arming; disarmed it stays quiet.
  timer->armAfter(std::chrono::milliseconds(1));
  timer->disarm();
  KWX_CHECK(loop->dispatch(20) && fired == 1);
  // A time already passed fires at once; the handler may destroy its timer.
  auto gone = loop->timer([&] { timer.reset(); });
  gone->armAt(std::chrono::nanoseconds(1));
  timer->armAt(std::chrono::nanoseconds(1));
  while (timer)
    KWX_CHECK(loop->dispatch(1000));
  // The loop's fd is readable while something waits.
  pollfd ready{loop->fd(), POLLIN, 0};
  gone->armAfter(std::chrono::milliseconds(1));
  KWX_CHECK(poll(&ready, 1, 1000) == 1);
}

int main() {
  signals();
  eventLoop();
  timers();
}
