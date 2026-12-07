#include "krakenwx/wayland/server/ClientBuffer.hpp"

#include <drm_fourcc.h>
#include <wayland-server-core.h>
#include <wayland-server-protocol.h>

namespace kwx::wayland {

namespace {

// wl_shm memory, readable while its resource lives.
class ShmBuffer final : public gfx::Buffer {
public:
  explicit ShmBuffer(wl_shm_buffer *shm)
      : Buffer(wl_shm_buffer_get_width(shm), wl_shm_buffer_get_height(shm)),
        shm_(shm), stride_(wl_shm_buffer_get_stride(shm)) {
    const std::uint32_t format = wl_shm_buffer_get_format(shm);
    format_ = format == WL_SHM_FORMAT_ARGB8888   ? DRM_FORMAT_ARGB8888
              : format == WL_SHM_FORMAT_XRGB8888 ? DRM_FORMAT_XRGB8888
                                                 : format;
  }

  std::optional<gfx::Pixels> beginAccess() override {
    if (!shm_)
      return std::nullopt;
    wl_shm_buffer_begin_access(shm_);
    return gfx::Pixels{wl_shm_buffer_get_data(shm_), format_, stride_};
  }
  void endAccess() override {
    if (shm_)
      wl_shm_buffer_end_access(shm_);
  }
  void detach() { shm_ = nullptr; }

private:
  wl_shm_buffer *shm_;
  std::uint32_t format_;
  int stride_;
};

// Kept with the resource through its destroy listener.
struct Attachment {
  wl_listener destroy;
  wl_resource *resource;
  std::shared_ptr<gfx::Buffer> buffer;
  Signal<>::Connection released;
};

void destroyed(wl_listener *listener, void *) {
  Attachment *attachment = wl_container_of(listener, attachment, destroy);
  if (auto *shm = dynamic_cast<ShmBuffer *>(attachment->buffer.get()))
    shm->detach();
  wl_list_remove(&attachment->destroy.link);
  delete attachment;
}

Attachment *attach(wl_resource *resource, std::shared_ptr<gfx::Buffer> buffer) {
  auto *attachment = new Attachment{{}, resource, std::move(buffer), {}};
  attachment->released = attachment->buffer->released.connect(
      [resource] { wl_buffer_send_release(resource); });
  attachment->destroy.notify = destroyed;
  wl_resource_add_destroy_listener(resource, &attachment->destroy);
  return attachment;
}

} // namespace

std::shared_ptr<gfx::Buffer> clientBuffer(wl_resource *resource) {
  if (wl_listener *listener =
          wl_resource_get_destroy_listener(resource, destroyed)) {
    Attachment *attachment = wl_container_of(listener, attachment, destroy);
    return attachment->buffer;
  }
  if (wl_shm_buffer *shm = wl_shm_buffer_get(resource))
    return attach(resource, std::make_shared<ShmBuffer>(shm))->buffer;
  return nullptr;
}

void attachClientBuffer(wl_resource *resource,
                        std::shared_ptr<gfx::Buffer> buffer) {
  attach(resource, std::move(buffer));
}

} // namespace kwx::wayland
