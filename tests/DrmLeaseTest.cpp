#include "WaylandClient.hpp"

#include "krakenwx/wayland/server/protocols/DrmLease.hpp"

#include "drm-lease-v1-client-protocol.h"

#include <sys/mman.h>
#include <unistd.h>

#include <vector>

using namespace kwx;
using namespace kwx::wayland;
using kwx::test::Client;

namespace {

// Leases memfds instead of KMS objects.
struct FakeProvider final : DrmLeaseProvider {
  std::vector<LeaseConnector> connectors{{7, "DP-9", "Headset"}};
  std::vector<std::uint32_t> revoked;
  UniqueFd readOnlyFd() override {
    return UniqueFd(memfd_create("kwx-drm", MFD_CLOEXEC));
  }
  std::vector<LeaseConnector> leaseConnectors() const override {
    return connectors;
  }
  std::optional<Lease>
  createLease(const std::vector<std::uint32_t> &ids) override {
    if (ids != std::vector<std::uint32_t>{7})
      return std::nullopt;
    return Lease{UniqueFd(memfd_create("kwx-lease", MFD_CLOEXEC)), 42};
  }
  void revokeLease(std::uint32_t lessee) override { revoked.push_back(lessee); }
};

struct Device {
  int fds = 0, dones = 0, withdrawn = 0;
  std::uint32_t connectorId = 0;
  wp_drm_lease_connector_v1 *connector = nullptr;
  std::vector<wp_drm_lease_connector_v1 *> all;
};

struct Lease {
  int fd = -1;
  int finished = 0;
};

const wp_drm_lease_connector_v1_listener kConnector = {
    .name = [](void *, wp_drm_lease_connector_v1 *, const char *) {},
    .description = [](void *, wp_drm_lease_connector_v1 *, const char *) {},
    .connector_id =
        [](void *data, wp_drm_lease_connector_v1 *, std::uint32_t id) {
          static_cast<Device *>(data)->connectorId = id;
        },
    .done = [](void *, wp_drm_lease_connector_v1 *) {},
    .withdrawn =
        [](void *data, wp_drm_lease_connector_v1 *) {
          ++static_cast<Device *>(data)->withdrawn;
        },
};

const wp_drm_lease_device_v1_listener kDevice = {
    .drm_fd =
        [](void *data, wp_drm_lease_device_v1 *, std::int32_t fd) {
          ++static_cast<Device *>(data)->fds;
          close(fd);
        },
    .connector =
        [](void *data, wp_drm_lease_device_v1 *,
           wp_drm_lease_connector_v1 *connector) {
          auto *d = static_cast<Device *>(data);
          d->connector = connector;
          d->all.push_back(connector);
          wp_drm_lease_connector_v1_add_listener(connector, &kConnector, data);
        },
    .done =
        [](void *data, wp_drm_lease_device_v1 *) {
          ++static_cast<Device *>(data)->dones;
        },
    .released = [](void *, wp_drm_lease_device_v1 *) {},
};

const wp_drm_lease_v1_listener kLease = {
    .lease_fd = [](void *data, wp_drm_lease_v1 *,
                   std::int32_t fd) { static_cast<Lease *>(data)->fd = fd; },
    .finished =
        [](void *data, wp_drm_lease_v1 *) {
          ++static_cast<Lease *>(data)->finished;
        },
};

} // namespace

int main() {
  auto loop = EventLoop::create();
  auto display = Display::create(*loop);
  FakeProvider provider;
  auto device = DrmLeaseDevice::create(*display, provider);
  KWX_CHECK(device);
  const auto socket = display->addSocket();

  test::Steps steps;
  std::thread clientThread([&] {
    Client client(socket);
    Device a, b;
    auto *first = client.bind<wp_drm_lease_device_v1>(
        wp_drm_lease_device_v1_interface, 1);
    wp_drm_lease_device_v1_add_listener(first, &kDevice, &a);
    auto *second = client.bind<wp_drm_lease_device_v1>(
        wp_drm_lease_device_v1_interface, 1);
    wp_drm_lease_device_v1_add_listener(second, &kDevice, &b);
    client.roundtrip();
    KWX_CHECK(a.fds == 1 && a.dones == 1 && a.connectorId == 7 && b.connector);

    // Leased: the other device resource sees it withdrawn.
    Lease lease;
    auto *request = wp_drm_lease_device_v1_create_lease_request(first);
    wp_drm_lease_request_v1_request_connector(request, a.connector);
    auto *leased = wp_drm_lease_request_v1_submit(request);
    wp_drm_lease_v1_add_listener(leased, &kLease, &lease);
    client.roundtrip();
    KWX_CHECK(lease.fd >= 0 && lease.finished == 0);
    KWX_CHECK(a.withdrawn == 1 && b.withdrawn == 1 && b.dones == 2);
    close(lease.fd);

    // A withdrawn connector cannot be leased again.
    Lease again;
    request = wp_drm_lease_device_v1_create_lease_request(second);
    wp_drm_lease_request_v1_request_connector(request, b.connector);
    auto *refused = wp_drm_lease_request_v1_submit(request);
    wp_drm_lease_v1_add_listener(refused, &kLease, &again);
    client.roundtrip();
    KWX_CHECK(again.finished == 1);
    wp_drm_lease_v1_destroy(refused);

    // The lease ends: offered again.
    wp_drm_lease_v1_destroy(leased);
    client.roundtrip();
    KWX_CHECK(a.all.size() == 2 && b.all.size() == 2 && a.dones == 3);
    steps.reached(1);

    for (auto *c : a.all)
      wp_drm_lease_connector_v1_destroy(c);
    for (auto *c : b.all)
      wp_drm_lease_connector_v1_destroy(c);
    client.disconnect();
    steps.finished = true;
  });

  steps.serve(*loop, [&](int step) {
    if (step == 1)
      KWX_CHECK(provider.revoked == std::vector<std::uint32_t>{42});
  });
  clientThread.join();
}
