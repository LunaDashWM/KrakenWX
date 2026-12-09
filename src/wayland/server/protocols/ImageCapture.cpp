#include "krakenwx/wayland/server/protocols/ImageCapture.hpp"

#include "krakenwx/gfx/Format.hpp"
#include "krakenwx/wayland/server/ClientBuffer.hpp"
#include "krakenwx/wayland/server/OutputGlobal.hpp"
#include "krakenwx/wayland/server/protocols/ForeignToplevel.hpp"

#include "wayland/Resources.hpp"

#include "ext-image-capture-source-v1-protocol.h"
#include "ext-image-copy-capture-v1-protocol.h"
#include "wlr-screencopy-unstable-v1-protocol.h"

#include <drm_fourcc.h>

#include <algorithm>
#include <cmath>

namespace kwx::wayland {

void CaptureSource::setConstraints(CaptureConstraints constraints) {
  if (constraints == constraints_)
    return;
  constraints_ = std::move(constraints);
  constraintsChanged.emit();
}

namespace {

// An ext_image_capture_source_v1.
struct SourceRef {
  CaptureSource *source;
  Signal<>::Connection destroying;
};

SourceRef *sourceRef(wl_resource *resource) {
  return static_cast<SourceRef *>(wl_resource_get_user_data(resource));
}

std::uint32_t shmFormat(std::uint32_t fourcc) {
  if (fourcc == DRM_FORMAT_ARGB8888)
    return WL_SHM_FORMAT_ARGB8888;
  if (fourcc == DRM_FORMAT_XRGB8888)
    return WL_SHM_FORMAT_XRGB8888;
  return fourcc;
}

int strideOf(std::uint32_t fourcc, int width) {
  const gfx::FormatInfo *info = gfx::formatInfo(fourcc);
  return info ? width * info->bytesPerPixel : 0;
}

// Whether `buffer` can take a `width`x`height` capture; `stride` > 0 asks
// for exactly that shm stride (wlr).
bool fits(gfx::Buffer &buffer, const CaptureConstraints &c, int width,
          int height, int stride) {
  if (buffer.width() != width || buffer.height() != height)
    return false;
  if (const gfx::Dmabuf *d = buffer.dmabuf()) {
    return std::ranges::any_of(c.dmabufFormats, [&](const auto &f) {
      return f.format == d->format &&
             (f.modifiers.empty() ||
              std::ranges::find(f.modifiers, d->modifier) != f.modifiers.end());
    });
  }
  const auto pixels = buffer.beginAccess();
  if (!pixels)
    return false;
  buffer.endAccess();
  return std::ranges::find(c.shmFormats, pixels->format) !=
             c.shmFormats.end() &&
         (stride > 0 ? pixels->stride == stride
                     : pixels->stride >= strideOf(pixels->format, width));
}

} // namespace

CaptureFrame::~CaptureFrame() {
  if (!finished_)
    cancelled.emit();
  gone_.emit();
}

void CaptureFrame::ready(const Region &damage, Transform transform,
                         const timespec &presented) {
  if (finished_)
    return;
  finished_ = true;
  sourceDestroying_.disconnect();
  const auto sec = static_cast<std::uint64_t>(presented.tv_sec);
  const auto nsec = static_cast<std::uint32_t>(presented.tv_nsec);
  Region clipped = damage;
  if (buffer_)
    clipped.intersect(Rect(0, 0, buffer_->width(), buffer_->height()));
  if (kind_ == Kind::Ext) {
    ext_image_copy_capture_frame_v1_send_transform(
        resource_, static_cast<std::uint32_t>(transform));
    for (const pixman_box32_t &b : clipped.boxes())
      ext_image_copy_capture_frame_v1_send_damage(resource_, b.x1, b.y1,
                                                  b.x2 - b.x1, b.y2 - b.y1);
    ext_image_copy_capture_frame_v1_send_presentation_time(
        resource_, sec >> 32, sec & 0xffffffff, nsec);
    ext_image_copy_capture_frame_v1_send_ready(resource_);
  } else {
    if (waitsForDamage_)
      for (const pixman_box32_t &b : clipped.boxes())
        zwlr_screencopy_frame_v1_send_damage(
            resource_, static_cast<std::uint32_t>(b.x1),
            static_cast<std::uint32_t>(b.y1),
            static_cast<std::uint32_t>(b.x2 - b.x1),
            static_cast<std::uint32_t>(b.y2 - b.y1));
    zwlr_screencopy_frame_v1_send_ready(resource_, sec >> 32, sec & 0xffffffff,
                                        nsec);
  }
}

void CaptureFrame::fail(Failure failure) {
  if (finished_)
    return;
  finished_ = true;
  sourceDestroying_.disconnect();
  if (kind_ == Kind::Ext)
    ext_image_copy_capture_frame_v1_send_failed(
        resource_, static_cast<std::uint32_t>(failure));
  else
    zwlr_screencopy_frame_v1_send_failed(resource_);
  cancelled.emit();
}

struct ImageCaptureProtocol {
  // An ext_image_copy_capture_session_v1.
  struct Session {
    Session(wl_resource *r) : resource(r) {}
    wl_resource *resource;
    CaptureSource *source = nullptr;
    bool paintCursor = false;
    CaptureFrame *frame = nullptr;
    Signal<>::Connection changed, destroying, frameDestroying;

    void sendConstraints() const {
      const CaptureConstraints &c = source->constraints();
      ext_image_copy_capture_session_v1_send_buffer_size(
          resource, static_cast<std::uint32_t>(c.width),
          static_cast<std::uint32_t>(c.height));
      for (const std::uint32_t f : c.shmFormats)
        ext_image_copy_capture_session_v1_send_shm_format(resource,
                                                          shmFormat(f));
      if (c.dmabufDevice) {
        wl_array device;
        wl_array_init(&device);
        *static_cast<dev_t *>(wl_array_add(&device, sizeof(dev_t))) =
            c.dmabufDevice;
        ext_image_copy_capture_session_v1_send_dmabuf_device(resource, &device);
        wl_array_release(&device);
        for (const auto &f : c.dmabufFormats) {
          wl_array modifiers;
          wl_array_init(&modifiers);
          for (const std::uint64_t m : f.modifiers)
            *static_cast<std::uint64_t *>(wl_array_add(&modifiers, sizeof m)) =
                m;
          ext_image_copy_capture_session_v1_send_dmabuf_format(
              resource, f.format, &modifiers);
          wl_array_release(&modifiers);
        }
      }
      ext_image_copy_capture_session_v1_send_done(resource);
    }

    void stop() {
      if (!source)
        return;
      source = nullptr;
      changed.disconnect();
      destroying.disconnect();
      if (frame)
        frame->fail(CaptureFrame::Failure::Stopped);
      if (resource)
        ext_image_copy_capture_session_v1_send_stopped(resource);
    }

    void watch(CaptureSource &s) {
      source = &s;
      changed = s.constraintsChanged.connect([this] {
        sendConstraints();
        if (frame && frame->captured_ && frame->buffer_ &&
            !fits(*frame->buffer_, source->constraints(),
                  source->constraints().width, source->constraints().height, 0))
          frame->fail(CaptureFrame::Failure::BufferConstraints);
      });
      destroying = s.destroying.connect([this] { stop(); });
      sendConstraints();
    }
  };

  static CaptureFrame *frame(wl_resource *resource) {
    return static_cast<CaptureFrame *>(wl_resource_get_user_data(resource));
  }

  static CaptureFrame *makeFrame(CaptureFrame::Kind kind, wl_client *client,
                                 wl_resource *parent, const wl_interface *iface,
                                 const void *impl, std::uint32_t id) {
    wl_resource *r =
        wl_resource_create(client, iface, wl_resource_get_version(parent), id);
    if (!r) {
      wl_client_post_no_memory(client);
      return nullptr;
    }
    auto *f = new CaptureFrame(kind, r);
    wl_resource_set_implementation(r, impl, f,
                                   [](wl_resource *res) { delete frame(res); });
    return f;
  }

  // The frame's source; a captured frame fails when it goes.
  static void setSource(CaptureFrame &f, CaptureSource *source) {
    f.source_ = source;
    if (source)
      f.sourceDestroying_ = source->destroying.connect([&f] {
        f.source_ = nullptr;
        if (f.captured_)
          f.fail(CaptureFrame::Failure::Stopped);
      });
  }

  // Asks the source to fill `f`.
  static void request(CaptureFrame &f) {
    f.captured_ = true;
    f.source_->frameRequested.emit(f);
  }

  // ext_image_copy_capture_frame_v1.
  static constexpr struct ext_image_copy_capture_frame_v1_interface kExtFrame = {
      .destroy = destroyResource,
      .attach_buffer =
          [](wl_client *, wl_resource *r, wl_resource *buffer) {
            CaptureFrame *f = frame(r);
            if (f->captured_) {
              wl_resource_post_error(
                  r, EXT_IMAGE_COPY_CAPTURE_FRAME_V1_ERROR_ALREADY_CAPTURED,
                  "the frame is captured");
              return;
            }
            f->buffer_ = clientBuffer(buffer);
            f->attached_ = true;
          },
      .damage_buffer =
          [](wl_client *, wl_resource *r, std::int32_t x, std::int32_t y,
             std::int32_t width, std::int32_t height) {
            CaptureFrame *f = frame(r);
            if (f->captured_) {
              wl_resource_post_error(
                  r, EXT_IMAGE_COPY_CAPTURE_FRAME_V1_ERROR_ALREADY_CAPTURED,
                  "the frame is captured");
            } else if (x < 0 || y < 0 || width <= 0 || height <= 0) {
              wl_resource_post_error(
                  r,
                  EXT_IMAGE_COPY_CAPTURE_FRAME_V1_ERROR_INVALID_BUFFER_DAMAGE,
                  "invalid damage");
            } else {
              f->bufferDamage_.add(Rect(x, y, width, height));
            }
          },
      .capture =
          [](wl_client *, wl_resource *r) {
            CaptureFrame *f = frame(r);
            if (f->captured_) {
              wl_resource_post_error(
                  r, EXT_IMAGE_COPY_CAPTURE_FRAME_V1_ERROR_ALREADY_CAPTURED,
                  "the frame is captured");
              return;
            }
            if (!f->attached_) {
              wl_resource_post_error(
                  r, EXT_IMAGE_COPY_CAPTURE_FRAME_V1_ERROR_NO_BUFFER,
                  "no buffer attached");
              return;
            }
            CaptureSource *source = f->source_;
            if (!source || f->finished_) {
              f->captured_ = true;
              f->fail(CaptureFrame::Failure::Stopped);
              return;
            }
            const CaptureConstraints &c = source->constraints();
            if (!f->buffer_ || !fits(*f->buffer_, c, c.width, c.height, 0)) {
              f->captured_ = true;
              f->fail(CaptureFrame::Failure::BufferConstraints);
              return;
            }
            f->region_ = Rect(0, 0, c.width, c.height);
            request(*f);
          },
  };

  static Session *session(wl_resource *r) {
    return static_cast<Session *>(wl_resource_get_user_data(r));
  }

  static constexpr struct ext_image_copy_capture_session_v1_interface kSession =
      {
          .create_frame =
              [](wl_client *client, wl_resource *r, std::uint32_t id) {
                Session *s = session(r);
                if (s->frame) {
                  wl_resource_post_error(
                      r,
                      EXT_IMAGE_COPY_CAPTURE_SESSION_V1_ERROR_DUPLICATE_FRAME,
                      "the session has a frame");
                  return;
                }
                CaptureFrame *f = makeFrame(
                    CaptureFrame::Kind::Ext, client, r,
                    &ext_image_copy_capture_frame_v1_interface, &kExtFrame, id);
                if (!f)
                  return;
                setSource(*f, s->source);
                f->paintCursor_ = s->paintCursor;
                s->frame = f;
                s->frameDestroying = f->gone_.connect([s] {
                  s->frame = nullptr;
                  s->frameDestroying.disconnect();
                });
              },
          .destroy = destroyResource,
  };

  static void createSession(wl_client *client, wl_resource *manager,
                            std::uint32_t id, CaptureSource *source,
                            bool paintCursor) {
    wl_resource *r =
        wl_resource_create(client, &ext_image_copy_capture_session_v1_interface,
                           wl_resource_get_version(manager), id);
    if (!r) {
      wl_client_post_no_memory(client);
      return;
    }
    auto *s = new Session(r);
    s->paintCursor = paintCursor;
    wl_resource_set_implementation(r, &kSession, s, [](wl_resource *res) {
      Session *dead = session(res);
      dead->resource = nullptr;
      dead->stop();
      delete dead;
    });
    if (source)
      s->watch(*source);
    else
      ext_image_copy_capture_session_v1_send_stopped(r);
  }

  static constexpr struct ext_image_copy_capture_cursor_session_v1_interface
      kCursorSession = {
          .destroy = destroyResource,
          .get_capture_session =
              [](wl_client *client, wl_resource *r, std::uint32_t id) {
                createSession(client, r, id, nullptr, false);
              },
  };

  static constexpr struct ext_image_copy_capture_manager_v1_interface
      kCopyManager = {
          .create_session =
              [](wl_client *client, wl_resource *r, std::uint32_t id,
                 wl_resource *source, std::uint32_t options) {
                if (options &
                    ~EXT_IMAGE_COPY_CAPTURE_MANAGER_V1_OPTIONS_PAINT_CURSORS) {
                  wl_resource_post_error(
                      r, EXT_IMAGE_COPY_CAPTURE_MANAGER_V1_ERROR_INVALID_OPTION,
                      "unknown options");
                  return;
                }
                createSession(
                    client, r, id, sourceRef(source)->source,
                    options &
                        EXT_IMAGE_COPY_CAPTURE_MANAGER_V1_OPTIONS_PAINT_CURSORS);
              },
          .create_pointer_cursor_session =
              [](wl_client *client, wl_resource *r, std::uint32_t id,
                 wl_resource *, wl_resource *) {
                wl_resource *c = wl_resource_create(
                    client, &ext_image_copy_capture_cursor_session_v1_interface,
                    wl_resource_get_version(r), id);
                if (!c) {
                  wl_client_post_no_memory(client);
                  return;
                }
                wl_resource_set_implementation(c, &kCursorSession, nullptr,
                                               nullptr);
              },
          .destroy = destroyResource,
  };

  // ext_image_capture_source_v1.
  static constexpr struct ext_image_capture_source_v1_interface kSource = {
      .destroy = destroyResource,
  };

  static void createSource(wl_client *client, wl_resource *manager,
                           std::uint32_t id, CaptureSource *source) {
    wl_resource *r =
        wl_resource_create(client, &ext_image_capture_source_v1_interface,
                           wl_resource_get_version(manager), id);
    if (!r) {
      wl_client_post_no_memory(client);
      return;
    }
    auto *ref = new SourceRef{source, {}};
    if (source)
      ref->destroying =
          source->destroying.connect([ref] { ref->source = nullptr; });
    wl_resource_set_implementation(
        r, &kSource, ref, [](wl_resource *res) { delete sourceRef(res); });
  }

  static ImageCapture *owner(wl_resource *r) {
    return static_cast<ImageCapture *>(wl_resource_get_user_data(r));
  }

  static constexpr struct ext_output_image_capture_source_manager_v1_interface
      kOutputSources = {
          .create_source =
              [](wl_client *client, wl_resource *r, std::uint32_t id,
                 wl_resource *output) {
                ImageCapture *o = owner(r);
                OutputGlobal *g = OutputGlobal::from(output);
                createSource(client, r, id,
                             o && g ? o->sources_.output(*g) : nullptr);
              },
          .destroy = destroyResource,
  };

  static constexpr struct
      ext_foreign_toplevel_image_capture_source_manager_v1_interface
          kToplevelSources = {
              .create_source =
                  [](wl_client *client, wl_resource *r, std::uint32_t id,
                     wl_resource *handle) {
                    ImageCapture *o = owner(r);
                    ForeignToplevel *t = ForeignToplevel::fromExtHandle(handle);
                    createSource(client, r, id,
                                 o && t ? o->sources_.toplevel(*t) : nullptr);
                  },
              .destroy = destroyResource,
  };

  // zwlr_screencopy_frame_v1.
  static void copy(wl_resource *r, wl_resource *buffer, bool withDamage) {
    CaptureFrame *f = frame(r);
    if (f->captured_) {
      wl_resource_post_error(r, ZWLR_SCREENCOPY_FRAME_V1_ERROR_ALREADY_USED,
                             "the frame is used");
      return;
    }
    CaptureSource *source = f->source_;
    if (!source) {
      f->captured_ = true;
      f->fail();
      return;
    }
    f->buffer_ = clientBuffer(buffer);
    const int width = f->region_.width(), height = f->region_.height();
    const CaptureConstraints &c = source->constraints();
    const std::uint32_t shm = c.shmFormats.empty() ? 0 : c.shmFormats.front();
    if (!f->buffer_ ||
        !fits(*f->buffer_, c, width, height, strideOf(shm, width))) {
      wl_resource_post_error(r, ZWLR_SCREENCOPY_FRAME_V1_ERROR_INVALID_BUFFER,
                             "invalid buffer");
      return;
    }
    f->waitsForDamage_ = withDamage;
    zwlr_screencopy_frame_v1_send_flags(r, 0);
    request(*f);
  }

  static constexpr struct zwlr_screencopy_frame_v1_interface kWlrFrame = {
      .copy = [](wl_client *, wl_resource *r,
                 wl_resource *buffer) { copy(r, buffer, false); },
      .destroy = destroyResource,
      .copy_with_damage = [](wl_client *, wl_resource *r,
                             wl_resource *buffer) { copy(r, buffer, true); },
  };

  static void captureOutput(wl_client *client, wl_resource *r, std::uint32_t id,
                            std::int32_t cursor, wl_resource *output,
                            const Rect *logical) {
    CaptureFrame *f =
        makeFrame(CaptureFrame::Kind::Wlr, client, r,
                  &zwlr_screencopy_frame_v1_interface, &kWlrFrame, id);
    if (!f)
      return;
    f->paintCursor_ = cursor != 0;
    ImageCapture *o = owner(r);
    OutputGlobal *g = OutputGlobal::from(output);
    CaptureSource *source = o && g ? o->sources_.output(*g) : nullptr;
    if (!source) {
      f->captured_ = true;
      f->fail();
      return;
    }
    const CaptureConstraints &c = source->constraints();
    Rect region(0, 0, c.width, c.height);
    if (logical) {
      // Logical output coordinates to source pixels.
      const OutputInfo &info = g->info();
      const double scale =
          info.logicalWidth > 0 ? double(c.width) / info.logicalWidth : 1.0;
      const int x0 = static_cast<int>(std::floor(logical->x() * scale));
      const int y0 = static_cast<int>(std::floor(logical->y() * scale));
      const int x1 = static_cast<int>(
          std::ceil((logical->x() + logical->width()) * scale));
      const int y1 = static_cast<int>(
          std::ceil((logical->y() + logical->height()) * scale));
      const int cx0 = std::max(x0, 0), cy0 = std::max(y0, 0);
      const int cx1 = std::min(x1, c.width), cy1 = std::min(y1, c.height);
      if (cx1 <= cx0 || cy1 <= cy0) {
        f->captured_ = true;
        f->fail();
        return;
      }
      region = Rect(cx0, cy0, cx1 - cx0, cy1 - cy0);
    }
    f->region_ = region;
    setSource(*f, source);
    const auto width = static_cast<std::uint32_t>(region.width());
    const auto height = static_cast<std::uint32_t>(region.height());
    if (!c.shmFormats.empty()) {
      const std::uint32_t shm = c.shmFormats.front();
      zwlr_screencopy_frame_v1_send_buffer(
          f->resource_, shmFormat(shm), width, height,
          static_cast<std::uint32_t>(strideOf(shm, region.width())));
    }
    if (wl_resource_get_version(f->resource_) >= 3) {
      if (c.dmabufDevice && !c.dmabufFormats.empty())
        zwlr_screencopy_frame_v1_send_linux_dmabuf(
            f->resource_, c.dmabufFormats.front().format, width, height);
      zwlr_screencopy_frame_v1_send_buffer_done(f->resource_);
    }
  }

  static constexpr struct zwlr_screencopy_manager_v1_interface kScreencopy = {
      .capture_output =
          [](wl_client *client, wl_resource *r, std::uint32_t id,
             std::int32_t cursor, wl_resource *output) {
            captureOutput(client, r, id, cursor, output, nullptr);
          },
      .capture_output_region =
          [](wl_client *client, wl_resource *r, std::uint32_t id,
             std::int32_t cursor, wl_resource *output, std::int32_t x,
             std::int32_t y, std::int32_t width, std::int32_t height) {
            const Rect logical(x, y, width, height);
            captureOutput(client, r, id, cursor, output, &logical);
          },
      .destroy = destroyResource,
  };

  struct Global {
    const wl_interface *iface;
    int version;
    const void *impl;
  };

  template <const Global &G>
  static void bind(wl_client *client, void *data, std::uint32_t version,
                   std::uint32_t id) {
    auto *o = static_cast<ImageCapture *>(data);
    wl_resource *r =
        wl_resource_create(client, G.iface, static_cast<int>(version), id);
    if (!r) {
      wl_client_post_no_memory(client);
      return;
    }
    wl_resource_set_implementation(r, G.impl, o, unlink);
    wl_list_insert(&o->resources_, wl_resource_get_link(r));
  }

  static constexpr Global kOutputGlobal{
      &ext_output_image_capture_source_manager_v1_interface, 1,
      &kOutputSources};
  static constexpr Global kToplevelGlobal{
      &ext_foreign_toplevel_image_capture_source_manager_v1_interface, 1,
      &kToplevelSources};
  static constexpr Global kCopyGlobal{
      &ext_image_copy_capture_manager_v1_interface, 1, &kCopyManager};
  static constexpr Global kScreencopyGlobal{
      &zwlr_screencopy_manager_v1_interface, 3, &kScreencopy};
};

std::unique_ptr<ImageCapture> ImageCapture::create(Display &display,
                                                   Sources sources) {
  using P = ImageCaptureProtocol;
  std::unique_ptr<ImageCapture> self(new ImageCapture(std::move(sources)));
  wl_list_init(&self->resources_);
  auto add = [&](const P::Global &g, wl_global_bind_func_t bind) {
    if (wl_global *global = wl_global_create(display.native(), g.iface,
                                             g.version, self.get(), bind))
      self->globals_.push_back(global);
    else
      self->globals_.push_back(nullptr);
  };
  add(P::kOutputGlobal, P::bind<P::kOutputGlobal>);
  add(P::kCopyGlobal, P::bind<P::kCopyGlobal>);
  add(P::kScreencopyGlobal, P::bind<P::kScreencopyGlobal>);
  if (self->sources_.toplevel)
    add(P::kToplevelGlobal, P::bind<P::kToplevelGlobal>);
  if (std::ranges::find(self->globals_, nullptr) != self->globals_.end())
    return nullptr;
  return self;
}

ImageCapture::~ImageCapture() {
  detach(&resources_);
  for (wl_global *global : globals_)
    if (global)
      wl_global_destroy(global);
}

} // namespace kwx::wayland
