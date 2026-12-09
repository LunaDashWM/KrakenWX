#include "krakenwx/wayland/server/protocols/XdgDecoration.hpp"

#include "wayland/Resources.hpp"

#include "krakenwx/wayland/server/XdgShell.hpp"

#include "xdg-decoration-unstable-v1-protocol.h"

namespace kwx::wayland {

struct XdgDecorationProtocol {
  static XdgDecoration *self(wl_resource *resource) {
    return static_cast<XdgDecoration *>(wl_resource_get_user_data(resource));
  }

  static void request(wl_resource *resource,
                      std::optional<XdgDecoration::Mode> mode) {
    if (XdgDecoration *d = self(resource)) {
      d->requested_ = mode;
      d->requestMode.emit();
    }
  }

  static constexpr struct zxdg_toplevel_decoration_v1_interface kDecoration = {
      .destroy = destroyResource,
      .set_mode =
          [](wl_client *, wl_resource *resource, std::uint32_t mode) {
            if (mode != ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE &&
                mode != ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE) {
              wl_resource_post_error(
                  resource, ZXDG_TOPLEVEL_DECORATION_V1_ERROR_INVALID_MODE,
                  "invalid mode %u", mode);
              return;
            }
            request(resource, static_cast<XdgDecoration::Mode>(mode));
          },
      .unset_mode = [](wl_client *,
                       wl_resource *resource) { request(resource, {}); },
  };

  static constexpr struct zxdg_decoration_manager_v1_interface kManager = {
      .destroy = destroyResource,
      .get_toplevel_decoration =
          [](wl_client *client, wl_resource *resource, std::uint32_t id,
             wl_resource *toplevelResource) {
            auto *manager = static_cast<XdgDecorationManager *>(
                wl_resource_get_user_data(resource));
            XdgToplevel *toplevel = XdgToplevel::from(toplevelResource);
            if (manager && toplevel &&
                manager->decorations_.contains(toplevel)) {
              wl_resource_post_error(
                  resource,
                  ZXDG_TOPLEVEL_DECORATION_V1_ERROR_ALREADY_CONSTRUCTED,
                  "the toplevel has a decoration");
              return;
            }
            if (toplevel && toplevel->xdgSurface().surface().hasBuffer()) {
              wl_resource_post_error(
                  resource,
                  ZXDG_TOPLEVEL_DECORATION_V1_ERROR_UNCONFIGURED_BUFFER,
                  "the toplevel already has a buffer");
              return;
            }
            wl_resource *decorationResource = wl_resource_create(
                client, &zxdg_toplevel_decoration_v1_interface,
                wl_resource_get_version(resource), id);
            if (!decorationResource) {
              wl_client_post_no_memory(client);
              return;
            }
            if (!manager || !toplevel) {
              wl_resource_set_implementation(decorationResource, &kDecoration,
                                             nullptr, nullptr);
              return;
            }
            auto *decoration =
                new XdgDecoration(*manager, *toplevel, decorationResource);
            manager->decorations_[toplevel] = decoration;
            manager->newDecoration.emit(*decoration);
          },
  };
};

XdgDecoration::XdgDecoration(XdgDecorationManager &manager,
                             XdgToplevel &toplevel, wl_resource *resource)
    : manager_(&manager), toplevel_(toplevel), resource_(resource) {
  wl_resource_set_implementation(
      resource, &XdgDecorationProtocol::kDecoration, this,
      [](wl_resource *r) { delete XdgDecorationProtocol::self(r); });
  // A toplevel destroyed first leaves the decoration inert.
  toplevelDestroying_ = toplevel.destroying.connect([this] {
    wl_resource_set_user_data(resource_, nullptr);
    delete this;
  });
}

XdgDecoration::~XdgDecoration() {
  destroying.emit();
  if (manager_)
    manager_->decorations_.erase(&toplevel_);
}

void XdgDecoration::setMode(Mode mode) {
  mode_ = mode;
  zxdg_toplevel_decoration_v1_send_configure(resource_,
                                             static_cast<std::uint32_t>(mode));
  toplevel_.xdgSurface().sendConfigure();
}

XdgDecorationManager::XdgDecorationManager(wl_display *display) {
  wl_list_init(&resources_);
  global_ = wl_global_create(
      display, &zxdg_decoration_manager_v1_interface, 1, this,
      [](wl_client *client, void *data, std::uint32_t version,
         std::uint32_t id) {
        wl_resource *resource =
            wl_resource_create(client, &zxdg_decoration_manager_v1_interface,
                               static_cast<int>(version), id);
        if (!resource) {
          wl_client_post_no_memory(client);
          return;
        }
        wl_resource_set_implementation(
            resource, &XdgDecorationProtocol::kManager, data, unlink);
        wl_list_insert(&static_cast<XdgDecorationManager *>(data)->resources_,
                       wl_resource_get_link(resource));
      });
}

std::unique_ptr<XdgDecorationManager>
XdgDecorationManager::create(Display &display) {
  std::unique_ptr<XdgDecorationManager> manager(
      new XdgDecorationManager(display.native()));
  return manager->global_ ? std::move(manager) : nullptr;
}

XdgDecorationManager::~XdgDecorationManager() {
  for (auto &[toplevel, decoration] : decorations_)
    decoration->manager_ = nullptr;
  detach(&resources_);
  wl_global_destroy(global_);
}

XdgDecoration *XdgDecorationManager::decoration(XdgToplevel &toplevel) const {
  const auto it = decorations_.find(&toplevel);
  return it == decorations_.end() ? nullptr : it->second;
}

} // namespace kwx::wayland
