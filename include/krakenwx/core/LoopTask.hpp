#pragma once

#include "krakenwx/core/EventLoop.hpp"

#include <functional>
#include <memory>
#include <thread>

namespace kwx {

// Runs `work` on a thread of its own, then `done` on `loop` once it returns.
// `done` may destroy the task. Destroying it earlier waits for `work`, and
// `done` never runs.
class LoopTask {
public:
  LoopTask(EventLoop &loop, std::function<void()> work,
           std::function<void()> done);
  ~LoopTask();
  LoopTask(const LoopTask &) = delete;
  LoopTask &operator=(const LoopTask &) = delete;

  // False when the thread or its wake-up could not be set up.
  bool started() const { return thread_.joinable(); }

private:
  void release();

  std::function<void()> done_;
  std::thread thread_;
  int fd_ = -1;
  std::unique_ptr<EventLoop::Source> source_;
};

} // namespace kwx
