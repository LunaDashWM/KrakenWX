#include "krakenwx/wayland/seat/CursorShape.hpp"

#include "krakenwx/wayland/seat/Seat.hpp"

#include "wayland/Resources.hpp"

#include "cursor-shape-v1-protocol.h"

#include <array>

namespace kwx::wayland {

namespace {

constexpr std::array<const char *, 37> kNames = {
    nullptr,         "default",    "context-menu", "help",        "pointer",
    "progress",      "wait",       "cell",         "crosshair",   "text",
    "vertical-text", "alias",      "copy",         "move",        "no-drop",
    "not-allowed",   "grab",       "grabbing",     "e-resize",    "n-resize",
    "ne-resize",     "nw-resize",  "s-resize",     "se-resize",   "sw-resize",
    "w-resize",      "ew-resize",  "ns-resize",    "nesw-resize", "nwse-resize",
    "col-resize",    "row-resize", "all-scroll",   "zoom-in",     "zoom-out",
    "dnd-ask",       "all-resize"};

// The pointer a device follows; inert once the pointer or manager goes.
struct Device {
  CursorShapeManager *manager;
  wl_resource *pointer;
  wl_listener pointerDestroyed;
};

Device *device(wl_resource *resource) {
  return static_cast<Device *>(wl_resource_get_user_data(resource));
}

} // namespace

const char *CursorShapeManager::name(Shape shape) {
  return shape < kNames.size() ? kNames[shape] : nullptr;
}

struct CursorShapeProtocol {
  static void forget(Device *d) {
    if (d->pointer) {
      wl_list_remove(&d->pointerDestroyed.link);
      d->pointer = nullptr;
    }
  }

  static constexpr struct wp_cursor_shape_device_v1_interface kDevice = {
      .destroy = destroyResource,
      .set_shape =
          [](wl_client *client, wl_resource *resource, std::uint32_t serial,
             std::uint32_t shape) {
            const std::uint32_t last =
                wl_resource_get_version(resource) >= 2
                    ? WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_ALL_RESIZE
                    : WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_ZOOM_OUT;
            if (shape == 0 || shape > last) {
              wl_resource_post_error(
                  resource, WP_CURSOR_SHAPE_DEVICE_V1_ERROR_INVALID_SHAPE,
                  "invalid shape %u", shape);
              return;
            }
            Device *d = device(resource);
            if (!d || !d->pointer || !d->manager)
              return;
            Seat *seat = Seat::fromPointer(d->pointer);
            if (seat && seat->validatePointerEnter(client, serial))
              d->manager->requestShape.emit({*seat, client, shape});
          },
  };

  static void create(wl_client *client, wl_resource *resource, std::uint32_t id,
                     wl_resource *pointer) {
    wl_resource *r =
        wl_resource_create(client, &wp_cursor_shape_device_v1_interface,
                           wl_resource_get_version(resource), id);
    if (!r) {
      wl_client_post_no_memory(client);
      return;
    }
    auto *manager =
        static_cast<CursorShapeManager *>(wl_resource_get_user_data(resource));
    auto *d = new Device{manager, pointer, {}};
    if (pointer) {
      d->pointerDestroyed.notify = [](wl_listener *listener, void *) {
        Device *dev = wl_container_of(listener, dev, pointerDestroyed);
        forget(dev);
      };
      wl_resource_add_destroy_listener(pointer, &d->pointerDestroyed);
    }
    wl_resource_set_implementation(r, &kDevice, d, [](wl_resource *res) {
      Device *dev = device(res);
      unlink(res);
      forget(dev);
      delete dev;
    });
    if (manager)
      wl_list_insert(&manager->devices_, wl_resource_get_link(r));
    else
      wl_list_init(wl_resource_get_link(r));
  }

  static constexpr struct wp_cursor_shape_manager_v1_interface kManager = {
      .destroy = destroyResource,
      .get_pointer =
          [](wl_client *client, wl_resource *resource, std::uint32_t id,
             wl_resource *pointer) { create(client, resource, id, pointer); },
      .get_tablet_tool_v2 =
          [](wl_client *client, wl_resource *resource, std::uint32_t id,
             wl_resource *) { create(client, resource, id, nullptr); },
  };
};

std::unique_ptr<CursorShapeManager>
CursorShapeManager::create(Display &display) {
  std::unique_ptr<CursorShapeManager> self(new CursorShapeManager);
  wl_list_init(&self->resources_);
  wl_list_init(&self->devices_);
  self->global_ = wl_global_create(
      display.native(), &wp_cursor_shape_manager_v1_interface, 2, self.get(),
      [](wl_client *client, void *data, std::uint32_t version,
         std::uint32_t id) {
        wl_resource *resource =
            wl_resource_create(client, &wp_cursor_shape_manager_v1_interface,
                               static_cast<int>(version), id);
        if (!resource) {
          wl_client_post_no_memory(client);
          return;
        }
        wl_resource_set_implementation(resource, &CursorShapeProtocol::kManager,
                                       data, unlink);
        wl_list_insert(&static_cast<CursorShapeManager *>(data)->resources_,
                       wl_resource_get_link(resource));
      });
  return self->global_ ? std::move(self) : nullptr;
}

CursorShapeManager::~CursorShapeManager() {
  detach(&resources_);
  wl_resource *resource, *next;
  wl_resource_for_each_safe(resource, next, &devices_) {
    if (Device *d = device(resource))
      d->manager = nullptr;
    wl_list_remove(wl_resource_get_link(resource));
    wl_list_init(wl_resource_get_link(resource));
  }
  wl_global_destroy(global_);
}

} // namespace kwx::wayland
