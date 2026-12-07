#include "Check.hpp"

#include "krakenwx/scene/Scene.hpp"
#include "krakenwx/wayland/server/Surface.hpp"
#include "krakenwx/wayland/server/SurfaceTree.hpp"

#include "WaylandClient.hpp"

#include <drm_fourcc.h>

using namespace kwx;
using namespace kwx::wayland;
using kwx::test::Client;

int main() {
  auto loop = EventLoop::create();
  auto display = Display::create(*loop);
  auto compositor =
      Compositor::create(*display, {DRM_FORMAT_ARGB8888, DRM_FORMAT_XRGB8888});
  KWX_CHECK(compositor);
  const auto socket = display->addSocket();

  scene::Scene scene;
  std::vector<Surface *> surfaces;
  std::unique_ptr<SurfaceTree> tree;
  auto added = compositor->newSurface.connect([&](Surface &surface) {
    surfaces.push_back(&surface);
    if (surfaces.size() == 1)
      tree = std::make_unique<SurfaceTree>(surface, scene.root());
  });

  test::Steps steps;
  bool frameDone = false, released = false, failed = false;
  std::uint32_t error = 0;
  std::thread clientThread([&] {
    Client client(socket);

    // 1: a parent with a buffer, a synchronized child committed alone.
    wl_surface *parent =
        client.keep(wl_compositor_create_surface(client.compositor));
    wl_surface *child =
        client.keep(wl_compositor_create_surface(client.compositor));
    wl_subsurface *subsurface = client.keep(
        wl_subcompositor_get_subsurface(client.subcompositor, child, parent));
    wl_subsurface_set_position(subsurface, 5, 6);
    wl_buffer *first = client.buffer(20, 10, 0xff0000ff);
    static const wl_buffer_listener kRelease = {
        .release = [](void *data, wl_buffer *) {
          *static_cast<bool *>(data) = true;
        }};
    wl_buffer_add_listener(first, &kRelease, &released);
    wl_surface_attach(parent, first, 0, 0);
    wl_surface_damage_buffer(parent, 0, 0, INT32_MAX, INT32_MAX);
    static const wl_callback_listener kDone = {
        .done = [](void *data, wl_callback *callback, std::uint32_t) {
          *static_cast<bool *>(data) = true;
          wl_callback_destroy(callback);
        }};
    wl_callback_add_listener(wl_surface_frame(parent), &kDone, &frameDone);
    wl_surface_commit(parent);
    wl_surface_attach(child, client.buffer(4, 4, 0xff00ff00), 0, 0);
    wl_surface_commit(child);
    wl_display_roundtrip(client.display);
    steps.reached(1);

    // 2: the parent's commit applies the child; a new parent buffer.
    wl_surface_attach(parent, client.buffer(40, 20, 0xffffffff), 0, 0);
    wl_surface_set_buffer_scale(parent, 2);
    wl_surface_commit(parent);
    wl_display_roundtrip(client.display);
    steps.reached(2);
    wl_display_roundtrip(client.display);

    // 3: below the parent, desynchronized, then unmapped on its own.
    wl_subsurface_place_below(subsurface, parent);
    wl_surface_commit(parent);
    wl_subsurface_set_desync(subsurface);
    wl_surface_attach(child, nullptr, 0, 0);
    wl_surface_commit(child);
    wl_display_roundtrip(client.display);
    steps.reached(3);

    // 4: a parent below its own child is refused.
    client.keep(
        wl_subcompositor_get_subsurface(client.subcompositor, parent, child));
    failed = wl_display_roundtrip(client.display) < 0;
    error = static_cast<std::uint32_t>(wl_display_get_error(client.display));
    client.disconnect();
    steps.finished = true;
  });

  auto check = [&](int step) {
    switch (step) {
    case 1: {
      KWX_CHECK(surfaces.size() == 2);
      Surface &parent = *surfaces[0], &child = *surfaces[1];
      KWX_CHECK(parent.width() == 20 && parent.height() == 10);
      KWX_CHECK(!child.hasBuffer());
      KWX_CHECK(child.subsurface() && child.subsurface()->synchronized());
      KWX_CHECK(parent.stack().size() == 2 && !child.subsurface()->mapped());
      KWX_CHECK(tree->node().buffer() == parent.buffer());
      parent.sendFrameDone(1);
      break;
    }
    case 2: {
      Surface &parent = *surfaces[0], &child = *surfaces[1];
      KWX_CHECK(parent.width() == 20 && parent.height() == 10);
      KWX_CHECK(parent.bufferDamage().empty());
      KWX_CHECK(child.hasBuffer() && child.width() == 4);
      KWX_CHECK(child.subsurface()->mapped());
      KWX_CHECK(child.subsurface()->x() == 5 && child.subsurface()->y() == 6);
      KWX_CHECK(parent.stack().size() == 2 && parent.stack()[0] == nullptr);
      const auto &nodes = tree->tree().children();
      KWX_CHECK(nodes.size() == 2 && nodes[0] == &tree->node());
      KWX_CHECK(nodes[1]->enabled() && nodes[1]->x() == 5);
      break;
    }
    case 3: {
      Surface &parent = *surfaces[0], &child = *surfaces[1];
      KWX_CHECK(parent.stack()[0] == child.subsurface());
      KWX_CHECK(!child.hasBuffer() && !child.subsurface()->synchronized());
      KWX_CHECK(tree->tree().children()[1] == &tree->node());
      break;
    }
    }
  };
  steps.serve(*loop, check);
  clientThread.join();
  KWX_CHECK(frameDone && released);
  KWX_CHECK(failed && error == EPROTO);
  tree.reset();
}
