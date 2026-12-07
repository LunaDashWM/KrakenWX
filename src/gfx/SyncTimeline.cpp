#include "krakenwx/gfx/SyncTimeline.hpp"

#include <sys/eventfd.h>
#include <unistd.h>
#include <xf86drm.h>

namespace kwx::gfx {

std::unique_ptr<SyncTimeline> SyncTimeline::create(int drmFd) {
  std::uint32_t handle = 0;
  if (drmSyncobjCreate(drmFd, 0, &handle) != 0)
    return nullptr;
  return std::unique_ptr<SyncTimeline>(new SyncTimeline(drmFd, handle));
}

std::unique_ptr<SyncTimeline> SyncTimeline::import(int drmFd,
                                                   UniqueFd syncobj) {
  std::uint32_t handle = 0;
  if (drmSyncobjFDToHandle(drmFd, syncobj.get(), &handle) != 0)
    return nullptr;
  return std::unique_ptr<SyncTimeline>(new SyncTimeline(drmFd, handle));
}

SyncTimeline::~SyncTimeline() { drmSyncobjDestroy(drmFd_, handle_); }

bool SyncTimeline::signal(std::uint64_t point) {
  return drmSyncobjTimelineSignal(drmFd_, &handle_, &point, 1) == 0;
}

bool SyncTimeline::signalled(std::uint64_t point) const {
  auto handle = handle_;
  return drmSyncobjTimelineWait(drmFd_, &handle, &point, 1, 0, 0, nullptr) ==
         0;
}

UniqueFd SyncTimeline::exportSyncFile(std::uint64_t point) const {
  std::uint32_t binary = 0;
  if (drmSyncobjCreate(drmFd_, 0, &binary) != 0)
    return {};
  int fd = -1;
  if (drmSyncobjTransfer(drmFd_, binary, 0, handle_, point, 0) == 0)
    drmSyncobjExportSyncFile(drmFd_, binary, &fd);
  drmSyncobjDestroy(drmFd_, binary);
  return UniqueFd(fd);
}

bool SyncTimeline::importSyncFile(std::uint64_t point, int syncFile) {
  std::uint32_t binary = 0;
  if (drmSyncobjCreate(drmFd_, 0, &binary) != 0)
    return false;
  const bool done =
      drmSyncobjImportSyncFile(drmFd_, binary, syncFile) == 0 &&
      drmSyncobjTransfer(drmFd_, handle_, point, binary, 0, 0) == 0;
  drmSyncobjDestroy(drmFd_, binary);
  return done;
}

std::unique_ptr<SyncTimeline::Waiter>
SyncTimeline::wait(EventLoop &loop, std::uint64_t point, bool materialized,
                   std::function<void()> ready) {
  std::unique_ptr<Waiter> waiter(new Waiter);
  waiter->event_ = UniqueFd(eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK));
  if (!waiter->event_)
    return nullptr;
  const std::uint32_t flags =
      materialized ? DRM_SYNCOBJ_WAIT_FLAGS_WAIT_AVAILABLE : 0;
  if (drmSyncobjEventfd(drmFd_, handle_, point, waiter->event_.get(), flags) !=
      0)
    return nullptr;
  waiter->source_ = loop.watch(
      waiter->event_.get(), EventLoop::Readable,
      [fd = waiter->event_.get(), ready = std::move(ready)](std::uint32_t) {
        std::uint64_t count;
        [[maybe_unused]] const auto drained = read(fd, &count, sizeof count);
        ready();
      });
  return waiter->source_ ? std::move(waiter) : nullptr;
}

} // namespace kwx::gfx
