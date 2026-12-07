#include "krakenwx/core/LoopTask.hpp"

#include <cstdint>
#include <utility>

#include <sys/eventfd.h>
#include <unistd.h>

namespace kwx {

LoopTask::LoopTask(EventLoop &loop, std::function<void()> work,
                   std::function<void()> done)
    : done_(std::move(done)) {
  fd_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
  if (fd_ >= 0)
    source_ = loop.watch(fd_, EventLoop::Readable, [this](std::uint32_t) {
      release();
      const auto done = std::move(done_);
      if (done)
        done();
    });
  if (!source_) {
    release();
    return;
  }
  thread_ = std::thread([this, work = std::move(work)] {
    work();
    const std::uint64_t one = 1;
    [[maybe_unused]] const auto written = write(fd_, &one, sizeof one);
  });
}

LoopTask::~LoopTask() { release(); }

void LoopTask::release() {
  if (thread_.joinable())
    thread_.join();
  source_.reset();
  if (fd_ >= 0)
    close(fd_);
  fd_ = -1;
}

} // namespace kwx
