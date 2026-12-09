#include "WaylandClient.hpp"

#include "krakenwx/wayland/server/OutputGlobal.hpp"
#include "krakenwx/wayland/server/Surface.hpp"
#include "krakenwx/wayland/server/SurfaceTree.hpp"
#include "krakenwx/wayland/server/protocols/FractionalScale.hpp"
#include "krakenwx/wayland/server/protocols/PresentationTime.hpp"
#include "krakenwx/wayland/server/protocols/XdgOutput.hpp"

#include "fractional-scale-v1-client-protocol.h"
#include "presentation-time-client-protocol.h"
#include "xdg-output-unstable-v1-client-protocol.h"

#include <drm_fourcc.h>

using namespace kwx;
using namespace kwx::wayland;
using kwx::test::Client;

namespace {

struct Seen {
  wl_output *entered = nullptr;
  wl_output *output = nullptr;
  zxdg_output_manager_v1 *xdgManager = nullptr;
  wp_presentation *presentation = nullptr;
  wp_fractional_scale_manager_v1 *fractional = nullptr;

  std::string name;
  int width = 0, height = 0, refresh = 0, scale = 0, x = -1, dones = 0;
  int logicalX = -1, logicalWidth = 0;
  std::uint32_t preferred = 0;
  int bufferScale = 0;
  std::uint32_t sequence = 0, flags = 0;
  wl_output *synced = nullptr;
  int presented = 0, discarded = 0;
};

const wl_output_listener kOutput = {
    .geometry = [](void *data, wl_output *, std::int32_t x, std::int32_t,
                   std::int32_t, std::int32_t, std::int32_t, const char *,
                   const char *,
                   std::int32_t) { static_cast<Seen *>(data)->x = x; },
    .mode =
        [](void *data, wl_output *, std::uint32_t, std::int32_t width,
           std::int32_t height, std::int32_t refresh) {
          auto *seen = static_cast<Seen *>(data);
          seen->width = width;
          seen->height = height;
          seen->refresh = refresh;
        },
    .done = [](void *data, wl_output *) { ++static_cast<Seen *>(data)->dones; },
    .scale =
        [](void *data, wl_output *, std::int32_t scale) {
          static_cast<Seen *>(data)->scale = scale;
        },
    .name = [](void *data, wl_output *,
               const char *name) { static_cast<Seen *>(data)->name = name; },
    .description = [](void *, wl_output *, const char *) {},
};

const zxdg_output_v1_listener kXdgOutput = {
    .logical_position =
        [](void *data, zxdg_output_v1 *, std::int32_t x, std::int32_t) {
          static_cast<Seen *>(data)->logicalX = x;
        },
    .logical_size =
        [](void *data, zxdg_output_v1 *, std::int32_t width, std::int32_t) {
          static_cast<Seen *>(data)->logicalWidth = width;
        },
    .done = [](void *, zxdg_output_v1 *) {},
    .name = [](void *, zxdg_output_v1 *, const char *) {},
    .description = [](void *, zxdg_output_v1 *, const char *) {},
};

const wp_fractional_scale_v1_listener kFractional = {
    .preferred_scale =
        [](void *data, wp_fractional_scale_v1 *, std::uint32_t scale) {
          static_cast<Seen *>(data)->preferred = scale;
        },
};

const wl_surface_listener kSurface = {
    .enter =
        [](void *data, wl_surface *, wl_output *output) {
          static_cast<Seen *>(data)->entered = output;
        },
    .leave = [](void *, wl_surface *, wl_output *) {},
    .preferred_buffer_scale =
        [](void *data, wl_surface *, std::int32_t scale) {
          static_cast<Seen *>(data)->bufferScale = scale;
        },
    .preferred_buffer_transform = [](void *, wl_surface *, std::uint32_t) {},
};

const wp_presentation_feedback_listener kFeedback = {
    .sync_output =
        [](void *data, struct wp_presentation_feedback *, wl_output *output) {
          static_cast<Seen *>(data)->synced = output;
        },
    .presented =
        [](void *data, struct wp_presentation_feedback *feedback, std::uint32_t,
           std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t,
           std::uint32_t sequence, std::uint32_t flags) {
          auto *seen = static_cast<Seen *>(data);
          ++seen->presented;
          seen->sequence = sequence;
          seen->flags = flags;
          wp_presentation_feedback_destroy(feedback);
        },
    .discarded =
        [](void *data, struct wp_presentation_feedback *feedback) {
          ++static_cast<Seen *>(data)->discarded;
          wp_presentation_feedback_destroy(feedback);
        },
};

} // namespace

int main() {
  auto loop = EventLoop::create();
  auto display = Display::create(*loop);
  auto compositor = Compositor::create(*display, {DRM_FORMAT_ARGB8888});
  auto xdgOutput = XdgOutputManager::create(*display);
  auto presentation = PresentationTime::create(*display);
  auto fractional = FractionalScaleManager::create(*display);
  OutputInfo info;
  info.name = "OUT-1";
  info.description = "Test output";
  info.mode = {1920, 1080, 60000, true};
  info.logicalWidth = 1280;
  info.logicalHeight = 720;
  info.scale = 1.5;
  auto output = OutputGlobal::create(*display, info);
  KWX_CHECK(compositor && xdgOutput && presentation && fractional && output);
  const auto socket = display->addSocket();

  scene::Scene scene;
  scene::Output shown(scene);
  shown.setSize(1920, 1080);
  shown.setScale(1.5);
  output->setSceneOutput(&shown);
  std::unique_ptr<SurfaceTree> tree;
  Surface *surface = nullptr;
  auto added =
      compositor->newSurface.connect([&](Surface &s) { surface = &s; });

  test::Steps steps;
  Seen seen;
  std::thread clientThread([&] {
    Client client(socket);
    static const wl_registry_listener kRegistry = {
        .global =
            [](void *data, wl_registry *registry, std::uint32_t name,
               const char *interface, std::uint32_t) {
              auto *s = static_cast<Seen *>(data);
              auto is = [&](const wl_interface &i) {
                return std::strcmp(interface, i.name) == 0;
              };
              if (is(wl_output_interface))
                s->output = static_cast<wl_output *>(
                    wl_registry_bind(registry, name, &wl_output_interface, 4));
              else if (is(zxdg_output_manager_v1_interface))
                s->xdgManager =
                    static_cast<zxdg_output_manager_v1 *>(wl_registry_bind(
                        registry, name, &zxdg_output_manager_v1_interface, 3));
              else if (is(wp_presentation_interface))
                s->presentation =
                    static_cast<wp_presentation *>(wl_registry_bind(
                        registry, name, &wp_presentation_interface, 2));
              else if (is(wp_fractional_scale_manager_v1_interface))
                s->fractional = static_cast<wp_fractional_scale_manager_v1 *>(
                    wl_registry_bind(registry, name,
                                     &wp_fractional_scale_manager_v1_interface,
                                     1));
            },
        .global_remove = [](void *, wl_registry *, std::uint32_t) {},
    };
    wl_registry_add_listener(
        client.keep(wl_display_get_registry(client.display)), &kRegistry,
        &seen);
    client.roundtrip();
    client.keep(seen.output);
    client.keep(seen.xdgManager);
    client.keep(seen.presentation);
    client.keep(seen.fractional);
    wl_output_add_listener(seen.output, &kOutput, &seen);
    zxdg_output_v1_add_listener(
        client.keep(zxdg_output_manager_v1_get_xdg_output(seen.xdgManager,
                                                          seen.output)),
        &kXdgOutput, &seen);
    wl_surface *s =
        client.keep(wl_compositor_create_surface(client.compositor));
    wl_surface_add_listener(s, &kSurface, &seen);
    wp_fractional_scale_v1_add_listener(
        client.keep(wp_fractional_scale_manager_v1_get_fractional_scale(
            seen.fractional, s)),
        &kFractional, &seen);
    wp_presentation_feedback_add_listener(
        wp_presentation_feedback(seen.presentation, s), &kFeedback, &seen);
    wl_surface_attach(s, client.buffer(8, 8, 0xffffffff), 0, 0);
    wl_surface_commit(s);
    client.roundtrip();
    KWX_CHECK(seen.name == "OUT-1" && seen.width == 1920 &&
              seen.refresh == 60000 && seen.scale == 2 && seen.dones >= 2);
    KWX_CHECK(seen.logicalX == 0 && seen.logicalWidth == 1280);
    KWX_CHECK(seen.preferred == 120);
    steps.reached(1);

    client.roundtrip();
    KWX_CHECK(seen.presented == 1 && seen.sequence == 7 &&
              seen.synced == seen.output &&
              (seen.flags & WP_PRESENTATION_FEEDBACK_KIND_VSYNC));
    KWX_CHECK(seen.preferred == 180 && seen.bufferScale == 2);
    KWX_CHECK(seen.entered == seen.output);
    KWX_CHECK(seen.x == 100 && seen.logicalX == 100);
    // Content replaced before it was shown is discarded.
    wp_presentation_feedback_add_listener(
        wp_presentation_feedback(seen.presentation, s), &kFeedback, &seen);
    wl_surface_commit(s);
    wl_surface_commit(s);
    client.roundtrip();
    KWX_CHECK(seen.discarded == 1 && seen.presented == 1);
    client.disconnect();
    steps.finished = true;
  });

  steps.serve(*loop, [&](int step) {
    if (step != 1)
      return;
    KWX_CHECK(surface);
    // Shown on the output: the surface enters it and takes its scale.
    // The frame showing it was submitted there.
    tree = std::make_unique<SurfaceTree>(*surface, scene.root());
    shown.sendFrameDone();
    KWX_CHECK(surface->preferredScale() == 1.5);
    Presentation presented;
    presented.when = anim::Clock::now();
    presented.sequence = 7;
    presented.refresh = std::chrono::milliseconds(16);
    presented.vsync = true;
    presentation->presented(*output, presented);
    OutputInfo moved = output->info();
    moved.x = 100;
    output->update(moved);
  });
  clientThread.join();
  tree.reset();
  output.reset();
}
