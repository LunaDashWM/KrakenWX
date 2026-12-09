#include "Check.hpp"

#include "krakenwx/gfx/Device.hpp"
#include "krakenwx/render/gles/Renderer.hpp"
#include "krakenwx/render/vulkan/Renderer.hpp"
#include "krakenwx/scene/Painter.hpp"

#include <drm_fourcc.h>

#include <cmath>
#include <cstring>
#include <numbers>

using namespace kwx;
using namespace kwx::scene;

namespace {

struct Rgba {
  int r, g, b, a;
};

bool near(Rgba got, Rgba want, int tolerance = 3) {
  return std::abs(got.r - want.r) <= tolerance &&
         std::abs(got.g - want.g) <= tolerance &&
         std::abs(got.b - want.b) <= tolerance &&
         std::abs(got.a - want.a) <= tolerance;
}

std::shared_ptr<gfx::MemoryBuffer> solid(int size, Rgba color) {
  auto buffer = gfx::MemoryBuffer::create(size, size, DRM_FORMAT_ABGR8888);
  for (int i = 0; i < size * size; ++i) {
    auto *p = buffer->data() + i * 4;
    p[0] = static_cast<std::uint8_t>(color.r);
    p[1] = static_cast<std::uint8_t>(color.g);
    p[2] = static_cast<std::uint8_t>(color.b);
    p[3] = static_cast<std::uint8_t>(color.a);
  }
  return buffer;
}

void logic() {
  Scene scene;
  Output output(scene);
  output.setSize(200, 200);
  int frames = 0;
  auto needed = output.frameNeeded.connect([&] { ++frames; });
  output.painted();

  // Damage follows transforms.
  RectNode rect(scene.root(), 10, 10, {1, 1, 1, 1});
  KWX_CHECK(frames == 1);
  output.painted();
  rect.setPosition(10, 10);
  KWX_CHECK(output.damage().bounds() == Rect(0, 0, 20, 20));
  output.painted();
  rect.setTransform(Mat4::scale(2, 2));
  KWX_CHECK(output.damage().bounds() == Rect(10, 10, 20, 20));
  output.painted();
  KWX_CHECK(output.repaint(1).empty());
  KWX_CHECK(output.repaint(2).bounds() == Rect(10, 10, 20, 20));
  KWX_CHECK(output.repaint(0).bounds() == Rect(0, 0, 200, 200));

  // Clips limit damage; disabled subtrees damage nothing.
  Tree window(scene.root());
  window.setPosition(100, 100);
  window.setClip(render::Box{0, 0, 20, 20});
  output.painted();
  RectNode inside(window, 50, 50, {0, 0, 1, 1});
  KWX_CHECK(output.damage().bounds() == Rect(100, 100, 20, 20));
  output.painted();
  window.setEnabled(false);
  output.painted();
  inside.setColor({1, 0, 0, 1});
  KWX_CHECK(output.damage().empty());
  window.setEnabled(true);

  // Hit-testing through a rotation about the centre.
  RectNode turned(scene.root(), 20, 10, {1, 1, 1, 1});
  turned.setPosition(140, 140);
  turned.setTransform(Mat4::rotateZ(std::numbers::pi_v<float> / 2), 10, 5);
  auto hit = scene.nodeAt(150, 152);
  KWX_CHECK(hit && hit->node == &turned);
  KWX_CHECK(!scene.nodeAt(158, 145) || scene.nodeAt(158, 145)->node != &turned);
  KWX_CHECK(scene.nodeAt(110, 110)->node == &inside);
  KWX_CHECK(!scene.nodeAt(125, 125)); // clipped away
  window.setInput(false);
  KWX_CHECK(!scene.nodeAt(110, 110));
  window.setInput(true);
  turned.setInput(false);
  KWX_CHECK(!scene.nodeAt(150, 152));

  // Order.
  KWX_CHECK(scene.root().children().back() == &turned);
  rect.raiseToTop();
  KWX_CHECK(scene.root().children().back() == &rect);
  rect.placeBelow(window);
  KWX_CHECK(scene.root().children()[0] == &rect);

  // A snapshot keeps the buffer locked after the node lets go.
  auto pixels = solid(4, {0, 0, 0, 255});
  int released = 0;
  auto release = pixels->released.connect([&] { ++released; });
  BufferNode surface(window);
  surface.setBuffer(pixels);
  {
    Snapshot snapshot(window, scene.root());
    surface.setBuffer(nullptr);
    KWX_CHECK(released == 0);
    KWX_CHECK(snapshot.tree().children().size() == 2);
  }
  KWX_CHECK(released == 1);

  // Trees outliving nothing: children detach when their tree goes.
  auto group = std::make_unique<Tree>(scene.root());
  RectNode orphan(*group, 5, 5, {1, 1, 1, 1});
  group.reset();
  KWX_CHECK(!orphan.parent() && !orphan.scene());
  orphan.reparent(scene.root());
  KWX_CHECK(orphan.scene() == &scene);
}

template <typename Renderer> void paint(gfx::Device &device) {
  auto renderer = Renderer::create(device);
  KWX_CHECK(renderer);
  const auto *formats = renderer->renderFormats().find(DRM_FORMAT_ABGR8888);
  KWX_CHECK(formats);
  constexpr int size = 64;
  auto target = device.allocate(size, size, DRM_FORMAT_ABGR8888,
                                formats->modifiers, gfx::Device::Render);
  KWX_CHECK(target);
  gfx::BufferLock lock(target);
  auto image = gfx::MemoryBuffer::create(size, size, DRM_FORMAT_ABGR8888);
  const auto read = [&] {
    auto pass = renderer->begin(lock, Region());
    KWX_CHECK(pass.read(Rect(0, 0, size, size), *image));
    pass.submit();
  };
  const auto pixel = [&](int x, int y) {
    const auto *p = image->data() + y * image->stride() + x * 4;
    return Rgba{p[0], p[1], p[2], p[3]};
  };

  Scene scene;
  Output output(scene);
  output.setSize(size, size);
  Painter painter(*renderer);

  RectNode background(scene.root(), size, size, {1, 0, 0, 1});
  // A window with rounded corners: drawn through a layer.
  Tree window(scene.root());
  window.setPosition(16, 16);
  window.setClip(render::Box{0, 0, 32, 32});
  window.setCorners({8, 8, 8, 8});
  RectNode content(window, 40, 40, {0, 1, 0, 1});
  BufferNode surface(window);
  surface.setBuffer(solid(2, {0, 0, 255, 255}));
  surface.setSize(8, 8);
  surface.setPosition(24, 24);
  // Group opacity: overlapping children fade as one.
  Tree faded(scene.root());
  faded.setPosition(0, 48);
  faded.setOpacity(0.5f);
  RectNode left(faded, 16, 16, {1, 1, 1, 1});
  RectNode right(faded, 16, 16, {1, 1, 1, 1});
  right.setPosition(8, 0);

  KWX_CHECK(painter.paint(output, lock, 0));
  read();
  KWX_CHECK(near(pixel(32, 32), {0, 255, 0, 255}));
  KWX_CHECK(near(pixel(17, 17), {255, 0, 0, 255}));     // rounded off
  KWX_CHECK(near(pixel(44, 44), {0, 0, 255, 255}));     // the surface
  KWX_CHECK(near(pixel(50, 50), {255, 0, 0, 255}));     // clipped off
  KWX_CHECK(near(pixel(10, 52), {255, 128, 128, 255})); // overlap, once
  KWX_CHECK(near(pixel(20, 52), {255, 128, 128, 255}));
  KWX_CHECK(!output.needsFrame());

  // A thumbnail of the window at half size.
  auto thumbnail = gfx::MemoryBuffer::create(16, 16, DRM_FORMAT_ABGR8888);
  KWX_CHECK(painter.capture(window, *thumbnail));
  const auto *green = thumbnail->data() + 8 * thumbnail->stride() + 8 * 4;
  const auto *blue = thumbnail->data() + 13 * thumbnail->stride() + 13 * 4;
  KWX_CHECK(near({green[0], green[1], green[2], green[3]}, {0, 255, 0, 255}));
  KWX_CHECK(near({blue[0], blue[1], blue[2], blue[3]}, {0, 0, 255, 255}));

  // A screenshot into memory, the output's damage left alone.
  auto screenshot = gfx::MemoryBuffer::create(size, size, DRM_FORMAT_ABGR8888);
  KWX_CHECK(painter.read(output, *screenshot));
  const auto *shot = screenshot->data() + 44 * screenshot->stride() + 44 * 4;
  KWX_CHECK(near({shot[0], shot[1], shot[2], shot[3]}, {0, 0, 255, 255}));
  KWX_CHECK(!output.needsFrame());

  // Only what changed is repainted into the same buffer.
  surface.setPosition(4, 4);
  KWX_CHECK(output.damage().bounds() == Rect(20, 20, 28, 28));
  KWX_CHECK(painter.paint(output, lock, 1));
  read();
  KWX_CHECK(near(pixel(24, 24), {0, 0, 255, 255}));
  KWX_CHECK(near(pixel(44, 44), {0, 255, 0, 255}));
  KWX_CHECK(near(pixel(10, 52), {255, 128, 128, 255}));

  // Pixel buffers re-upload their damage when committed again.
  auto pixels = solid(2, {0, 0, 255, 255});
  surface.setBuffer(pixels);
  KWX_CHECK(painter.paint(output, lock, 1));
  pixels->data()[0] = 255;
  pixels->data()[2] = 0;
  Region changed(Rect(0, 0, 1, 1));
  surface.setBuffer(pixels, &changed);
  KWX_CHECK(output.damage().bounds() == Rect(20, 20, 4, 4));
  KWX_CHECK(painter.paint(output, lock, 1));
  read();
  KWX_CHECK(near(pixel(21, 21), {255, 0, 0, 255}));
  KWX_CHECK(near(pixel(26, 26), {0, 0, 255, 255}));

  // Linear composition encodes back to the same opaque colours.
  output.setEncoding(render::Encoding{});
  KWX_CHECK(painter.paint(output, lock, 0));
  read();
  KWX_CHECK(near(pixel(32, 32), {0, 255, 0, 255}));
  KWX_CHECK(near(pixel(2, 2), {255, 0, 0, 255}));
  output.setEncoding(std::nullopt);

  // A full-screen opaque dmabuf on top is scanned out directly.
  auto frame = device.allocate(size, size, DRM_FORMAT_ABGR8888,
                               formats->modifiers, gfx::Device::Render);
  KWX_CHECK(frame);
  BufferNode fullscreen(scene.root());
  fullscreen.setBuffer(frame);
  KWX_CHECK(!output.scanoutCandidate()); // may be translucent
  fullscreen.setOpaqueRegion(Region(Rect(0, 0, size, size)));
  KWX_CHECK(output.scanoutCandidate() == frame);
  fullscreen.setCorners({4, 4, 4, 4});
  KWX_CHECK(!output.scanoutCandidate());
  fullscreen.setCorners({});
  RectNode overlay(scene.root(), 4, 4, {1, 1, 1, 1});
  KWX_CHECK(!output.scanoutCandidate());
}

template <typename Renderer> void effects(gfx::Device &device) {
  auto renderer = Renderer::create(device);
  KWX_CHECK(renderer);
  const auto *formats = renderer->renderFormats().find(DRM_FORMAT_ABGR8888);
  constexpr int size = 64;
  auto target = device.allocate(size, size, DRM_FORMAT_ABGR8888,
                                formats->modifiers, gfx::Device::Render);
  KWX_CHECK(target);
  gfx::BufferLock lock(target);
  auto image = gfx::MemoryBuffer::create(size, size, DRM_FORMAT_ABGR8888);
  Scene scene;
  Output output(scene);
  output.setSize(size, size);
  Painter painter(*renderer);
  const auto frame = [&] {
    KWX_CHECK(painter.paint(output, lock, 0));
    auto pass = renderer->begin(lock, Region());
    KWX_CHECK(pass.read(Rect(0, 0, size, size), *image));
    pass.submit();
  };
  const auto pixel = [&](int x, int y) {
    const auto *p = image->data() + y * image->stride() + x * 4;
    return Rgba{p[0], p[1], p[2], p[3]};
  };

  // A shadow fades out around its caster.
  {
    RectNode caster(scene.root(), 16, 16, {1, 1, 1, 1});
    caster.setPosition(24, 24);
    Effects effects;
    effects.shadow = Shadow{{1, 1, 1, 1}, 8, 0, 0, 0, false};
    caster.setEffects(effects);
    frame();
    const Rgba near = pixel(22, 32);
    KWX_CHECK(near.r > 40 && near.r < 200);
    KWX_CHECK(pixel(22, 32).r > pixel(18, 32).r);
    KWX_CHECK(pixel(2, 2).r < 3);
    KWX_CHECK(pixel(32, 32).r == 255);
  }
  // A border inside a node's edge.
  {
    RectNode framed(scene.root(), 20, 20, {0, 0, 1, 1});
    framed.setPosition(20, 20);
    Effects effects;
    effects.border = Border{2, {0, 1, 0, 1}, std::nullopt, 0};
    framed.setEffects(effects);
    frame();
    KWX_CHECK(::near(pixel(20, 30), {0, 255, 0, 255}));
    KWX_CHECK(::near(pixel(30, 30), {0, 0, 255, 255}));
  }
  // Colour transforms on a surface, one effect and two chained.
  auto red = solid(4, {255, 0, 0, 255});
  auto swap = std::make_shared<EffectSource>(
      "vec4 effect() { return sampleImage(uv).bgra; }");
  {
    BufferNode surface(scene.root());
    surface.setBuffer(red);
    surface.setSize(16, 16);
    Effects effects;
    effects.color = render::ColorMatrix::invert();
    surface.setEffects(effects);
    frame();
    KWX_CHECK(::near(pixel(8, 8), {0, 255, 255, 255}));
    effects.shader = Shader{swap, {}};
    surface.setEffects(effects);
    frame();
    KWX_CHECK(::near(pixel(8, 8), {255, 255, 0, 255}));
    // Dissolved away, then whole again.
    effects = {};
    effects.dissolve = Dissolve{1, 0.05f, 2, 0, {1, 1, 1, 1}};
    surface.setEffects(effects);
    frame();
    KWX_CHECK(::near(pixel(8, 8), {0, 0, 0, 255}));
    effects.dissolve->progress = 0;
    surface.setEffects(effects);
    frame();
    KWX_CHECK(::near(pixel(8, 8), {255, 0, 0, 255}));
    // A mesh moved right by 8 draws the surface there.
    effects = {};
    effects.mesh = Mesh::grid(2, 2, 16, 16);
    for (auto &point : effects.mesh->points)
      point[0] += 8;
    surface.setEffects(effects);
    frame();
    KWX_CHECK(::near(pixel(4, 8), {0, 0, 0, 255}));
    KWX_CHECK(::near(pixel(20, 8), {255, 0, 0, 255}));
  }
  // A tree's whole content inverted through its layer.
  {
    Tree group(scene.root());
    RectNode a(group, 8, 8, {1, 0, 0, 1});
    RectNode b(group, 8, 8, {0, 1, 0, 1});
    b.setPosition(8, 0);
    Effects effects;
    effects.color = render::ColorMatrix::invert();
    group.setEffects(effects);
    frame();
    KWX_CHECK(::near(pixel(4, 4), {0, 255, 255, 255}));
    KWX_CHECK(::near(pixel(12, 4), {255, 0, 255, 255}));
  }
  // Frosted glass blurs the edge between white and black behind it.
  {
    RectNode white(scene.root(), 32, 64, {1, 1, 1, 1});
    RectNode glass(scene.root(), 24, 24, {0, 0, 0, 0});
    glass.setPosition(20, 20);
    Effects effects;
    effects.backdrop = Blur{3, 2, 1, 0, 1, {}};
    glass.setEffects(effects);
    frame();
    KWX_CHECK(pixel(31, 32).r > 40 && pixel(31, 32).r < 230);
    KWX_CHECK(pixel(32, 32).r > 20 && pixel(32, 32).r < 215);
    KWX_CHECK(pixel(10, 32).r == 255 && pixel(54, 32).r == 0);
    // Unchanged behind: the blur is reused.
    glass.setPosition(20, 20);
    KWX_CHECK(painter.paint(output, lock, 1));
  }
}

// Buffer nodes learn which outputs' frames show them.
void presence() {
  Scene scene;
  auto left = std::make_unique<Output>(scene);
  left->setSize(100, 100);
  Output right(scene);
  right.setPosition(100, 0);
  right.setSize(100, 100);
  right.setScale(2);
  BufferNode node(scene.root());
  node.setBuffer(solid(20, {255, 0, 0, 255}));
  node.setPosition(90, 10);
  std::vector<std::pair<const Output *, bool>> events;
  auto onEnter = node.outputEnter.connect(
      [&](Output &output) { events.emplace_back(&output, true); });
  auto onLeave = node.outputLeave.connect(
      [&](Output &output) { events.emplace_back(&output, false); });
  left->sendFrameDone();
  right.sendFrameDone();
  KWX_CHECK(node.outputs().size() == 2 && events.size() == 2);
  // Moved off the left output: it leaves with that output's next frame.
  node.setPosition(120, 10);
  right.sendFrameDone();
  KWX_CHECK(events.size() == 2);
  left->sendFrameDone();
  KWX_CHECK(events.size() == 3 && events.back().first == left.get() &&
            !events.back().second);
  KWX_CHECK(node.outputs() == std::vector<Output *>{&right});
  // Hidden, then the output goes.
  node.setPosition(10, 10);
  left->sendFrameDone();
  KWX_CHECK(node.outputs().size() == 2);
  left.reset();
  KWX_CHECK(node.outputs() == std::vector<Output *>{&right} &&
            !events.back().second);
  {
    BufferNode gone(scene.root());
    gone.setBuffer(solid(4, {0, 0, 0, 255}));
    gone.setPosition(110, 0);
    right.sendFrameDone();
  }
  // A node destroyed is forgotten.
  right.sendFrameDone();
}

} // namespace

int main() {
  logic();
  presence();
  auto device = gfx::Device::openRenderNode();
  if (!device) {
    std::fprintf(stderr, "no render node, skipping\n");
    return 0;
  }
  paint<render::gles::Renderer>(*device);
  paint<render::vulkan::Renderer>(*device);
  effects<render::gles::Renderer>(*device);
  effects<render::vulkan::Renderer>(*device);
}
