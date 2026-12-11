#include "WaylandClient.hpp"

#include "krakenwx/gfx/Device.hpp"
#include "krakenwx/wayland/server/Surface.hpp"
#include "krakenwx/wayland/server/protocols/BackgroundEffect.hpp"
#include "krakenwx/wayland/server/protocols/SurfaceHints.hpp"
#include "krakenwx/wayland/server/protocols/SurfaceSync.hpp"

#include "alpha-modifier-v1-client-protocol.h"
#include "commit-timing-v1-client-protocol.h"
#include "content-type-v1-client-protocol.h"
#include "ext-background-effect-v1-client-protocol.h"
#include "fifo-v1-client-protocol.h"
#include "linux-drm-syncobj-v1-client-protocol.h"
#include "tearing-control-v1-client-protocol.h"

#include <drm_fourcc.h>
#include <fcntl.h>
#include <unistd.h>
#include <xf86drm.h>

#include <chrono>
#include <cmath>
#include <limits>

using namespace kwx;
using namespace kwx::wayland;
using kwx::test::Client;
using Clock = std::chrono::steady_clock;

int main() {
  auto loop = EventLoop::create();
  auto display = Display::create(*loop);
  auto compositor = Compositor::create(*display, {DRM_FORMAT_ARGB8888});
  auto alpha = AlphaModifier::create(*display);
  auto tearing = TearingControlManager::create(*display);
  auto content = ContentTypeManager::create(*display);
  auto fifo = FifoManager::create(*display);
  auto timing = CommitTimingManager::create(*display);
  auto effects = BackgroundEffectManager::create(*display);
  auto device = gfx::Device::openRenderNode();
  const bool timelines = device && device->timelines();
  auto syncobj =
      timelines ? DrmSyncobjManager::create(*display, device->fd()) : nullptr;
  KWX_CHECK(compositor && alpha && tearing && content && fifo && timing &&
            effects);
  KWX_CHECK(!timelines || syncobj);
  const auto socket = display->addSocket();

  Surface *surface = nullptr;
  int commits = 0;
  int refreshNeeded = 0;
  Signal<>::Connection committed, refreshRequests;
  auto added = compositor->newSurface.connect([&](Surface &s) {
    if (surface)
      return;
    surface = &s;
    committed = s.committed.connect([&] { ++commits; });
    refreshRequests = s.refreshNeeded.connect([&] { ++refreshNeeded; });
  });

  test::Steps steps;
  std::thread clientThread([&] {
    Client client(socket);
    wl_surface *s =
        client.keep(wl_compositor_create_surface(client.compositor));
    auto *alphaSurface = wp_alpha_modifier_v1_get_surface(
        client.bind<wp_alpha_modifier_v1>(wp_alpha_modifier_v1_interface, 1),
        s);
    client.keep(wp_tearing_control_manager_v1_get_tearing_control(
        client.bind<wp_tearing_control_manager_v1>(
            wp_tearing_control_manager_v1_interface, 1),
        s));
    auto *hint = client.proxies.back();
    wp_tearing_control_v1_set_presentation_hint(
        static_cast<wp_tearing_control_v1 *>(hint),
        WP_TEARING_CONTROL_V1_PRESENTATION_HINT_ASYNC);
    auto *type =
        client.keep(wp_content_type_manager_v1_get_surface_content_type(
            client.bind<wp_content_type_manager_v1>(
                wp_content_type_manager_v1_interface, 1),
            s));
    wp_content_type_v1_set_content_type(type, WP_CONTENT_TYPE_V1_TYPE_GAME);
    wp_alpha_modifier_surface_v1_set_multiplier(
        alphaSurface, std::numeric_limits<std::uint32_t>::max() / 2);
    auto *effectManager = client.bind<ext_background_effect_manager_v1>(
        ext_background_effect_manager_v1_interface, 1);
    static const ext_background_effect_manager_v1_listener kEffects = {
        .capabilities =
            [](void *data, ext_background_effect_manager_v1 *,
               std::uint32_t flags) {
              *static_cast<std::uint32_t *>(data) = flags;
            },
    };
    std::uint32_t capabilities = 0;
    ext_background_effect_manager_v1_add_listener(effectManager, &kEffects,
                                                  &capabilities);
    auto *effect =
        client.keep(ext_background_effect_manager_v1_get_background_effect(
            effectManager, s));
    wl_region *blur = wl_compositor_create_region(client.compositor);
    wl_region_add(blur, 0, 0, 2, 2);
    ext_background_effect_surface_v1_set_blur_region(effect, blur);
    wl_region_destroy(blur);
    wl_surface_attach(s, client.buffer(4, 4, 0xff00ff00), 0, 0);
    wl_surface_commit(s);
    client.roundtrip();
    KWX_CHECK(capabilities == EXT_BACKGROUND_EFFECT_MANAGER_V1_CAPABILITY_BLUR);
    steps.reached(1);

    // A commit waiting for a barrier applies after the next refresh.
    auto *f = client.keep(wp_fifo_manager_v1_get_fifo(
        client.bind<wp_fifo_manager_v1>(wp_fifo_manager_v1_interface, 1), s));
    wp_fifo_v1_set_barrier(f);
    wl_surface_commit(s);
    wp_fifo_v1_wait_barrier(f);
    wl_surface_commit(s);
    client.roundtrip();
    steps.reached(2);

    // Shown nowhere, the surface still refreshes, slowly.
    wp_fifo_v1_set_barrier(f);
    wl_surface_commit(s);
    wp_fifo_v1_wait_barrier(f);
    wl_surface_commit(s);
    client.roundtrip();
    steps.reached(3);

    // A commit with a timestamp applies no earlier.
    auto *timer = client.keep(wp_commit_timing_manager_v1_get_timer(
        client.bind<wp_commit_timing_manager_v1>(
            wp_commit_timing_manager_v1_interface, 1),
        s));
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    now.tv_nsec += 50'000'000;
    if (now.tv_nsec >= 1'000'000'000) {
      now.tv_nsec -= 1'000'000'000;
      ++now.tv_sec;
    }
    const auto sec = static_cast<std::uint64_t>(now.tv_sec);
    wp_commit_timer_v1_set_timestamp(timer, sec >> 32, sec & 0xffffffff,
                                     static_cast<std::uint32_t>(now.tv_nsec));
    wl_surface_commit(s);
    client.roundtrip();
    steps.reached(4);

    // Without its object, a hint goes back to its default.
    wp_alpha_modifier_surface_v1_destroy(alphaSurface);
    wl_surface_commit(s);
    client.roundtrip();
    steps.reached(5);

    if (timelines) {
      // A client timeline imports; a shm buffer cannot take sync points.
      auto *manager = client.bind<wp_linux_drm_syncobj_manager_v1>(
          wp_linux_drm_syncobj_manager_v1_interface, 1);
      const int drm = fcntl(device->fd(), F_DUPFD_CLOEXEC, 0);
      std::uint32_t handle = 0;
      int fd = -1;
      KWX_CHECK(drm >= 0 && drmSyncobjCreate(drm, 0, &handle) == 0 &&
                drmSyncobjHandleToFD(drm, handle, &fd) == 0);
      auto *timeline = client.keep(
          wp_linux_drm_syncobj_manager_v1_import_timeline(manager, fd));
      close(fd);
      drmSyncobjDestroy(drm, handle);
      close(drm);
      wl_surface *other =
          client.keep(wl_compositor_create_surface(client.compositor));
      auto *sync = client.keep(
          wp_linux_drm_syncobj_manager_v1_get_surface(manager, other));
      KWX_CHECK(client.roundtrip());
      wp_linux_drm_syncobj_surface_v1_set_acquire_point(sync, timeline, 0, 1);
      wp_linux_drm_syncobj_surface_v1_set_release_point(sync, timeline, 0, 2);
      wl_surface_attach(other, client.buffer(4, 4, 0), 0, 0);
      wl_surface_commit(other);
      KWX_CHECK(!client.roundtrip());
      const wl_interface *iface = nullptr;
      const std::uint32_t code =
          wl_display_get_protocol_error(client.display, &iface, nullptr);
      KWX_CHECK(iface == &wp_linux_drm_syncobj_surface_v1_interface &&
                code ==
                    WP_LINUX_DRM_SYNCOBJ_SURFACE_V1_ERROR_UNSUPPORTED_BUFFER);
    }
    client.disconnect();
    steps.finished = true;
  });

  steps.serve(*loop, [&](int step) {
    switch (step) {
    case 1: {
      const SurfaceState &current = surface->current();
      KWX_CHECK(commits == 1 && std::abs(current.alpha - 0.5f) < 0.001f);
      KWX_CHECK(current.tearing &&
                current.contentType == SurfaceState::ContentType::Game);
      KWX_CHECK(!current.blur.empty());
      break;
    }
    case 2:
      // The held commit asked for a frame; the frame lets it through.
      KWX_CHECK(commits == 2 && refreshNeeded == 1);
      surface->sendFrameDone(0);
      KWX_CHECK(commits == 3);
      break;
    case 3: {
      KWX_CHECK(commits == 4 && refreshNeeded == 2);
      const auto start = Clock::now();
      while (commits == 4)
        KWX_CHECK(loop->dispatch(2000));
      KWX_CHECK(Clock::now() - start > std::chrono::milliseconds(900));
      break;
    }
    case 4: {
      KWX_CHECK(commits == 5);
      const auto start = Clock::now();
      while (commits == 5)
        KWX_CHECK(loop->dispatch(1000));
      KWX_CHECK(Clock::now() - start > std::chrono::milliseconds(20));
      break;
    }
    case 5:
      KWX_CHECK(commits == 7 && surface->current().alpha == 1);
      break;
    }
  });
  clientThread.join();
}
