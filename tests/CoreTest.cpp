#include "Check.hpp"

#include "krakenwx/anim/Spring.hpp"
#include "krakenwx/core/EventLoop.hpp"
#include "krakenwx/core/LoopTask.hpp"
#include "krakenwx/core/Signal.hpp"

#include <cmath>
#include <memory>
#include <optional>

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
  close(fds[0]);
  close(fds[1]);

  bool worked = false, done = false;
  std::optional<LoopTask> task;
  task.emplace(*loop, [&] { worked = true; }, [&] {
    done = true;
    task.reset();
  });
  KWX_CHECK(task->started());
  while (!done)
    KWX_CHECK(loop->dispatch(1000));
  KWX_CHECK(worked && !task);
}

static void springs() {
  for (const double damping : {0.5, 1.0, 2.0}) {
    Spring spring{.stiffness = 400.0, .dampingRatio = damping};
    double offset = 100.0, velocity = 0.0;
    for (int frame = 0; frame < 600 && !spring.settled(offset, velocity);
         ++frame)
      spring.step(offset, velocity, 1.0 / 144.0);
    KWX_CHECK(spring.settled(offset, velocity));

    // One long step lands where many short ones do.
    double a = 100.0, va = 0.0, b = 100.0, vb = 0.0;
    spring.step(a, va, 0.1);
    for (int i = 0; i < 10; ++i)
      spring.step(b, vb, 0.01);
    KWX_CHECK(std::abs(a - b) < 1e-9 && std::abs(va - vb) < 1e-9);
  }
}

int main() {
  signals();
  eventLoop();
  springs();
}
