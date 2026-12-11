#include "krakenwx/wayland/server/protocols/XdgForeign.hpp"

#include "wayland/Resources.hpp"

#include "krakenwx/core/Signal.hpp"
#include "krakenwx/wayland/server/Surface.hpp"
#include "krakenwx/wayland/server/XdgShell.hpp"
#include "krakenwx/wayland/server/protocols/LayerShell.hpp"

#include "xdg-foreign-unstable-v2-protocol.h"

#include <sys/random.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <vector>

namespace kwx::wayland {

struct XdgImport;

// A surface exported under a handle, until its resource or surface goes.
struct XdgExport {
  XdgForeign *foreign;
  wl_resource *resource;
  Surface *surface;
  std::string handle;
  std::vector<XdgImport *> imports;
  Signal<>::Connection surfaceDestroying;

  ~XdgExport();
  // Ends every relationship made through the handle; imports hear of it.
  void revoke();
};

// A handle imported by another client, the parent of the toplevels it named.
struct XdgImport {
  wl_resource *resource;
  XdgExport *exported = nullptr;
  struct Child {
    XdgToplevel *toplevel;
    Signal<>::Connection destroying;
  };
  std::vector<std::unique_ptr<Child>> children;

  ~XdgImport();
  // The toplevels it parented that still have that parent lose it.
  void release();
};

namespace {

std::string randomHandle() {
  std::array<unsigned char, 16> bytes{};
  if (getrandom(bytes.data(), bytes.size(), 0) !=
      static_cast<ssize_t>(bytes.size()))
    return {};
  std::string text(bytes.size() * 2, '\0');
  for (std::size_t i = 0; i < bytes.size(); ++i)
    std::snprintf(&text[i * 2], 3, "%02x", bytes[i]);
  return text;
}

XdgToplevel *toplevelOf(Surface *surface) {
  auto *xdg = surface ? dynamic_cast<XdgSurface *>(surface->role()) : nullptr;
  return xdg ? xdg->toplevel() : nullptr;
}

LayerSurface *layerOf(Surface *surface) {
  return surface ? dynamic_cast<LayerSurface *>(surface->role()) : nullptr;
}

} // namespace

XdgExport::~XdgExport() {
  revoke();
  if (foreign)
    foreign->exports_.erase(handle);
}

void XdgExport::revoke() {
  for (XdgImport *import : std::exchange(imports, {})) {
    import->release();
    import->exported = nullptr;
    zxdg_imported_v2_send_destroyed(import->resource);
  }
  surfaceDestroying.disconnect();
  surface = nullptr;
}

XdgImport::~XdgImport() {
  release();
  if (exported)
    std::erase(exported->imports, this);
}

void XdgImport::release() {
  Surface *parent = exported ? exported->surface : nullptr;
  XdgToplevel *toplevel = toplevelOf(parent);
  LayerSurface *layer = layerOf(parent);
  for (const auto &child : std::exchange(children, {})) {
    if (toplevel && child->toplevel->parent() == toplevel)
      child->toplevel->setParent(nullptr);
    else if (layer && child->toplevel->layerParent() == layer)
      child->toplevel->setLayerParent(nullptr);
  }
}

struct XdgForeignProtocol {
  static constexpr struct zxdg_exported_v2_interface kExported = {
      .destroy = destroyResource,
  };

  static constexpr struct zxdg_imported_v2_interface kImported = {
      .destroy = destroyResource,
      .set_parent_of =
          [](wl_client *, wl_resource *resource, wl_resource *surfaceResource) {
            auto *import =
                static_cast<XdgImport *>(wl_resource_get_user_data(resource));
            XdgToplevel *child = toplevelOf(Surface::from(surfaceResource));
            if (!child) {
              wl_resource_post_error(resource,
                                     ZXDG_IMPORTED_V2_ERROR_INVALID_SURFACE,
                                     "the child is not an xdg_toplevel");
              return;
            }
            Surface *parent =
                import->exported ? import->exported->surface : nullptr;
            if (XdgToplevel *toplevel = toplevelOf(parent)) {
              if (!child->setParent(toplevel))
                return;
            } else if (LayerSurface *layer = layerOf(parent)) {
              child->setLayerParent(layer);
            } else {
              return;
            }
            auto entry = std::make_unique<XdgImport::Child>();
            entry->toplevel = child;
            entry->destroying =
                child->destroying.connect([import, raw = entry.get()] {
                  std::erase_if(import->children, [raw](const auto &c) {
                    return c.get() == raw;
                  });
                });
            import->children.push_back(std::move(entry));
          },
  };

  static constexpr struct zxdg_exporter_v2_interface kExporter = {
      .destroy = destroyResource,
      .export_toplevel =
          [](wl_client *client, wl_resource *resource, std::uint32_t id,
             wl_resource *surfaceResource) {
            auto *foreign =
                static_cast<XdgForeign *>(wl_resource_get_user_data(resource));
            Surface *surface = Surface::from(surfaceResource);
            if (!toplevelOf(surface) && !layerOf(surface)) {
              wl_resource_post_error(
                  resource, ZXDG_EXPORTER_V2_ERROR_INVALID_SURFACE,
                  "neither an xdg_toplevel nor a layer surface");
              return;
            }
            wl_resource *exported =
                wl_resource_create(client, &zxdg_exported_v2_interface,
                                   wl_resource_get_version(resource), id);
            if (!exported) {
              wl_client_post_no_memory(client);
              return;
            }
            auto *entry = new XdgExport{foreign, exported,
                                        surface, foreign ? randomHandle() : "",
                                        {},      {}};
            entry->surfaceDestroying =
                surface->destroying.connect([entry] { entry->revoke(); });
            wl_resource_set_implementation(
                exported, &kExported, entry, [](wl_resource *r) {
                  delete static_cast<XdgExport *>(wl_resource_get_user_data(r));
                });
            if (foreign && !entry->handle.empty())
              foreign->exports_.emplace(entry->handle, entry);
            else
              entry->foreign = nullptr;
            // An unusable handle still answers; importing it fails.
            zxdg_exported_v2_send_handle(exported, entry->handle.empty()
                                                       ? "invalid"
                                                       : entry->handle.c_str());
          },
  };

  static constexpr struct zxdg_importer_v2_interface kImporter = {
      .destroy = destroyResource,
      .import_toplevel =
          [](wl_client *client, wl_resource *resource, std::uint32_t id,
             const char *handle) {
            auto *foreign =
                static_cast<XdgForeign *>(wl_resource_get_user_data(resource));
            wl_resource *imported =
                wl_resource_create(client, &zxdg_imported_v2_interface,
                                   wl_resource_get_version(resource), id);
            if (!imported) {
              wl_client_post_no_memory(client);
              return;
            }
            auto *import = new XdgImport{imported, nullptr, {}};
            wl_resource_set_implementation(
                imported, &kImported, import, [](wl_resource *r) {
                  delete static_cast<XdgImport *>(wl_resource_get_user_data(r));
                });
            XdgExport *exported = nullptr;
            if (foreign)
              if (const auto it = foreign->exports_.find(handle);
                  it != foreign->exports_.end() && it->second->surface)
                exported = it->second;
            if (!exported) {
              zxdg_imported_v2_send_destroyed(imported);
              return;
            }
            import->exported = exported;
            exported->imports.push_back(import);
          },
  };

  template <typename Interface>
  static void bind(wl_client *client, void *data, std::uint32_t version,
                   std::uint32_t id, const wl_interface *interface,
                   const Interface *implementation) {
    wl_resource *resource =
        wl_resource_create(client, interface, static_cast<int>(version), id);
    if (!resource) {
      wl_client_post_no_memory(client);
      return;
    }
    wl_resource_set_implementation(resource, implementation, data, unlink);
    wl_list_insert(&static_cast<XdgForeign *>(data)->resources_,
                   wl_resource_get_link(resource));
  }
};

XdgForeign::XdgForeign(wl_display *display) {
  wl_list_init(&resources_);
  exporter_ = wl_global_create(display, &zxdg_exporter_v2_interface, 1, this,
                               [](wl_client *client, void *data,
                                  std::uint32_t version, std::uint32_t id) {
                                 XdgForeignProtocol::bind(
                                     client, data, version, id,
                                     &zxdg_exporter_v2_interface,
                                     &XdgForeignProtocol::kExporter);
                               });
  importer_ = wl_global_create(display, &zxdg_importer_v2_interface, 1, this,
                               [](wl_client *client, void *data,
                                  std::uint32_t version, std::uint32_t id) {
                                 XdgForeignProtocol::bind(
                                     client, data, version, id,
                                     &zxdg_importer_v2_interface,
                                     &XdgForeignProtocol::kImporter);
                               });
}

std::unique_ptr<XdgForeign> XdgForeign::create(Display &display) {
  std::unique_ptr<XdgForeign> foreign(new XdgForeign(display.native()));
  return foreign->exporter_ && foreign->importer_ ? std::move(foreign)
                                                  : nullptr;
}

XdgForeign::~XdgForeign() {
  detach(&resources_);
  for (auto &[handle, entry] : exports_)
    entry->foreign = nullptr;
  if (exporter_)
    wl_global_destroy(exporter_);
  if (importer_)
    wl_global_destroy(importer_);
}

} // namespace kwx::wayland
