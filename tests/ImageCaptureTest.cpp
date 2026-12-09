#include "WaylandClient.hpp"

#include "krakenwx/wayland/server/OutputGlobal.hpp"
#include "krakenwx/wayland/server/Surface.hpp"
#include "krakenwx/wayland/server/protocols/ForeignToplevel.hpp"
#include "krakenwx/wayland/server/protocols/ImageCapture.hpp"

#include "ext-foreign-toplevel-list-v1-client-protocol.h"
#include "ext-image-capture-source-v1-client-protocol.h"
#include "ext-image-copy-capture-v1-client-protocol.h"
#include "wlr-screencopy-unstable-v1-client-protocol.h"

#include <drm_fourcc.h>
#include <sys/mman.h>
#include <unistd.h>

using namespace kwx;
using namespace kwx::wayland;
using kwx::test::Client;

namespace {

constexpr std::uint32_t kColour = 0xff112233;

struct Seen {
  std::uint32_t width = 0, height = 0, shmFormat = ~0u;
  int sessionDone = 0, stopped = 0;
  int ready = 0, failed = 0, damage = 0;
  std::uint32_t failure = ~0u, presentedSec = 0;
  std::uint32_t wlrWidth = 0, wlrHeight = 0, wlrStride = 0;
  int bufferDone = 0;
  ext_foreign_toplevel_handle_v1 *toplevel = nullptr;
};

Seen *seen(void *data) { return static_cast<Seen *>(data); }

const ext_image_copy_capture_session_v1_listener kSession = {
    .buffer_size =
        [](void *data, ext_image_copy_capture_session_v1 *, std::uint32_t w,
           std::uint32_t h) {
          seen(data)->width = w;
          seen(data)->height = h;
        },
    .shm_format = [](void *data, ext_image_copy_capture_session_v1 *,
                     std::uint32_t format) { seen(data)->shmFormat = format; },
    .dmabuf_device = [](void *, ext_image_copy_capture_session_v1 *,
                        wl_array *) {},
    .dmabuf_format = [](void *, ext_image_copy_capture_session_v1 *,
                        std::uint32_t, wl_array *) {},
    .done =
        [](void *data, ext_image_copy_capture_session_v1 *) {
          ++seen(data)->sessionDone;
        },
    .stopped =
        [](void *data, ext_image_copy_capture_session_v1 *) {
          ++seen(data)->stopped;
        },
};

const ext_image_copy_capture_frame_v1_listener kFrame = {
    .transform = [](void *, ext_image_copy_capture_frame_v1 *,
                    std::uint32_t) {},
    .damage = [](void *data, ext_image_copy_capture_frame_v1 *, std::int32_t,
                 std::int32_t, std::int32_t,
                 std::int32_t) { ++seen(data)->damage; },
    .presentation_time = [](void *data, ext_image_copy_capture_frame_v1 *,
                            std::uint32_t, std::uint32_t lo,
                            std::uint32_t) { seen(data)->presentedSec = lo; },
    .ready = [](void *data,
                ext_image_copy_capture_frame_v1 *) { ++seen(data)->ready; },
    .failed =
        [](void *data, ext_image_copy_capture_frame_v1 *,
           std::uint32_t reason) {
          ++seen(data)->failed;
          seen(data)->failure = reason;
        },
};

const zwlr_screencopy_frame_v1_listener kWlrFrame = {
    .buffer =
        [](void *data, zwlr_screencopy_frame_v1 *, std::uint32_t,
           std::uint32_t w, std::uint32_t h, std::uint32_t stride) {
          seen(data)->wlrWidth = w;
          seen(data)->wlrHeight = h;
          seen(data)->wlrStride = stride;
        },
    .flags = [](void *, zwlr_screencopy_frame_v1 *, std::uint32_t) {},
    .ready = [](void *data, zwlr_screencopy_frame_v1 *, std::uint32_t,
                std::uint32_t, std::uint32_t) { ++seen(data)->ready; },
    .failed = [](void *data,
                 zwlr_screencopy_frame_v1 *) { ++seen(data)->failed; },
    .damage = [](void *, zwlr_screencopy_frame_v1 *, std::uint32_t,
                 std::uint32_t, std::uint32_t, std::uint32_t) {},
    .linux_dmabuf = [](void *, zwlr_screencopy_frame_v1 *, std::uint32_t,
                       std::uint32_t, std::uint32_t) {},
    .buffer_done = [](void *data,
                      zwlr_screencopy_frame_v1 *) { ++seen(data)->bufferDone; },
};

const ext_foreign_toplevel_handle_v1_listener kHandle = {
    .closed = [](void *, ext_foreign_toplevel_handle_v1 *) {},
    .done = [](void *, ext_foreign_toplevel_handle_v1 *) {},
    .title = [](void *, ext_foreign_toplevel_handle_v1 *, const char *) {},
    .app_id = [](void *, ext_foreign_toplevel_handle_v1 *, const char *) {},
    .identifier = [](void *, ext_foreign_toplevel_handle_v1 *, const char *) {},
};

const ext_foreign_toplevel_list_v1_listener kList = {
    .toplevel =
        [](void *data, ext_foreign_toplevel_list_v1 *,
           ext_foreign_toplevel_handle_v1 *handle) {
          seen(data)->toplevel = handle;
          ext_foreign_toplevel_handle_v1_add_listener(handle, &kHandle, data);
        },
    .finished = [](void *, ext_foreign_toplevel_list_v1 *) {},
};

// A shm buffer the test can read back.
struct Mapped {
  wl_buffer *buffer;
  std::uint32_t *pixels;
  std::size_t size;
};

Mapped mapped(Client &client, int width, int height) {
  const int stride = width * 4, size = stride * height;
  const int fd = memfd_create("kwx-capture", MFD_CLOEXEC);
  KWX_CHECK(fd >= 0 && ftruncate(fd, size) == 0);
  auto *pixels = static_cast<std::uint32_t *>(
      mmap(nullptr, static_cast<std::size_t>(size), PROT_READ | PROT_WRITE,
           MAP_SHARED, fd, 0));
  wl_shm_pool *pool = wl_shm_create_pool(client.shm, fd, size);
  wl_buffer *buffer = client.keep(wl_shm_pool_create_buffer(
      pool, 0, width, height, stride, WL_SHM_FORMAT_ARGB8888));
  wl_shm_pool_destroy(pool);
  close(fd);
  return {buffer, pixels, static_cast<std::size_t>(size)};
}

} // namespace

int main() {
  auto loop = EventLoop::create();
  auto display = Display::create(*loop);
  auto compositor = Compositor::create(*display, {DRM_FORMAT_ARGB8888});
  OutputInfo info;
  info.name = "OUT-1";
  info.mode = {8, 4, 60000, true};
  info.logicalWidth = 4;
  info.logicalHeight = 2;
  info.scale = 2;
  auto output = OutputGlobal::create(*display, info);
  auto toplevels = ForeignToplevels::create(*display);
  auto window = toplevels->add();
  auto screen = std::make_unique<CaptureSource>(
      CaptureConstraints{8, 4, {DRM_FORMAT_ARGB8888}, 0, {}});
  CaptureSource windowSource(
      CaptureConstraints{2, 2, {DRM_FORMAT_ARGB8888}, 0, {}});
  auto capture = ImageCapture::create(
      *display, {[&](OutputGlobal &) { return screen.get(); },
                 [&](ForeignToplevel &t) {
                   return &t == window.get() ? &windowSource : nullptr;
                 }});
  KWX_CHECK(compositor && output && toplevels && capture);
  const auto socket = display->addSocket();

  Rect region;
  bool cursor = true;
  auto fill = [&](CaptureFrame &frame) {
    region = frame.region();
    cursor = frame.paintCursor();
    auto pixels = frame.buffer()->beginAccess();
    KWX_CHECK(pixels);
    auto *data = static_cast<std::uint32_t *>(pixels->data);
    for (int i = 0; i < frame.buffer()->width() * frame.buffer()->height(); ++i)
      data[i] = kColour;
    frame.buffer()->endAccess();
    frame.ready(Region(Rect(0, 0, 1, 1)), Transform::Normal, {5, 6});
  };
  auto filled = screen->frameRequested.connect(fill);

  test::Steps steps;
  Seen s;
  std::thread clientThread([&] {
    Client client(socket);
    auto *wlOutput = client.bind<wl_output>(wl_output_interface, 4);
    auto *sources = client.bind<ext_output_image_capture_source_manager_v1>(
        ext_output_image_capture_source_manager_v1_interface, 1);
    auto *copy = client.bind<ext_image_copy_capture_manager_v1>(
        ext_image_copy_capture_manager_v1_interface, 1);
    auto *screencopy = client.bind<zwlr_screencopy_manager_v1>(
        zwlr_screencopy_manager_v1_interface, 3);

    // ext: the session tells the size, a frame comes back filled.
    auto *source =
        client.keep(ext_output_image_capture_source_manager_v1_create_source(
            sources, wlOutput));
    auto *session = client.keep(
        ext_image_copy_capture_manager_v1_create_session(copy, source, 0));
    ext_image_copy_capture_session_v1_add_listener(session, &kSession, &s);
    client.roundtrip();
    KWX_CHECK(s.width == 8 && s.height == 4 &&
              s.shmFormat == WL_SHM_FORMAT_ARGB8888 && s.sessionDone == 1);
    Mapped full = mapped(client, 8, 4);
    auto *frame = ext_image_copy_capture_session_v1_create_frame(session);
    ext_image_copy_capture_frame_v1_add_listener(frame, &kFrame, &s);
    ext_image_copy_capture_frame_v1_attach_buffer(frame, full.buffer);
    ext_image_copy_capture_frame_v1_damage_buffer(frame, 0, 0, 8, 4);
    ext_image_copy_capture_frame_v1_capture(frame);
    client.roundtrip();
    KWX_CHECK(s.ready == 1 && s.damage == 1 && s.presentedSec == 5);
    KWX_CHECK(full.pixels[0] == kColour && full.pixels[31] == kColour);
    ext_image_copy_capture_frame_v1_destroy(frame);

    // A buffer of the wrong size fails.
    Mapped small = mapped(client, 4, 4);
    frame = ext_image_copy_capture_session_v1_create_frame(session);
    ext_image_copy_capture_frame_v1_add_listener(frame, &kFrame, &s);
    ext_image_copy_capture_frame_v1_attach_buffer(frame, small.buffer);
    ext_image_copy_capture_frame_v1_capture(frame);
    client.roundtrip();
    KWX_CHECK(
        s.failed == 1 &&
        s.failure ==
            EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_BUFFER_CONSTRAINTS);
    ext_image_copy_capture_frame_v1_destroy(frame);

    // wlr: a logical region, in output pixels at scale 2.
    s.ready = 0;
    std::fill_n(small.pixels, 16, 0u);
    auto *wlrFrame = zwlr_screencopy_manager_v1_capture_output_region(
        screencopy, 1, wlOutput, 1, 0, 2, 2);
    zwlr_screencopy_frame_v1_add_listener(wlrFrame, &kWlrFrame, &s);
    client.roundtrip();
    KWX_CHECK(s.wlrWidth == 4 && s.wlrHeight == 4 && s.wlrStride == 16 &&
              s.bufferDone == 1);
    zwlr_screencopy_frame_v1_copy(wlrFrame, small.buffer);
    client.roundtrip();
    KWX_CHECK(s.ready == 1 && small.pixels[15] == kColour);
    zwlr_screencopy_frame_v1_destroy(wlrFrame);
    steps.reached(1);

    // The source goes: its session stops.
    client.roundtrip();
    KWX_CHECK(s.stopped == 1);

    // A window: its own source and size.
    auto *list = client.bind<ext_foreign_toplevel_list_v1>(
        ext_foreign_toplevel_list_v1_interface, 1);
    ext_foreign_toplevel_list_v1_add_listener(list, &kList, &s);
    client.roundtrip();
    KWX_CHECK(s.toplevel);
    auto *windows =
        client.bind<ext_foreign_toplevel_image_capture_source_manager_v1>(
            ext_foreign_toplevel_image_capture_source_manager_v1_interface, 1);
    auto *windowCapture = client.keep(
        ext_foreign_toplevel_image_capture_source_manager_v1_create_source(
            windows, s.toplevel));
    auto *windowSession =
        client.keep(ext_image_copy_capture_manager_v1_create_session(
            copy, windowCapture, 0));
    ext_image_copy_capture_session_v1_add_listener(windowSession, &kSession,
                                                   &s);
    client.roundtrip();
    KWX_CHECK(s.width == 2 && s.height == 2);
    ext_foreign_toplevel_handle_v1_destroy(s.toplevel);
    munmap(full.pixels, full.size);
    munmap(small.pixels, small.size);
    client.disconnect();
    steps.finished = true;
  });

  steps.serve(*loop, [&](int step) {
    if (step == 1) {
      KWX_CHECK(region == Rect(2, 0, 4, 4) && cursor);
      screen.reset();
    }
  });
  clientThread.join();
}
