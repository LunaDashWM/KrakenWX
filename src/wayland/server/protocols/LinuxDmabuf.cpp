#include "krakenwx/wayland/server/protocols/LinuxDmabuf.hpp"

#include "krakenwx/wayland/server/ClientBuffer.hpp"

#include "linux-dmabuf-v1-protocol.h"

#include <drm_fourcc.h>
#include <wayland-server-protocol.h>

#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <bit>
#include <cstring>
#include <limits>
#include <vector>

namespace kwx::wayland {

namespace {

constexpr std::uint32_t kVersion = 5;

struct TableEntry {
  std::uint32_t format;
  std::uint32_t padding;
  std::uint64_t modifier;
};
static_assert(sizeof(TableEntry) == 16);

struct Params {
  LinuxDmabuf *owner;
  gfx::Dmabuf dmabuf;
  std::uint32_t planes = 0;
  bool used = false;
};

void destroyResource(wl_client *, wl_resource *resource) {
  wl_resource_destroy(resource);
}

const struct wl_buffer_interface kBuffer = {.destroy = destroyResource};

const struct zwp_linux_dmabuf_feedback_v1_interface kFeedback = {
    .destroy = destroyResource,
};

} // namespace

struct LinuxDmabufProtocol {
  static LinuxDmabuf *self(wl_resource *resource) {
    return static_cast<LinuxDmabuf *>(wl_resource_get_user_data(resource));
  }

  // Validates and imports; posts an error (immediate) or returns nullptr.
  static std::shared_ptr<gfx::Buffer>
  build(LinuxDmabuf &dmabuf, wl_resource *resource, Params &params,
        std::int32_t width, std::int32_t height, std::uint32_t format,
        std::uint32_t flags) {
    if (params.used) {
      wl_resource_post_error(resource,
                             ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_ALREADY_USED,
                             "params already used");
      return nullptr;
    }
    params.used = true;
    gfx::Dmabuf &attributes = params.dmabuf;
    const int count = std::countr_one(params.planes);
    if (count == 0 || params.planes != (1u << count) - 1) {
      wl_resource_post_error(resource,
                             ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INCOMPLETE,
                             "planes missing");
      return nullptr;
    }
    if (width <= 0 || height <= 0) {
      wl_resource_post_error(
          resource, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INVALID_DIMENSIONS,
          "invalid size %dx%d", width, height);
      return nullptr;
    }
    if (!dmabuf.formats_.contains(format, attributes.modifier)) {
      wl_resource_post_error(resource,
                             ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INVALID_FORMAT,
                             "unsupported format 0x%08x", format);
      return nullptr;
    }
    for (int i = 0; i < count; ++i) {
      const auto &plane = attributes.planes[static_cast<std::size_t>(i)];
      const std::uint64_t end =
          static_cast<std::uint64_t>(plane.offset) +
          static_cast<std::uint64_t>(plane.stride) *
              static_cast<std::uint64_t>(i == 0 ? height : 1);
      const off_t size = lseek(plane.fd.get(), 0, SEEK_END);
      if (end > std::numeric_limits<std::uint32_t>::max() ||
          (size >= 0 && end > static_cast<std::uint64_t>(size))) {
        wl_resource_post_error(resource,
                               ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_OUT_OF_BOUNDS,
                               "plane %d beyond its buffer", i);
        return nullptr;
      }
    }
    if (flags != 0)
      return nullptr;
    attributes.width = width;
    attributes.height = height;
    attributes.format = format;
    attributes.planeCount = count;
    std::shared_ptr<gfx::Buffer> buffer =
        gfx::DmabufBuffer::create(std::move(attributes));
    if (!buffer || (dmabuf.check_ && !dmabuf.check_(buffer)))
      return nullptr;
    return buffer;
  }

  static wl_resource *bufferResource(wl_client *client, std::uint32_t id,
                                     std::shared_ptr<gfx::Buffer> buffer) {
    wl_resource *resource =
        wl_resource_create(client, &wl_buffer_interface, 1, id);
    if (!resource) {
      wl_client_post_no_memory(client);
      return nullptr;
    }
    wl_resource_set_implementation(resource, &kBuffer, nullptr, nullptr);
    attachClientBuffer(resource, std::move(buffer));
    return resource;
  }

  static Params &params(wl_resource *resource) {
    return *static_cast<Params *>(wl_resource_get_user_data(resource));
  }

  static constexpr struct zwp_linux_buffer_params_v1_interface kParams = {
      .destroy = destroyResource,
      .add =
          [](wl_client *, wl_resource *resource, std::int32_t fd,
             std::uint32_t plane, std::uint32_t offset, std::uint32_t stride,
             std::uint32_t modifierHigh, std::uint32_t modifierLow) {
            UniqueFd owned(fd);
            Params &p = params(resource);
            const std::uint64_t modifier =
                static_cast<std::uint64_t>(modifierHigh) << 32 | modifierLow;
            if (p.used) {
              wl_resource_post_error(
                  resource, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_ALREADY_USED,
                  "params already used");
              return;
            }
            if (plane >= 4) {
              wl_resource_post_error(resource,
                                     ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_PLANE_IDX,
                                     "plane %u out of range", plane);
              return;
            }
            if (p.planes & (1u << plane)) {
              wl_resource_post_error(resource,
                                     ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_PLANE_SET,
                                     "plane %u already set", plane);
              return;
            }
            if (p.planes && p.dmabuf.modifier != modifier) {
              wl_resource_post_error(
                  resource, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INVALID_FORMAT,
                  "planes with different modifiers");
              return;
            }
            p.planes |= 1u << plane;
            p.dmabuf.modifier = modifier;
            p.dmabuf.planes[plane] = {std::move(owned), offset, stride};
          },
      .create =
          [](wl_client *client, wl_resource *resource, std::int32_t width,
             std::int32_t height, std::uint32_t format, std::uint32_t flags) {
            Params &p = params(resource);
            auto buffer =
                build(*p.owner, resource, p, width, height, format, flags);
            if (wl_resource *created =
                    buffer ? bufferResource(client, 0, std::move(buffer))
                           : nullptr)
              zwp_linux_buffer_params_v1_send_created(resource, created);
            else
              zwp_linux_buffer_params_v1_send_failed(resource);
          },
      .create_immed =
          [](wl_client *client, wl_resource *resource, std::uint32_t id,
             std::int32_t width, std::int32_t height, std::uint32_t format,
             std::uint32_t flags) {
            Params &p = params(resource);
            auto buffer =
                build(*p.owner, resource, p, width, height, format, flags);
            if (buffer)
              bufferResource(client, id, std::move(buffer));
            else
              wl_resource_post_error(
                  resource, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INVALID_WL_BUFFER,
                  "cannot import the buffer");
          },
#ifdef ZWP_LINUX_BUFFER_PARAMS_V1_SET_SAMPLING_DEVICE_SINCE_VERSION
      .set_sampling_device = nullptr,
#endif
  };

  static void sendFeedback(LinuxDmabuf &dmabuf, wl_resource *feedback) {
    zwp_linux_dmabuf_feedback_v1_send_format_table(
        feedback, dmabuf.table_.get(),
        static_cast<std::uint32_t>(dmabuf.tableSize_));
    wl_array device;
    wl_array_init(&device);
    std::memcpy(wl_array_add(&device, sizeof dmabuf.device_), &dmabuf.device_,
                sizeof dmabuf.device_);
    zwp_linux_dmabuf_feedback_v1_send_main_device(feedback, &device);
    zwp_linux_dmabuf_feedback_v1_send_tranche_target_device(feedback, &device);
    wl_array_release(&device);
    wl_array indices;
    wl_array_init(&indices);
    const auto count =
        static_cast<std::uint16_t>(dmabuf.tableSize_ / sizeof(TableEntry));
    for (std::uint16_t i = 0; i < count; ++i)
      *static_cast<std::uint16_t *>(wl_array_add(&indices, sizeof i)) = i;
    zwp_linux_dmabuf_feedback_v1_send_tranche_formats(feedback, &indices);
    wl_array_release(&indices);
    zwp_linux_dmabuf_feedback_v1_send_tranche_flags(feedback, 0);
    zwp_linux_dmabuf_feedback_v1_send_tranche_done(feedback);
    zwp_linux_dmabuf_feedback_v1_send_done(feedback);
  }

  static void feedback(wl_client *client, wl_resource *resource,
                       std::uint32_t id) {
    wl_resource *feedback =
        wl_resource_create(client, &zwp_linux_dmabuf_feedback_v1_interface,
                           wl_resource_get_version(resource), id);
    if (!feedback) {
      wl_client_post_no_memory(client);
      return;
    }
    wl_resource_set_implementation(feedback, &kFeedback, nullptr, nullptr);
    sendFeedback(*self(resource), feedback);
  }

  static constexpr struct zwp_linux_dmabuf_v1_interface kDmabuf = {
      .destroy = destroyResource,
      .create_params =
          [](wl_client *client, wl_resource *resource, std::uint32_t id) {
            wl_resource *params = wl_resource_create(
                client, &zwp_linux_buffer_params_v1_interface,
                wl_resource_get_version(resource), id);
            if (!params) {
              wl_client_post_no_memory(client);
              return;
            }
            wl_resource_set_implementation(
                params, &kParams, new Params{self(resource), {}},
                [](wl_resource *r) {
                  delete static_cast<Params *>(wl_resource_get_user_data(r));
                });
          },
      .get_default_feedback = feedback,
      .get_surface_feedback =
          [](wl_client *client, wl_resource *resource, std::uint32_t id,
             wl_resource *) { feedback(client, resource, id); },
  };
};

std::unique_ptr<LinuxDmabuf> LinuxDmabuf::create(Display &display, dev_t device,
                                                 const gfx::FormatSet &formats,
                                                 Check check) {
  std::unique_ptr<LinuxDmabuf> dmabuf(new LinuxDmabuf);
  dmabuf->device_ = device;
  dmabuf->formats_ = formats;
  dmabuf->check_ = std::move(check);

  std::vector<TableEntry> table;
  for (const auto &format : formats.formats())
    for (const std::uint64_t modifier : format.modifiers)
      table.push_back({format.fourcc, 0, modifier});
  if (table.size() > std::numeric_limits<std::uint16_t>::max())
    table.resize(std::numeric_limits<std::uint16_t>::max());
  dmabuf->tableSize_ = table.size() * sizeof(TableEntry);
  // Clients map it read-only; sealed so nobody can change it.
  dmabuf->table_ = UniqueFd(
      memfd_create("krakenwx-dmabuf-formats", MFD_CLOEXEC | MFD_ALLOW_SEALING));
  if (!dmabuf->table_ ||
      write(dmabuf->table_.get(), table.data(), dmabuf->tableSize_) !=
          static_cast<ssize_t>(dmabuf->tableSize_) ||
      fcntl(dmabuf->table_.get(), F_ADD_SEALS,
            F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE | F_SEAL_SEAL) != 0)
    return nullptr;

  dmabuf->global_ = wl_global_create(
      display.native(), &zwp_linux_dmabuf_v1_interface, kVersion, dmabuf.get(),
      [](wl_client *client, void *data, std::uint32_t version,
         std::uint32_t id) {
        auto *self = static_cast<LinuxDmabuf *>(data);
        wl_resource *resource =
            wl_resource_create(client, &zwp_linux_dmabuf_v1_interface,
                               static_cast<int>(version), id);
        if (!resource) {
          wl_client_post_no_memory(client);
          return;
        }
        wl_resource_set_implementation(resource, &LinuxDmabufProtocol::kDmabuf,
                                       self, nullptr);
        // Before feedback, formats were announced on bind.
        if (version >= ZWP_LINUX_DMABUF_V1_GET_DEFAULT_FEEDBACK_SINCE_VERSION)
          return;
        for (const auto &format : self->formats_.formats())
          for (const std::uint64_t modifier : format.modifiers) {
            if (version >= ZWP_LINUX_DMABUF_V1_MODIFIER_SINCE_VERSION)
              zwp_linux_dmabuf_v1_send_modifier(
                  resource, format.fourcc,
                  static_cast<std::uint32_t>(modifier >> 32),
                  static_cast<std::uint32_t>(modifier));
            else if (modifier == DRM_FORMAT_MOD_INVALID)
              zwp_linux_dmabuf_v1_send_format(resource, format.fourcc);
          }
      });
  return dmabuf->global_ ? std::move(dmabuf) : nullptr;
}

LinuxDmabuf::~LinuxDmabuf() { wl_global_destroy(global_); }

} // namespace kwx::wayland
