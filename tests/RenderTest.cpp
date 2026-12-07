#include "Check.hpp"

#include "krakenwx/gfx/Device.hpp"
#include "krakenwx/render/gles/Renderer.hpp"
#include "krakenwx/render/vulkan/Renderer.hpp"

#include <drm_fourcc.h>

#include <cmath>
#include <cstring>

using namespace kwx;
using namespace kwx::render;

namespace {

struct Rgba {
  int r, g, b, a;
};

Rgba pixel(gfx::MemoryBuffer &image, int x, int y) {
  const auto *p = image.data() + y * image.stride() + x * 4;
  return {p[0], p[1], p[2], p[3]};
}

bool near(Rgba got, Rgba want, int tolerance = 2) {
  return std::abs(got.r - want.r) <= tolerance &&
         std::abs(got.g - want.g) <= tolerance &&
         std::abs(got.b - want.b) <= tolerance &&
         std::abs(got.a - want.a) <= tolerance;
}

Quad quad(float x, float y, float width, float height) {
  return {
      Mat3::translate(x, y) * Mat3::scale(width, height), width, height, {}};
}

} // namespace

// The same checks for both renderers: they draw identical pixels.
template <typename Renderer> void run(gfx::Device &device) {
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

  // Solid and rounded rectangles, clipped to damage.
  {
    Region damage(Rect(0, 0, size, size));
    auto pass = renderer->begin(lock, damage);
    KWX_CHECK(pass);
    pass.clear({1, 0, 0, 1});
    RectDraw rect{quad(16, 16, 32, 32), {0, 1, 0, 1}};
    rect.quad.radii = {8, 8, 8, 8};
    pass.drawRect(rect);
    KWX_CHECK(pass.read(Rect(0, 0, size, size), *image));
    KWX_CHECK(pass.submit());
  }
  KWX_CHECK(near(pixel(*image, 4, 4), {255, 0, 0, 255}));
  KWX_CHECK(near(pixel(*image, 32, 32), {0, 255, 0, 255}));
  KWX_CHECK(near(pixel(*image, 16, 16), {255, 0, 0, 255})); // cut corner
  KWX_CHECK(near(pixel(*image, 30, 16), {0, 255, 0, 255})); // top edge

  // A pixel buffer as a texture, half transparent, inside partial damage.
  auto pixels = gfx::MemoryBuffer::create(2, 2, DRM_FORMAT_ABGR8888);
  std::memset(pixels->data(), 0, 2 * 2 * 4);
  for (int i = 0; i < 4; ++i)
    pixels->data()[i * 4 + 2] = pixels->data()[i * 4 + 3] = 255; // blue
  auto texture = renderer->texture(pixels);
  KWX_CHECK(texture && texture->width() == 2);
  KWX_CHECK(renderer->texture(pixels) == texture);
  {
    Region damage(Rect(0, 0, 8, size));
    auto pass = renderer->begin(lock, damage);
    TextureDraw draw;
    draw.quad = quad(0, 0, size, size);
    draw.opacity = 0.5;
    draw.filter = Filter::Nearest;
    pass.drawTexture(*texture, draw);
    KWX_CHECK(pass.read(Rect(0, 0, size, size), *image));
    pass.submit();
  }
  KWX_CHECK(near(pixel(*image, 4, 4), {128, 0, 128, 255}));
  KWX_CHECK(near(pixel(*image, 12, 4), {255, 0, 0, 255})); // outside damage

  // Linear FP16 composition encoded as sRGB.
  auto linear = renderer->createTexture(size, size, true);
  KWX_CHECK(linear);
  {
    auto pass = renderer->begin(*linear, Region(Rect(0, 0, size, size)));
    pass.clear({0.5f, 0.5f, 0.5f, 1});
    pass.submit();
  }
  {
    auto pass = renderer->begin(lock, Region(Rect(0, 0, size, size)));
    pass.encode(*linear, Encoding{});
    KWX_CHECK(pass.read(Rect(0, 0, size, size), *image));
    auto fence = pass.submit();
    KWX_CHECK(fence);
  }
  KWX_CHECK(near(pixel(*image, 10, 10), {188, 188, 188, 255}));

  // A perspective quad keeps its centre and stays inside its bounds.
  {
    auto pass = renderer->begin(lock, Region(Rect(0, 0, size, size)));
    pass.clear({0, 0, 0, 1});
    Mat3 tilt = quad(8, 8, 48, 48).transform;
    tilt.m[6] = 0.3f; // perspective along x
    pass.drawRect({{tilt, 48, 48, {}}, {1, 1, 1, 1}});
    KWX_CHECK(pass.read(Rect(0, 0, size, size), *image));
    pass.submit();
  }
  KWX_CHECK(near(pixel(*image, 9, 9), {255, 255, 255, 255}));
  KWX_CHECK(near(pixel(*image, 60, 60), {0, 0, 0, 255}));

  // Effects: compiled from the same source by both renderers.
  KWX_CHECK(!renderer->createEffect("vec4 effect() { return nonsense; }"));
  auto tint = renderer->createEffect(
      "vec4 effect() { return vec4(p.u[0].rgb, 1.0) * sampleImage(uv).a; }");
  KWX_CHECK(tint);
  {
    auto pass = renderer->begin(lock, Region(Rect(0, 0, size, size)));
    pass.clear({0, 0, 0, 1});
    EffectDraw draw;
    draw.quad = quad(0, 0, 32, 32);
    draw.uniforms[1] = 1; // green
    pass.drawEffect(*tint, texture.get(), nullptr, draw);
    draw.quad = quad(32, 32, 32, 32);
    draw.quad.radii = {16, 16, 16, 16};
    draw.opacity = 0.5f;
    pass.drawEffect(*tint, nullptr, nullptr, draw); // the blank input
    KWX_CHECK(pass.read(Rect(0, 0, size, size), *image));
    pass.submit();
  }
  KWX_CHECK(near(pixel(*image, 16, 16), {0, 255, 0, 255}));
  KWX_CHECK(near(pixel(*image, 33, 33), {0, 0, 0, 255})); // rounded off
  tint.reset();

  pixels.reset();
  texture.reset();
}

int main() {
  auto device = gfx::Device::openRenderNode();
  if (!device) {
    std::fprintf(stderr, "no render node, skipping\n");
    return 0;
  }
  run<gles::Renderer>(*device);
  run<vulkan::Renderer>(*device);
}
