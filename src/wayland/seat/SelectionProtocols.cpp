#include "krakenwx/wayland/seat/SelectionProtocols.hpp"

#include "Selection.hpp"

#include "ext-data-control-v1-protocol.h"
#include "primary-selection-unstable-v1-protocol.h"

namespace kwx::wayland {

using namespace selection;

namespace {

void destroyResource(wl_client *, wl_resource *resource) {
  wl_resource_destroy(resource);
}

template <typename T> T *data(wl_resource *resource) {
  return static_cast<T *>(wl_resource_get_user_data(resource));
}

// Binds a manager global, keeping the resource in the manager's list.
template <typename Manager>
void bindManager(wl_client *client, Manager *manager, const wl_interface *iface,
                 const void *impl, std::uint32_t version, std::uint32_t id,
                 wl_list *list) {
  wl_resource *resource =
      wl_resource_create(client, iface, static_cast<int>(version), id);
  if (!resource) {
    wl_client_post_no_memory(client);
    return;
  }
  wl_resource_set_implementation(resource, impl, manager, unlink);
  wl_list_insert(list, wl_resource_get_link(resource));
}

// Creates an offer of `source` on `device` and announces its types.
template <typename SendOffer, typename SendMime>
wl_resource *createOffer(wl_resource *device, const wl_interface *iface,
                         const void *impl, DataSource &source, Seat &seat,
                         bool primary, SendOffer sendOffer, SendMime sendMime) {
  wl_client *client = wl_resource_get_client(device);
  wl_resource *resource =
      wl_resource_create(client, iface, wl_resource_get_version(device), 0);
  if (!resource) {
    wl_client_post_no_memory(client);
    return nullptr;
  }
  wl_resource_set_implementation(resource, impl,
                                 new Offer(source, seat, primary),
                                 [](wl_resource *r) { delete data<Offer>(r); });
  sendOffer(device, resource);
  for (const std::string &mime : source.mimeTypes())
    sendMime(resource, mime.c_str());
  return resource;
}

using PrimarySource =
    ClientSource<zwp_primary_selection_source_v1_send_send,
                 zwp_primary_selection_source_v1_send_cancelled>;
using ControlSource = ClientSource<ext_data_control_source_v1_send_send,
                                   ext_data_control_source_v1_send_cancelled>;

} // namespace

struct PrimarySelectionManager::Protocol {
  static constexpr struct zwp_primary_selection_offer_v1_interface kOffer = {
      .receive =
          [](wl_client *, wl_resource *resource, const char *mime,
             std::int32_t fd) { data<Offer>(resource)->receive(mime, fd); },
      .destroy = destroyResource,
  };

  static void sendSelection(wl_resource *device, Seat &seat) {
    DataSource *source = seat.primarySelection();
    zwp_primary_selection_device_v1_send_selection(
        device,
        source ? createOffer(device, &zwp_primary_selection_offer_v1_interface,
                             &kOffer, *source, seat, true,
                             zwp_primary_selection_device_v1_send_data_offer,
                             zwp_primary_selection_offer_v1_send_offer)
               : nullptr);
  }

  static void sendToFocus(SeatDevices::Entry &entry) {
    if (Surface *focus = entry.seat.keyboardFocus())
      forClient(&entry.devices, focus->client(),
                [&](wl_resource *d) { sendSelection(d, entry.seat); });
  }

  static constexpr struct zwp_primary_selection_source_v1_interface kSource = {
      .offer =
          [](wl_client *, wl_resource *resource, const char *mime) {
            data<PrimarySource>(resource)->addMimeType(mime);
          },
      .destroy = destroyResource,
  };

  static constexpr struct zwp_primary_selection_device_v1_interface kDevice = {
      .set_selection =
          [](wl_client *client, wl_resource *resource, wl_resource *sourceRes,
             std::uint32_t) {
            auto *entry = data<SeatDevices::Entry>(resource);
            auto *source = sourceRes ? data<PrimarySource>(sourceRes) : nullptr;
            Surface *focus = entry ? entry->seat.keyboardFocus() : nullptr;
            if ((source && source->used) || !focus ||
                focus->client() != client) {
              if (source)
                source->cancelled();
              return;
            }
            if (source)
              source->used = true;
            entry->seat.setPrimarySelection(source);
          },
      .destroy = destroyResource,
  };

  static constexpr struct zwp_primary_selection_device_manager_v1_interface
      kManager = {
          .create_source =
              [](wl_client *client, wl_resource *resource, std::uint32_t id) {
                wl_resource *source = wl_resource_create(
                    client, &zwp_primary_selection_source_v1_interface,
                    wl_resource_get_version(resource), id);
                if (!source) {
                  wl_client_post_no_memory(client);
                  return;
                }
                wl_resource_set_implementation(
                    source, &kSource, new PrimarySource(source),
                    [](wl_resource *r) { delete data<PrimarySource>(r); });
              },
          .get_device =
              [](wl_client *client, wl_resource *resource, std::uint32_t id,
                 wl_resource *seatRes) {
                auto *manager = data<PrimarySelectionManager>(resource);
                Seat *seat = Seat::from(seatRes);
                wl_resource *device = wl_resource_create(
                    client, &zwp_primary_selection_device_v1_interface,
                    wl_resource_get_version(resource), id);
                if (!device) {
                  wl_client_post_no_memory(client);
                  return;
                }
                SeatDevices::Entry *entry =
                    manager && seat ? &(*manager->seats_)[*seat] : nullptr;
                wl_resource_set_implementation(device, &kDevice, entry, unlink);
                if (!entry) {
                  wl_list_init(wl_resource_get_link(device));
                  return;
                }
                wl_list_insert(&entry->devices, wl_resource_get_link(device));
                Surface *focus = seat->keyboardFocus();
                if (focus && focus->client() == client)
                  sendSelection(device, *seat);
              },
          .destroy = destroyResource,
  };
};

PrimarySelectionManager::PrimarySelectionManager(wl_display *display)
    : seats_(std::make_unique<SeatDevices>([](SeatDevices::Entry &entry) {
        auto send = [&entry] { Protocol::sendToFocus(entry); };
        entry.connections.push_back(
            entry.seat.keyboardFocusChanged.connect(send));
        entry.connections.push_back(
            entry.seat.primarySelectionChanged.connect(send));
      })) {
  wl_list_init(&resources_);
  global_ = wl_global_create(
      display, &zwp_primary_selection_device_manager_v1_interface, 1, this,
      [](wl_client *client, void *data, std::uint32_t version,
         std::uint32_t id) {
        auto *self = static_cast<PrimarySelectionManager *>(data);
        bindManager(client, self,
                    &zwp_primary_selection_device_manager_v1_interface,
                    &Protocol::kManager, version, id, &self->resources_);
      });
}

std::unique_ptr<PrimarySelectionManager>
PrimarySelectionManager::create(Display &display) {
  std::unique_ptr<PrimarySelectionManager> manager(
      new PrimarySelectionManager(display.native()));
  return manager->global_ ? std::move(manager) : nullptr;
}

PrimarySelectionManager::~PrimarySelectionManager() {
  seats_.reset();
  detach(&resources_);
  wl_global_destroy(global_);
}

struct DataControlManager::Protocol {
  static constexpr struct ext_data_control_offer_v1_interface kOffer = {
      .receive =
          [](wl_client *, wl_resource *resource, const char *mime,
             std::int32_t fd) { data<Offer>(resource)->receive(mime, fd); },
      .destroy = destroyResource,
  };

  static wl_resource *offer(wl_resource *device, DataSource *source, Seat &seat,
                            bool primary) {
    return source ? createOffer(device, &ext_data_control_offer_v1_interface,
                                &kOffer, *source, seat, primary,
                                ext_data_control_device_v1_send_data_offer,
                                ext_data_control_offer_v1_send_offer)
                  : nullptr;
  }
  static void sendSelection(wl_resource *device, Seat &seat) {
    ext_data_control_device_v1_send_selection(
        device, offer(device, seat.selection(), seat, false));
  }
  static void sendPrimary(wl_resource *device, Seat &seat) {
    ext_data_control_device_v1_send_primary_selection(
        device, offer(device, seat.primarySelection(), seat, true));
  }

  static constexpr struct ext_data_control_source_v1_interface kSource = {
      .offer =
          [](wl_client *, wl_resource *resource, const char *mime) {
            auto *source = data<ControlSource>(resource);
            if (source->used) {
              wl_resource_post_error(
                  resource, EXT_DATA_CONTROL_SOURCE_V1_ERROR_INVALID_OFFER,
                  "the source was already used");
              return;
            }
            source->addMimeType(mime);
          },
      .destroy = destroyResource,
  };

  static void set(wl_resource *resource, wl_resource *sourceRes, bool primary) {
    auto *entry = data<SeatDevices::Entry>(resource);
    auto *source = sourceRes ? data<ControlSource>(sourceRes) : nullptr;
    if (source && source->used) {
      wl_resource_post_error(resource,
                             EXT_DATA_CONTROL_DEVICE_V1_ERROR_USED_SOURCE,
                             "the source was already used");
      return;
    }
    if (source)
      source->used = true;
    if (!entry) {
      if (source)
        source->cancelled();
      return;
    }
    primary ? entry->seat.setPrimarySelection(source)
            : entry->seat.setSelection(source);
  }

  static constexpr struct ext_data_control_device_v1_interface kDevice = {
      .set_selection =
          [](wl_client *, wl_resource *resource, wl_resource *source) {
            set(resource, source, false);
          },
      .destroy = destroyResource,
      .set_primary_selection =
          [](wl_client *, wl_resource *resource, wl_resource *source) {
            set(resource, source, true);
          },
  };

  static constexpr struct ext_data_control_manager_v1_interface kManager = {
      .create_data_source =
          [](wl_client *client, wl_resource *resource, std::uint32_t id) {
            wl_resource *source = wl_resource_create(
                client, &ext_data_control_source_v1_interface,
                wl_resource_get_version(resource), id);
            if (!source) {
              wl_client_post_no_memory(client);
              return;
            }
            wl_resource_set_implementation(
                source, &kSource, new ControlSource(source),
                [](wl_resource *r) { delete data<ControlSource>(r); });
          },
      .get_data_device =
          [](wl_client *client, wl_resource *resource, std::uint32_t id,
             wl_resource *seatRes) {
            auto *manager = data<DataControlManager>(resource);
            Seat *seat = Seat::from(seatRes);
            wl_resource *device = wl_resource_create(
                client, &ext_data_control_device_v1_interface,
                wl_resource_get_version(resource), id);
            if (!device) {
              wl_client_post_no_memory(client);
              return;
            }
            SeatDevices::Entry *entry =
                manager && seat ? &(*manager->seats_)[*seat] : nullptr;
            wl_resource_set_implementation(device, &kDevice, entry, unlink);
            if (!entry) {
              wl_list_init(wl_resource_get_link(device));
              ext_data_control_device_v1_send_finished(device);
              return;
            }
            wl_list_insert(&entry->devices, wl_resource_get_link(device));
            sendSelection(device, *seat);
            sendPrimary(device, *seat);
          },
      .destroy = destroyResource,
  };
};

DataControlManager::DataControlManager(wl_display *display)
    : seats_(std::make_unique<SeatDevices>(
          [](SeatDevices::Entry &entry) {
            auto each = [&entry](auto send) {
              return [&entry, send] {
                wl_resource *device;
                wl_resource_for_each(device, &entry.devices)
                    send(device, entry.seat);
              };
            };
            entry.connections.push_back(entry.seat.selectionChanged.connect(
                each(Protocol::sendSelection)));
            entry.connections.push_back(
                entry.seat.primarySelectionChanged.connect(
                    each(Protocol::sendPrimary)));
          },
          [](SeatDevices::Entry &entry) {
            wl_resource *device;
            wl_resource_for_each(device, &entry.devices)
                ext_data_control_device_v1_send_finished(device);
          })) {
  wl_list_init(&resources_);
  global_ = wl_global_create(
      display, &ext_data_control_manager_v1_interface, 1, this,
      [](wl_client *client, void *data, std::uint32_t version,
         std::uint32_t id) {
        auto *self = static_cast<DataControlManager *>(data);
        bindManager(client, self, &ext_data_control_manager_v1_interface,
                    &Protocol::kManager, version, id, &self->resources_);
      });
}

std::unique_ptr<DataControlManager>
DataControlManager::create(Display &display) {
  std::unique_ptr<DataControlManager> manager(
      new DataControlManager(display.native()));
  return manager->global_ ? std::move(manager) : nullptr;
}

DataControlManager::~DataControlManager() {
  seats_.reset();
  detach(&resources_);
  wl_global_destroy(global_);
}

} // namespace kwx::wayland
