#include "Check.hpp"

#include "krakenwx/scene/Graphics.hpp"
#include "krakenwx/wayland/output/SceneOutput.hpp"
#include "krakenwx/wayland/platform/headless/Headless.hpp"

#include <drm_fourcc.h>

#include <chrono>

using namespace kwx;
using namespace kwx::wayland;

static void run(scene::Graphics::Api api) {
  auto loop = EventLoop::create();
  auto platform = headless::Platform::create(*loop);
  KWX_CHECK(platform);
  auto graphics = scene::Graphics::create(platform->device(), api);
  if (!graphics && api == scene::Graphics::Api::Vulkan)
    return; // No Vulkan here.
  KWX_CHECK(graphics && graphics->api() == api);
  // A buffer made with modifiers it renders into and samples it can sample.
  const gfx::FormatSet both =
      graphics->renderFormats().intersect(graphics->textureFormats());
  const auto *argb = both.find(DRM_FORMAT_ARGB8888);
  KWX_CHECK(argb);
  auto sample = platform->device().allocate(
      16, 16, DRM_FORMAT_ARGB8888, argb->modifiers, gfx::Device::Render);
  KWX_CHECK(sample && graphics->canSample(sample));
  Output *output = nullptr;
  auto added = platform->newOutput.connect([&](Output &o) { output = &o; });
  platform->addOutput({320, 200, 60000}, graphics->renderFormats());
  KWX_CHECK(platform->start() && output);

  scene::Scene scene;
  scene::RectNode rect(scene.root(), 100, 100, {1, 0, 0, 1});
  SceneOutput shown(*output, scene, *graphics, platform->device());
  int painted = 0, ticks = 0, presented = 0;
  auto onPainted = shown.painted.connect([&] { ++painted; });
  auto onTick = shown.beforePaint.connect([&](anim::Time) { ++ticks; });
  auto onPresented =
      output->presented.connect([&](const Presentation &) { ++presented; });
  auto run = [&](const auto &done) {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!done() && std::chrono::steady_clock::now() < deadline)
      loop->dispatch(10);
  };

  SceneOutput::Config config;
  config.mode = output->modes().front();
  config.x = 10;
  KWX_CHECK(shown.test(config) && shown.configure(config));
  KWX_CHECK(painted == 1 && ticks == 1 && output->enabled());
  KWX_CHECK(shown.sceneOutput().width() == 320 &&
            shown.sceneOutput().x() == 10);
  run([&] { return presented == 1; });
  KWX_CHECK(presented == 1);

  // A change on screen paints a frame; nothing changed paints none.
  rect.setColor({0, 1, 0, 1});
  run([&] { return painted == 2; });
  KWX_CHECK(painted == 2 && !shown.sceneOutput().needsFrame());

  // A buffer waiting for a frame callback gets a frame without painting.
  scene::BufferNode node(scene.root());
  node.setPosition(20, 20);
  node.setBuffer(gfx::MemoryBuffer::create(8, 8, DRM_FORMAT_ARGB8888));
  run([&] { return painted == 3; });
  int frames = 0;
  auto onFrame = node.frameDone.connect([&](scene::Output &) { ++frames; });
  node.requestFrame();
  run([&] { return frames == 1; });
  KWX_CHECK(frames == 1 && painted == 3);

  // A mode the output does not have is refused and nothing changes.
  SceneOutput::Config bad = config;
  bad.mode = {0, 0, 0};
  KWX_CHECK(!shown.configure(bad) && shown.config() == config);

  SceneOutput::Config off;
  off.enabled = false;
  KWX_CHECK(shown.configure(off) && !output->enabled());
}

int main() {
  run(scene::Graphics::Api::Gles);
  run(scene::Graphics::Api::Vulkan);
}
