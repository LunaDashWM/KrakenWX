#include "krakenwx/wayland/server/protocols/XdgOutput.hpp"

#include "krakenwx/wayland/server/OutputGlobal.hpp"

#include "xdg-output-unstable-v1-protocol.h"

namespace kwx::wayland {

namespace {

constexpr std::uint32_t kVersion = 3;

void destroyResource(wl_client *, wl_resource *resource) {
  wl_resource_destroy(resource);
}

const struct zxdg_output_v1_interface kXdgOutput = {.destroy = destroyResource};

struct XdgOutput {
  wl_resource *resource;
  OutputGlobal *global;
  Signal<>::Connection changed;
  Signal<>::Connection destroying;

  void send() const {
    const OutputInfo &info = global->info();
    const int version = wl_resource_get_version(resource);
    zxdg_output_v1_send_logical_position(resource, info.x, info.y);
    zxdg_output_v1_send_logical_size(resource, info.logicalWidth,
                                     info.logicalHeight);
    if (version >= ZXDG_OUTPUT_V1_NAME_SINCE_VERSION) {
      zxdg_output_v1_send_name(resource, info.name.c_str());
      zxdg_output_v1_send_description(resource, info.description.c_str());
    }
    if (version < 3)
      zxdg_output_v1_send_done(resource);
  }
};

const struct zxdg_output_manager_v1_interface kManager = {
    .destroy = destroyResource,
    .get_xdg_output =
        [](wl_client *client, wl_resource *resource, std::uint32_t id,
           wl_resource *outputResource) {
          wl_resource *xdg =
              wl_resource_create(client, &zxdg_output_v1_interface,
                                 wl_resource_get_version(resource), id);
          if (!xdg) {
            wl_client_post_no_memory(client);
            return;
          }
          OutputGlobal *global = OutputGlobal::from(outputResource);
          auto *output = new XdgOutput{xdg, global, {}, {}};
          wl_resource_set_implementation(
              xdg, &kXdgOutput, output, [](wl_resource *r) {
                delete static_cast<XdgOutput *>(wl_resource_get_user_data(r));
              });
          if (!global)
            return;
          output->changed =
              global->changed.connect([output] { output->send(); });
          output->destroying = global->destroying.connect([output] {
            output->global = nullptr;
            output->changed.disconnect();
            output->destroying.disconnect();
          });
          output->send();
          global->sendDone(outputResource);
        },
};

} // namespace

std::unique_ptr<XdgOutputManager> XdgOutputManager::create(Display &display) {
  std::unique_ptr<XdgOutputManager> manager(new XdgOutputManager);
  manager->global_ = wl_global_create(
      display.native(), &zxdg_output_manager_v1_interface, kVersion, nullptr,
      [](wl_client *client, void *, std::uint32_t version, std::uint32_t id) {
        wl_resource *resource =
            wl_resource_create(client, &zxdg_output_manager_v1_interface,
                               static_cast<int>(version), id);
        if (!resource) {
          wl_client_post_no_memory(client);
          return;
        }
        wl_resource_set_implementation(resource, &kManager, nullptr, nullptr);
      });
  return manager->global_ ? std::move(manager) : nullptr;
}

XdgOutputManager::~XdgOutputManager() { wl_global_destroy(global_); }

} // namespace kwx::wayland
