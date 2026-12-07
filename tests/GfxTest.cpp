#include "Check.hpp"

#include "krakenwx/gfx/Device.hpp"
#include "krakenwx/gfx/Swapchain.hpp"
#include "krakenwx/gfx/SyncTimeline.hpp"

#include <drm_fourcc.h>

using namespace kwx;
using namespace kwx::gfx;

static void formats() {
  FormatSet a, b;
  a.add(DRM_FORMAT_XRGB8888, DRM_FORMAT_MOD_LINEAR);
  a.add(DRM_FORMAT_XRGB8888, 7);
  a.add(DRM_FORMAT_ARGB8888, DRM_FORMAT_MOD_LINEAR);
  a.add(DRM_FORMAT_XRGB8888, 7);
  b.add(DRM_FORMAT_XRGB8888, 7);
  b.add(DRM_FORMAT_ABGR8888, DRM_FORMAT_MOD_LINEAR);
  KWX_CHECK(a.find(DRM_FORMAT_XRGB8888)->modifiers.size() == 2);
  const auto both = a.intersect(b);
  KWX_CHECK(both.formats().size() == 1 &&
            both.contains(DRM_FORMAT_XRGB8888, 7) &&
            !both.contains(DRM_FORMAT_XRGB8888, DRM_FORMAT_MOD_LINEAR));
}

static void lifetimes() {
  int released = 0, destroyed = 0;
  std::shared_ptr<Buffer> owner = SolidBuffer::create({1, 0, 0, 1});
  auto onRelease = owner->released.connect([&] { ++released; });
  auto onDestroy = owner->destroying.connect([&] { ++destroyed; });
  {
    BufferLock lock(owner);
    BufferLock copy = lock;
    owner.reset();
    KWX_CHECK(destroyed == 0 && released == 0);
  }
  KWX_CHECK(released == 1 && destroyed == 1);
}

static void device(EventLoop &loop) {
  auto device = Device::openRenderNode();
  if (!device) {
    std::fprintf(stderr, "no render node, skipping device checks\n");
    return;
  }
  auto buffer = device->allocate(64, 32, DRM_FORMAT_XRGB8888, {}, Device::Render);
  KWX_CHECK(buffer && buffer->dmabuf());
  KWX_CHECK(buffer->dmabuf()->width == 64 && buffer->dmabuf()->planeCount >= 1);
  const std::uint64_t chosen = buffer->dmabuf()->modifier;
  auto explicitModifier = device->allocate(64, 32, DRM_FORMAT_XRGB8888,
                                           {&chosen, 1}, Device::Render);
  KWX_CHECK(explicitModifier &&
            explicitModifier->dmabuf()->modifier == chosen);
  Dmabuf copy;
  KWX_CHECK(buffer->dmabuf()->duplicate(copy));
  KWX_CHECK(DmabufBuffer::create(std::move(copy)));

  Swapchain swapchain(*device, 64, 32, DRM_FORMAT_XRGB8888, {}, Device::Render);
  auto first = swapchain.acquire();
  KWX_CHECK(first.buffer && first.age == 0);
  Buffer *firstBuffer = first.buffer.get();
  first.buffer.reset();
  auto again = swapchain.acquire();
  KWX_CHECK(again.buffer.get() == firstBuffer && again.age == 1);
  auto second = swapchain.acquire();
  KWX_CHECK(second.buffer && second.buffer.get() != firstBuffer);

  if (!device->timelines()) {
    std::fprintf(stderr, "no syncobj timelines, skipping\n");
    return;
  }
  auto timeline = SyncTimeline::create(device->fd());
  KWX_CHECK(timeline);
  bool ready = false;
  auto waiter = timeline->wait(loop, 2, false, [&] { ready = true; });
  KWX_CHECK(waiter);
  KWX_CHECK(!timeline->signalled(1));
  KWX_CHECK(timeline->signal(1));
  KWX_CHECK(timeline->signalled(1) && !timeline->signalled(2));
  auto file = timeline->exportSyncFile(1);
  KWX_CHECK(file);
  KWX_CHECK(timeline->importSyncFile(2, file.get()));
  while (!ready)
    KWX_CHECK(loop.dispatch(1000));
  KWX_CHECK(timeline->signalled(2));
}

int main() {
  auto loop = EventLoop::create();
  formats();
  lifetimes();
  device(*loop);
}
