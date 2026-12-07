#include "krakenwx/wayland/server/protocols/SinglePixelBuffer.hpp"

#include "krakenwx/wayland/server/ClientBuffer.hpp"

#include "single-pixel-buffer-v1-protocol.h"

#include <wayland-server-protocol.h>

#include <limits>

namespace kwx::wayland {

namespace {

const struct wl_buffer_interface kBuffer = {
    .destroy = [](wl_client *,
                  wl_resource *resource) { wl_resource_destroy(resource); },
};

const struct wp_single_pixel_buffer_manager_v1_interface kManager = {
    .destroy = [](wl_client *,
                  wl_resource *resource) { wl_resource_destroy(resource); },
    .create_u32_rgba_buffer =
        [](wl_client *client, wl_resource *, std::uint32_t id, std::uint32_t r,
           std::uint32_t g, std::uint32_t b, std::uint32_t a) {
          wl_resource *buffer =
              wl_resource_create(client, &wl_buffer_interface, 1, id);
          if (!buffer) {
            wl_client_post_no_memory(client);
            return;
          }
          wl_resource_set_implementation(buffer, &kBuffer, nullptr, nullptr);
          constexpr double kMax = std::numeric_limits<std::uint32_t>::max();
          auto channel = [](std::uint32_t value) {
            return static_cast<float>(value / kMax);
          };
          attachClientBuffer(
              buffer, gfx::SolidBuffer::create(
                          {channel(r), channel(g), channel(b), channel(a)}));
        },
};

} // namespace

std::unique_ptr<SinglePixelBuffer> SinglePixelBuffer::create(Display &display) {
  std::unique_ptr<SinglePixelBuffer> manager(new SinglePixelBuffer);
  manager->global_ = wl_global_create(
      display.native(), &wp_single_pixel_buffer_manager_v1_interface, 1,
      nullptr,
      [](wl_client *client, void *, std::uint32_t version, std::uint32_t id) {
        wl_resource *resource = wl_resource_create(
            client, &wp_single_pixel_buffer_manager_v1_interface,
            static_cast<int>(version), id);
        if (!resource) {
          wl_client_post_no_memory(client);
          return;
        }
        wl_resource_set_implementation(resource, &kManager, nullptr, nullptr);
      });
  return manager->global_ ? std::move(manager) : nullptr;
}

SinglePixelBuffer::~SinglePixelBuffer() { wl_global_destroy(global_); }

} // namespace kwx::wayland
