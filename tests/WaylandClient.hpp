#pragma once

// A test client on its own thread, stepping in lockstep with the server.
#include "Check.hpp"

#include "krakenwx/core/EventLoop.hpp"

#include "xdg-shell-client-protocol.h"

#include <wayland-client.h>

#include <sys/mman.h>
#include <unistd.h>

#include <atomic>
#include <cstring>
#include <functional>
#include <thread>
#include <vector>

namespace kwx::test {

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

  // Dispatches the server, running `check` for each step the client reached.
  void serve(EventLoop &loop, const std::function<void(int)> &check) {
    while (!finished) {
      KWX_CHECK(loop.dispatch(10));
      if (const int step = done; step > checked) {
        check(step);
        checked = step;
      }
    }
  }
};

struct Client {
  wl_display *display = nullptr;
  wl_compositor *compositor = nullptr;
  wl_subcompositor *subcompositor = nullptr;
  wl_shm *shm = nullptr;
  xdg_wm_base *wmBase = nullptr;
  // Destroyed before disconnecting.
  std::vector<void *> proxies;

  explicit Client(const std::string &socket) {
    display = wl_display_connect(socket.c_str());
    KWX_CHECK(display);
    static const wl_registry_listener kRegistry = {
        .global =
            [](void *data, wl_registry *registry, std::uint32_t name,
               const char *interface, std::uint32_t version) {
              auto *self = static_cast<Client *>(data);
              auto bind = [&](auto *&to, const wl_interface &type,
                              std::uint32_t want) {
                if (std::strcmp(interface, type.name) == 0)
                  to = self->keep(
                      static_cast<std::remove_reference_t<decltype(to)>>(
                          wl_registry_bind(registry, name, &type,
                                           std::min(version, want))));
              };
              bind(self->compositor, wl_compositor_interface, 6);
              bind(self->subcompositor, wl_subcompositor_interface, 1);
              bind(self->shm, wl_shm_interface, 1);
              bind(self->wmBase, xdg_wm_base_interface, 7);
            },
        .global_remove = [](void *, wl_registry *, std::uint32_t) {},
    };
    wl_registry_add_listener(keep(wl_display_get_registry(display)), &kRegistry,
                             this);
    wl_display_roundtrip(display);
  }

  // Binds a global the constructor does not.
  template <typename T> T *bind(const wl_interface &type, std::uint32_t want) {
    struct Find {
      const wl_interface *type;
      std::uint32_t want;
      void *proxy = nullptr;
    } find{&type, want};
    static const wl_registry_listener kFind = {
        .global =
            [](void *data, wl_registry *registry, std::uint32_t name,
               const char *interface, std::uint32_t version) {
              auto *f = static_cast<Find *>(data);
              if (!f->proxy && std::strcmp(interface, f->type->name) == 0)
                f->proxy = wl_registry_bind(registry, name, f->type,
                                            std::min(version, f->want));
            },
        .global_remove = [](void *, wl_registry *, std::uint32_t) {},
    };
    wl_registry *registry = wl_display_get_registry(display);
    wl_registry_add_listener(registry, &kFind, &find);
    wl_display_roundtrip(display);
    wl_registry_destroy(registry);
    KWX_CHECK(find.proxy);
    return keep(static_cast<T *>(find.proxy));
  }

  template <typename T> T *keep(T *proxy) {
    proxies.push_back(proxy);
    return proxy;
  }

  // false after a protocol error; `error` then holds its errno.
  bool roundtrip() { return wl_display_roundtrip(display) >= 0; }
  int error() const { return wl_display_get_error(display); }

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

} // namespace kwx::test
