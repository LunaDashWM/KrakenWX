#pragma once

#include "krakenwx/core/Signal.hpp"
#include "krakenwx/core/UniqueFd.hpp"
#include "krakenwx/wayland/server/Display.hpp"

#include <wayland-server-core.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace kwx::wayland {

// A display the desktop does not use (a VR headset) that clients may lease.
struct LeaseConnector {
  std::uint32_t id;
  std::string name;
  std::string description;
  friend bool operator==(const LeaseConnector &,
                         const LeaseConnector &) = default;
};

// Where leases come from: the DRM platform of a GPU.
class DrmLeaseProvider {
public:
  struct Lease {
    UniqueFd fd;
    std::uint32_t lessee;
  };

  virtual ~DrmLeaseProvider() = default;
  // An fd of the device without DRM master, for clients to look at it.
  virtual UniqueFd readOnlyFd() = 0;
  virtual std::vector<LeaseConnector> leaseConnectors() const = 0;
  // Leases the connectors with a CRTC and plane each.
  virtual std::optional<Lease>
  createLease(const std::vector<std::uint32_t> &connectors) = 0;
  virtual void revokeLease(std::uint32_t lessee) = 0;

  Signal<> leaseConnectorsChanged;
};

// wp_drm_lease_device_v1 for one provider. Leased connectors are withdrawn
// from every client until their lease ends.
class DrmLeaseDevice {
public:
  static std::unique_ptr<DrmLeaseDevice> create(Display &display,
                                                DrmLeaseProvider &provider);
  // Revokes the leases.
  ~DrmLeaseDevice();
  DrmLeaseDevice(const DrmLeaseDevice &) = delete;
  DrmLeaseDevice &operator=(const DrmLeaseDevice &) = delete;

  // Whether `client` may lease `connectors`; unset: everyone may.
  std::function<bool(wl_client *client,
                     const std::vector<std::uint32_t> &connectors)>
      approve;

private:
  friend struct DrmLeaseProtocol;
  explicit DrmLeaseDevice(DrmLeaseProvider &provider) : provider_(provider) {}
  struct Bound;
  struct Granted;
  // Offers the connectors not leased to every bound client, withdraws the
  // rest, then sends done where something changed.
  void offer();
  bool leased(std::uint32_t connector) const;

  DrmLeaseProvider &provider_;
  wl_global *global_ = nullptr;
  std::vector<Bound *> bound_;
  std::vector<Granted *> granted_;
  Signal<>::Connection changed_;
};

} // namespace kwx::wayland
