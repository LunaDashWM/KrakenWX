#include "Check.hpp"

#include "krakenwx/gfx/Swapchain.hpp"
#include "krakenwx/render/gles/Renderer.hpp"
#include "krakenwx/wayland/platform/headless/Headless.hpp"

#include <drm_fourcc.h>

using namespace kwx;
using namespace kwx::wayland;

int main() {
  auto loop = EventLoop::create();
  auto platform = headless::Platform::create(*loop);
  if (!platform) {
    std::fprintf(stderr, "no render node, skipping\n");
    return 0;
  }
  auto renderer = render::gles::Renderer::create(platform->device());
  KWX_CHECK(renderer);

  Output *output = nullptr;
  auto added = platform->newOutput.connect([&](Output &o) { output = &o; });
  platform->addOutput({64, 32, 240000}, renderer->renderFormats());
  KWX_CHECK(!output);
  KWX_CHECK(platform->start() && output);
  KWX_CHECK(output->name() == "HEADLESS-1" && output->modes().size() == 1);

  OutputState enable;
  enable.setEnabled(true);
  enable.setMode(output->modes().front());
  enable.setFormat(DRM_FORMAT_ABGR8888);
  KWX_CHECK(output->commit(enable));
  KWX_CHECK(output->enabled() && output->mode().width == 64);

  const auto modifiers =
      output->scanoutModifiers(DRM_FORMAT_ABGR8888, renderer->renderFormats());
  KWX_CHECK(!modifiers.empty());
  gfx::Swapchain swapchain(platform->device(), 64, 32, DRM_FORMAT_ABGR8888,
                           modifiers,
                           gfx::Device::Render | gfx::Device::Scanout);

  // A frame rendered and committed is presented on the next vblank.
  int presented = 0, frames = 0;
  Presentation last;
  auto onPresent = output->presented.connect([&](const Presentation &p) {
    ++presented;
    last = p;
  });
  auto onFrame = output->frame.connect([&] { ++frames; });
  {
    auto image = swapchain.acquire();
    KWX_CHECK(image.buffer);
    auto pass = renderer->begin(image.buffer, Region(Rect(0, 0, 64, 32)));
    pass.clear({0, 0, 1, 1});
    UniqueFd fence = pass.submit();
    OutputState frame;
    frame.setBuffer(image.buffer, Region(Rect(0, 0, 64, 32)), std::move(fence));
    KWX_CHECK(output->commit(frame));
  }
  output->scheduleFrame();
  for (int i = 0; i < 100 && (presented == 0 || frames == 0); ++i)
    loop->dispatch(100);
  KWX_CHECK(presented == 1 && frames == 1);
  KWX_CHECK(last.vsync && last.refresh.count() > 4'000'000 &&
            last.refresh.count() < 4'200'000);
  const auto next = output->predictPresentation();
  KWX_CHECK(next > anim::Clock::now() - std::chrono::milliseconds(1));
  KWX_CHECK(next - last.when < std::chrono::milliseconds(10));

  // Wrong sizes are refused; tearing presents without waiting for vblank.
  {
    auto small = platform->device().allocate(8, 8, DRM_FORMAT_ABGR8888,
                                             modifiers, gfx::Device::Render);
    OutputState wrong;
    wrong.setBuffer(gfx::BufferLock(small), Region());
    KWX_CHECK(!output->test(wrong) && !output->commit(wrong));
  }
  {
    auto image = swapchain.acquire();
    OutputState tear;
    tear.setPresentMode(PresentMode::Tearing);
    tear.setBuffer(image.buffer, Region());
    KWX_CHECK(output->commit(tear));
  }
  for (int i = 0; i < 100 && presented < 2; ++i)
    loop->dispatch(100);
  KWX_CHECK(presented == 2 && !last.vsync);
  const auto predicted = output->predictPresentation();
  KWX_CHECK(predicted <= anim::Clock::now());
}
