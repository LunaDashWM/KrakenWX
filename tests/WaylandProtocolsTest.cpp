#include "WaylandClient.hpp"

#include "krakenwx/gfx/Device.hpp"
#include "krakenwx/render/gles/Renderer.hpp"
#include "krakenwx/wayland/server/Surface.hpp"
#include "krakenwx/wayland/server/protocols/LinuxDmabuf.hpp"
#include "krakenwx/wayland/server/protocols/SinglePixelBuffer.hpp"
#include "krakenwx/wayland/server/protocols/Viewporter.hpp"

#include "linux-dmabuf-v1-client-protocol.h"
#include "single-pixel-buffer-v1-client-protocol.h"
#include "viewporter-client-protocol.h"

#include <drm_fourcc.h>

#include <cerrno>
#include <cstring>

using namespace kwx;
using namespace kwx::wayland;
using kwx::test::Client;

namespace {

struct Feedback {
  int tableFd = -1;
  std::uint32_t tableSize = 0;
  dev_t mainDevice = 0;
  std::size_t trancheFormats = 0;
  bool done = false;
};

const zwp_linux_dmabuf_feedback_v1_listener kFeedback = {
    .done =
        [](void *data, zwp_linux_dmabuf_feedback_v1 *) {
          static_cast<Feedback *>(data)->done = true;
        },
    .format_table =
        [](void *data, zwp_linux_dmabuf_feedback_v1 *, std::int32_t fd,
           std::uint32_t size) {
          auto *feedback = static_cast<Feedback *>(data);
          feedback->tableFd = fd;
          feedback->tableSize = size;
        },
    .main_device =
        [](void *data, zwp_linux_dmabuf_feedback_v1 *, wl_array *device) {
          std::memcpy(&static_cast<Feedback *>(data)->mainDevice, device->data,
                      sizeof(dev_t));
        },
    .tranche_done = [](void *, zwp_linux_dmabuf_feedback_v1 *) {},
    .tranche_target_device = [](void *, zwp_linux_dmabuf_feedback_v1 *,
                                wl_array *) {},
    .tranche_formats =
        [](void *data, zwp_linux_dmabuf_feedback_v1 *, wl_array *indices) {
          static_cast<Feedback *>(data)->trancheFormats +=
              indices->size / sizeof(std::uint16_t);
        },
    .tranche_flags = [](void *, zwp_linux_dmabuf_feedback_v1 *,
                        std::uint32_t) {},
};

template <typename T>
T *bind(Client &client, const wl_interface &interface, std::uint32_t version) {
  struct Find {
    const wl_interface *interface;
    std::uint32_t version;
    void *proxy = nullptr;
  } find{&interface, version};
  static const wl_registry_listener kRegistry = {
      .global =
          [](void *data, wl_registry *registry, std::uint32_t name,
             const char *name_, std::uint32_t) {
            auto *f = static_cast<Find *>(data);
            if (std::strcmp(name_, f->interface->name) == 0)
              f->proxy =
                  wl_registry_bind(registry, name, f->interface, f->version);
          },
      .global_remove = [](void *, wl_registry *, std::uint32_t) {},
  };
  wl_registry *registry = client.keep(wl_display_get_registry(client.display));
  wl_registry_add_listener(registry, &kRegistry, &find);
  client.roundtrip();
  return client.keep(static_cast<T *>(find.proxy));
}

} // namespace

int main() {
  auto loop = EventLoop::create();
  auto device = gfx::Device::openRenderNode();
  if (!device) {
    std::fprintf(stderr, "no render node, skipping\n");
    return 0;
  }
  auto renderer = render::gles::Renderer::create(*device);
  KWX_CHECK(renderer);
  auto display = Display::create(*loop);
  auto compositor = Compositor::create(*display, {DRM_FORMAT_ARGB8888});
  auto viewporter = Viewporter::create(*display);
  auto singlePixel = SinglePixelBuffer::create(*display);
  int imports = 0;
  auto dmabuf =
      LinuxDmabuf::create(*display, device->id(), renderer->textureFormats(),
                          [&](const std::shared_ptr<gfx::Buffer> &buffer) {
                            ++imports;
                            return renderer->texture(buffer) != nullptr;
                          });
  KWX_CHECK(compositor && viewporter && singlePixel && dmabuf);
  const auto socket = display->addSocket();

  std::vector<Surface *> surfaces;
  auto added = compositor->newSurface.connect(
      [&](Surface &surface) { surfaces.push_back(&surface); });

  test::Steps steps;
  Feedback feedback;
  bool failed = false;
  int error = 0;
  std::thread clientThread([&] {
    Client client(socket);
    auto *linuxDmabuf =
        bind<zwp_linux_dmabuf_v1>(client, zwp_linux_dmabuf_v1_interface, 5);
    auto *viewporterProxy =
        bind<wp_viewporter>(client, wp_viewporter_interface, 1);
    auto *pixels = bind<wp_single_pixel_buffer_manager_v1>(
        client, wp_single_pixel_buffer_manager_v1_interface, 1);
    KWX_CHECK(linuxDmabuf && viewporterProxy && pixels);

    // 1: feedback, then a GPU buffer made from the advertised table.
    auto *defaultFeedback =
        client.keep(zwp_linux_dmabuf_v1_get_default_feedback(linuxDmabuf));
    zwp_linux_dmabuf_feedback_v1_add_listener(defaultFeedback, &kFeedback,
                                              &feedback);
    client.roundtrip();
    KWX_CHECK(feedback.done && feedback.tableFd >= 0);
    KWX_CHECK(feedback.trancheFormats == feedback.tableSize / 16);
    const auto *table = static_cast<const std::uint8_t *>(
        mmap(nullptr, feedback.tableSize, PROT_READ, MAP_PRIVATE,
             feedback.tableFd, 0));
    KWX_CHECK(table != MAP_FAILED);
    std::vector<std::uint64_t> modifiers;
    for (std::uint32_t i = 0; i < feedback.tableSize; i += 16) {
      std::uint32_t format;
      std::uint64_t modifier;
      std::memcpy(&format, table + i, 4);
      std::memcpy(&modifier, table + i + 8, 8);
      if (format == DRM_FORMAT_ABGR8888 && modifier != DRM_FORMAT_MOD_INVALID)
        modifiers.push_back(modifier);
    }
    munmap(const_cast<std::uint8_t *>(table), feedback.tableSize);
    close(feedback.tableFd);
    auto gpu = gfx::Device::openRenderNode();
    auto allocated = gpu->allocate(32, 16, DRM_FORMAT_ABGR8888, modifiers,
                                   gfx::Device::Render);
    KWX_CHECK(allocated && allocated->dmabuf());
    const gfx::Dmabuf &attributes = *allocated->dmabuf();
    auto *params = client.keep(zwp_linux_dmabuf_v1_create_params(linuxDmabuf));
    for (int i = 0; i < attributes.planeCount; ++i) {
      const auto &plane = attributes.planes[static_cast<std::size_t>(i)];
      zwp_linux_buffer_params_v1_add(
          params, plane.fd.get(), static_cast<std::uint32_t>(i), plane.offset,
          plane.stride, static_cast<std::uint32_t>(attributes.modifier >> 32),
          static_cast<std::uint32_t>(attributes.modifier));
    }
    wl_buffer *gpuBuffer = client.keep(zwp_linux_buffer_params_v1_create_immed(
        params, 32, 16, DRM_FORMAT_ABGR8888, 0));
    wl_surface *surface =
        client.keep(wl_compositor_create_surface(client.compositor));
    wl_surface_attach(surface, gpuBuffer, 0, 0);
    wl_surface_commit(surface);
    client.roundtrip();
    steps.reached(1);

    // 2: a single pixel scaled up by a viewport.
    wl_surface *solid =
        client.keep(wl_compositor_create_surface(client.compositor));
    auto *viewport =
        client.keep(wp_viewporter_get_viewport(viewporterProxy, solid));
    wp_viewport_set_destination(viewport, 100, 50);
    wl_surface_attach(
        solid,
        client.keep(wp_single_pixel_buffer_manager_v1_create_u32_rgba_buffer(
            pixels, UINT32_MAX, 0, 0, UINT32_MAX)),
        0, 0);
    wl_surface_commit(solid);
    // A cropped GPU buffer.
    auto *crop =
        client.keep(wp_viewporter_get_viewport(viewporterProxy, surface));
    wp_viewport_set_source(crop, wl_fixed_from_int(8), wl_fixed_from_int(4),
                           wl_fixed_from_int(16), wl_fixed_from_int(8));
    wl_surface_commit(surface);
    client.roundtrip();
    steps.reached(2);

    // A source beyond the buffer is an error.
    wp_viewport_set_source(crop, 0, 0, wl_fixed_from_int(64),
                           wl_fixed_from_int(8));
    wl_surface_commit(surface);
    failed = !client.roundtrip();
    error = client.error();
    client.disconnect();
    steps.finished = true;
  });

  steps.serve(*loop, [&](int step) {
    switch (step) {
    case 1: {
      KWX_CHECK(surfaces.size() == 1 && imports == 1);
      const auto &buffer = surfaces[0]->buffer();
      KWX_CHECK(buffer && buffer->dmabuf() && buffer->width() == 32);
      KWX_CHECK(feedback.mainDevice == device->id());
      break;
    }
    case 2: {
      Surface &solid = *surfaces[1];
      KWX_CHECK(solid.buffer()->solidColor() &&
                (*solid.buffer()->solidColor())[0] == 1.0f);
      KWX_CHECK(solid.width() == 100 && solid.height() == 50);
      Surface &cropped = *surfaces[0];
      KWX_CHECK(cropped.width() == 16 && cropped.height() == 8);
      const auto source = cropped.sourceBox();
      KWX_CHECK(source.x == 8 && source.width == 16);
      break;
    }
    }
  });
  clientThread.join();
  KWX_CHECK(failed && error == EPROTO);
}
