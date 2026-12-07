#include "Check.hpp"

#include "krakenwx/scene/Scene.hpp"
#include "krakenwx/wayland/server/Surface.hpp"
#include "krakenwx/wayland/server/SurfaceTree.hpp"

#include <drm_fourcc.h>
#include <wayland-client.h>

#include <sys/mman.h>
#include <unistd.h>

#include <atomic>
#include <cstring>
#include <functional>
#include <thread>

using namespace kwx;
using namespace kwx::wayland;

namespace {

// The client runs one step, then waits until the server checked it.
struct Steps {
  std::atomic<int> done{0};
  std::atomic<int> checked{0};
  std::atomic<bool> finished{false};
  void reached(int step) {
    done = step;
    while (checked < step)
      std::this_thread::yield();
  }
};

struct Client {
  wl_display *display = nullptr;
  wl_compositor *compositor = nullptr;
  wl_subcompositor *subcompositor = nullptr;
  wl_shm *shm = nullptr;
  // Destroyed before disconnecting.
  std::vector<void *> proxies;

  template <typename T> T *keep(T *proxy) {
    proxies.push_back(proxy);
    return proxy;
  }
  void disconnect() {
    for (void *proxy : proxies)
      wl_proxy_destroy(static_cast<wl_proxy *>(proxy));
    wl_display_disconnect(display);
  }

  wl_buffer *buffer(int width, int height, std::uint32_t argb) {
    const int stride = width * 4, size = stride * height;
    const int fd = memfd_create("kwx-test", MFD_CLOEXEC);
    KWX_CHECK(fd >= 0 && ftruncate(fd, size) == 0);
    auto *pixels = static_cast<std::uint32_t *>(
        mmap(nullptr, static_cast<std::size_t>(size), PROT_READ | PROT_WRITE,
             MAP_SHARED, fd, 0));
    for (int i = 0; i < width * height; ++i)
      pixels[i] = argb;
    munmap(pixels, static_cast<std::size_t>(size));
    wl_shm_pool *pool = wl_shm_create_pool(shm, fd, size);
    wl_buffer *buffer = wl_shm_pool_create_buffer(
        pool, 0, width, height, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    return keep(buffer);
  }
};

const wl_registry_listener kRegistry = {
    .global =
        [](void *data, wl_registry *registry, std::uint32_t name,
           const char *interface, std::uint32_t) {
          auto *client = static_cast<Client *>(data);
          if (std::strcmp(interface, wl_compositor_interface.name) == 0)
            client->compositor = client->keep(static_cast<wl_compositor *>(
                wl_registry_bind(registry, name, &wl_compositor_interface, 6)));
          else if (std::strcmp(interface, wl_subcompositor_interface.name) == 0)
            client->subcompositor =
                client->keep(static_cast<wl_subcompositor *>(wl_registry_bind(
                    registry, name, &wl_subcompositor_interface, 1)));
          else if (std::strcmp(interface, wl_shm_interface.name) == 0)
            client->shm = client->keep(static_cast<wl_shm *>(
                wl_registry_bind(registry, name, &wl_shm_interface, 1)));
        },
    .global_remove = [](void *, wl_registry *, std::uint32_t) {},
};

} // namespace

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

  Steps steps;
  bool frameDone = false, released = false, failed = false;
  std::uint32_t error = 0;
  std::thread clientThread([&] {
    Client client;
    client.display = wl_display_connect(socket.c_str());
    wl_registry *registry =
        client.keep(wl_display_get_registry(client.display));
    wl_registry_add_listener(registry, &kRegistry, &client);
    wl_display_roundtrip(client.display);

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
  while (!steps.finished) {
    KWX_CHECK(loop->dispatch(10));
    if (const int step = steps.done; step > steps.checked) {
      check(step);
      steps.checked = step;
    }
  }
  clientThread.join();
  KWX_CHECK(frameDone && released);
  KWX_CHECK(failed && error == EPROTO);
  tree.reset();
}
