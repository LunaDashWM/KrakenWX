#pragma once

#include "krakenwx/core/EventLoop.hpp"
#include "krakenwx/wayland/platform/Platform.hpp"
#include "krakenwx/wayland/server/protocols/DrmLease.hpp"
#include "krakenwx/wayland/session/Session.hpp"

#include <memory>
#include <unordered_map>
#include <vector>

namespace kwx::wayland::drm {

class Kms;
class Output;

// Displays on one GPU through atomic KMS: page flips paced by vblank events,
// tearing (async flips), VRR, HDR10, gamma and colour matrices in the display
// engine, and a cursor plane. Non-desktop displays (VR headsets) are not
// outputs; they are offered for DRM leases.
class Platform final : public wayland::Platform, public DrmLeaseProvider {
public:
  // The seat's boot GPU, opened through the session.
  static std::unique_ptr<Platform> create(EventLoop &loop, Session &session);
  // A KMS fd of the caller's: a DRM lease, or read-only probing.
  static std::unique_ptr<Platform> create(EventLoop &loop, UniqueFd fd);
  ~Platform() override;

  bool start() override;
  gfx::Device &device() override { return *device_; }

  // Connected displays.
  std::vector<wayland::Output *> outputs() const;
  int fd() const;

  UniqueFd readOnlyFd() override;
  std::vector<LeaseConnector> leaseConnectors() const override {
    return leaseConnectors_;
  }
  std::optional<Lease>
  createLease(const std::vector<std::uint32_t> &connectors) override;
  void revokeLease(std::uint32_t lessee) override;

private:
  Platform(EventLoop &loop, Session *session,
           std::unique_ptr<SessionDevice> card, UniqueFd fd);
  bool init();
  void scan();
  void activeChanged(bool active);

  EventLoop &loop_;
  Session *session_;
  std::unique_ptr<SessionDevice> card_;
  UniqueFd ownFd_;
  std::unique_ptr<Kms> kms_;
  std::unique_ptr<gfx::Device> device_;
  std::vector<std::unique_ptr<Output>> outputs_;
  std::vector<LeaseConnector> leaseConnectors_;
  // Connector id to the CRTCs it can use, as a bit mask of their indices.
  std::unordered_map<std::uint32_t, std::uint32_t> leaseCrtcs_;
  struct Leased;
  std::vector<std::unique_ptr<Leased>> leases_;
  std::unique_ptr<EventLoop::Source> source_;
  Signal<bool>::Connection active_;
  Signal<dev_t>::Connection changed_;
  bool started_ = false;
};

} // namespace kwx::wayland::drm
