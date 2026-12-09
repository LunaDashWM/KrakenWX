#include "krakenwx/wayland/server/protocols/DrmLease.hpp"

#include "wayland/Resources.hpp"

#include "drm-lease-v1-protocol.h"

#include <algorithm>

namespace kwx::wayland {

// A client's wp_drm_lease_device_v1 and the connectors it was offered.
struct DrmLeaseDevice::Bound {
  DrmLeaseDevice *owner;
  wl_resource *resource;
  struct Offer {
    std::uint32_t id;
    wl_resource *resource;
  };
  std::vector<Offer> offers;
};

// A wp_drm_lease_v1 that got its fd.
struct DrmLeaseDevice::Granted {
  DrmLeaseDevice *owner;
  std::uint32_t lessee;
  std::vector<std::uint32_t> connectors;
};

namespace {

template <typename T> T *data(wl_resource *resource) {
  return static_cast<T *>(wl_resource_get_user_data(resource));
}

} // namespace

struct DrmLeaseProtocol {
  using Bound = DrmLeaseDevice::Bound;
  using Granted = DrmLeaseDevice::Granted;

  // A wp_drm_lease_connector_v1: its device resource and connector.
  struct ConnectorRef {
    // Null once withdrawn or its device resource is gone.
    Bound *bound;
    std::uint32_t id;
    bool withdrawn = false;
  };

  struct Request {
    Bound *bound;
    std::vector<std::uint32_t> connectors;
    // A withdrawn connector was asked for: the lease finishes at once.
    bool stale = false;
  };

  static constexpr struct wp_drm_lease_connector_v1_interface kConnector = {
      .destroy = destroyResource,
  };

  static constexpr struct wp_drm_lease_v1_interface kLease = {
      .destroy = destroyResource,
  };

  static void endLease(wl_resource *resource) {
    auto *g = data<Granted>(resource);
    if (!g)
      return;
    if (DrmLeaseDevice *owner = g->owner) {
      owner->provider_.revokeLease(g->lessee);
      std::erase(owner->granted_, g);
      delete g;
      owner->offer();
    } else {
      delete g;
    }
  }

  static void grant(wl_client *client, wl_resource *lease,
                    DrmLeaseDevice *owner,
                    const std::vector<std::uint32_t> &connectors) {
    const auto offered = owner ? owner->provider_.leaseConnectors()
                               : std::vector<LeaseConnector>();
    const bool available =
        owner && std::ranges::all_of(connectors, [&](auto id) {
          return !owner->leased(id) &&
                 std::ranges::any_of(offered,
                                     [&](const auto &c) { return c.id == id; });
        });
    std::optional<DrmLeaseProvider::Lease> made;
    if (available && (!owner->approve || owner->approve(client, connectors)))
      made = owner->provider_.createLease(connectors);
    if (!made) {
      wp_drm_lease_v1_send_finished(lease);
      return;
    }
    auto *g = new Granted{owner, made->lessee, connectors};
    owner->granted_.push_back(g);
    wl_resource_set_user_data(lease, g);
    wp_drm_lease_v1_send_lease_fd(lease, made->fd.get());
    owner->offer();
  }

  static constexpr struct wp_drm_lease_request_v1_interface kRequest = {
      .request_connector =
          [](wl_client *, wl_resource *r, wl_resource *connector) {
            auto *request = data<Request>(r);
            auto *ref = data<ConnectorRef>(connector);
            if (ref->withdrawn) {
              request->stale = true;
              return;
            }
            if (!request->bound || ref->bound != request->bound) {
              wl_resource_post_error(r,
                                     WP_DRM_LEASE_REQUEST_V1_ERROR_WRONG_DEVICE,
                                     "the connector is of another device");
              return;
            }
            if (std::ranges::find(request->connectors, ref->id) !=
                request->connectors.end()) {
              wl_resource_post_error(
                  r, WP_DRM_LEASE_REQUEST_V1_ERROR_DUPLICATE_CONNECTOR,
                  "the connector is requested");
              return;
            }
            request->connectors.push_back(ref->id);
          },
      .submit =
          [](wl_client *client, wl_resource *r, std::uint32_t id) {
            auto *request = data<Request>(r);
            if (request->connectors.empty() && !request->stale) {
              wl_resource_post_error(r,
                                     WP_DRM_LEASE_REQUEST_V1_ERROR_EMPTY_LEASE,
                                     "no connectors requested");
              return;
            }
            wl_resource *lease =
                wl_resource_create(client, &wp_drm_lease_v1_interface,
                                   wl_resource_get_version(r), id);
            if (!lease) {
              wl_client_post_no_memory(client);
              return;
            }
            wl_resource_set_implementation(lease, &kLease, nullptr, endLease);
            grant(client, lease,
                  request->bound && !request->stale ? request->bound->owner
                                                    : nullptr,
                  request->connectors);
            wl_resource_destroy(r);
          },
  };

  static constexpr struct wp_drm_lease_device_v1_interface kDevice = {
      .create_lease_request =
          [](wl_client *client, wl_resource *r, std::uint32_t id) {
            wl_resource *request =
                wl_resource_create(client, &wp_drm_lease_request_v1_interface,
                                   wl_resource_get_version(r), id);
            if (!request) {
              wl_client_post_no_memory(client);
              return;
            }
            wl_resource_set_implementation(
                request, &kRequest, new Request{data<Bound>(r), {}, false},
                [](wl_resource *res) { delete data<Request>(res); });
          },
      .release =
          [](wl_client *, wl_resource *r) {
            wp_drm_lease_device_v1_send_released(r);
            wl_resource_destroy(r);
          },
  };

  static void withdraw(const Bound::Offer &offer) {
    wp_drm_lease_connector_v1_send_withdrawn(offer.resource);
    auto *ref = data<ConnectorRef>(offer.resource);
    ref->bound = nullptr;
    ref->withdrawn = true;
  }

  static void unbind(wl_resource *r) {
    Bound *bound = data<Bound>(r);
    for (const Bound::Offer &offer : bound->offers)
      data<ConnectorRef>(offer.resource)->bound = nullptr;
    if (bound->owner)
      std::erase(bound->owner->bound_, bound);
    delete bound;
  }

  // Sends a connector to `bound`; false when the client ran out of memory.
  static bool sendConnector(Bound &bound, const LeaseConnector &c) {
    wl_client *client = wl_resource_get_client(bound.resource);
    wl_resource *r =
        wl_resource_create(client, &wp_drm_lease_connector_v1_interface,
                           wl_resource_get_version(bound.resource), 0);
    if (!r) {
      wl_client_post_no_memory(client);
      return false;
    }
    wl_resource_set_implementation(
        r, &kConnector, new ConnectorRef{&bound, c.id, false},
        [](wl_resource *res) {
          auto *ref = data<ConnectorRef>(res);
          if (ref->bound)
            std::erase_if(ref->bound->offers, [res](const Bound::Offer &o) {
              return o.resource == res;
            });
          delete ref;
        });
    wp_drm_lease_device_v1_send_connector(bound.resource, r);
    wp_drm_lease_connector_v1_send_name(r, c.name.c_str());
    wp_drm_lease_connector_v1_send_description(r, c.description.c_str());
    wp_drm_lease_connector_v1_send_connector_id(r, c.id);
    wp_drm_lease_connector_v1_send_done(r);
    bound.offers.push_back({c.id, r});
    return true;
  }

  static void bind(wl_client *client, void *d, std::uint32_t version,
                   std::uint32_t id) {
    auto *owner = static_cast<DrmLeaseDevice *>(d);
    wl_resource *r =
        wl_resource_create(client, &wp_drm_lease_device_v1_interface,
                           static_cast<int>(version), id);
    if (!r) {
      wl_client_post_no_memory(client);
      return;
    }
    auto *bound = new Bound{owner, r, {}};
    wl_resource_set_implementation(r, &kDevice, bound, unbind);
    owner->bound_.push_back(bound);
    if (UniqueFd fd = owner->provider_.readOnlyFd())
      wp_drm_lease_device_v1_send_drm_fd(r, fd.get());
    for (const LeaseConnector &c : owner->provider_.leaseConnectors())
      if (!owner->leased(c.id) && !sendConnector(*bound, c))
        return;
    wp_drm_lease_device_v1_send_done(r);
  }
};

std::unique_ptr<DrmLeaseDevice>
DrmLeaseDevice::create(Display &display, DrmLeaseProvider &provider) {
  std::unique_ptr<DrmLeaseDevice> self(new DrmLeaseDevice(provider));
  self->global_ =
      wl_global_create(display.native(), &wp_drm_lease_device_v1_interface, 1,
                       self.get(), DrmLeaseProtocol::bind);
  if (!self->global_)
    return nullptr;
  self->changed_ = provider.leaseConnectorsChanged.connect(
      [raw = self.get()] { raw->offer(); });
  return self;
}

DrmLeaseDevice::~DrmLeaseDevice() {
  for (Granted *g : granted_) {
    provider_.revokeLease(g->lessee);
    g->owner = nullptr;
  }
  for (Bound *bound : bound_)
    bound->owner = nullptr;
  wl_global_destroy(global_);
}

bool DrmLeaseDevice::leased(std::uint32_t connector) const {
  return std::ranges::any_of(granted_, [&](const Granted *g) {
    return std::ranges::find(g->connectors, connector) != g->connectors.end();
  });
}

void DrmLeaseDevice::offer() {
  const std::vector<LeaseConnector> connectors = provider_.leaseConnectors();
  for (Bound *bound : std::vector(bound_)) {
    bool changed = false;
    std::erase_if(bound->offers, [&](const Bound::Offer &o) {
      const bool keep =
          !leased(o.id) && std::ranges::any_of(connectors, [&](const auto &c) {
            return c.id == o.id;
          });
      if (!keep) {
        DrmLeaseProtocol::withdraw(o);
        changed = true;
      }
      return !keep;
    });
    for (const LeaseConnector &c : connectors) {
      if (leased(c.id) ||
          std::ranges::any_of(bound->offers,
                              [&](const auto &o) { return o.id == c.id; }))
        continue;
      if (!DrmLeaseProtocol::sendConnector(*bound, c))
        break;
      changed = true;
    }
    if (changed)
      wp_drm_lease_device_v1_send_done(bound->resource);
  }
}

} // namespace kwx::wayland
