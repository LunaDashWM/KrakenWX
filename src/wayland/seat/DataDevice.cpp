#include "krakenwx/wayland/seat/DataDevice.hpp"

#include "Selection.hpp"

#include <wayland-server-protocol.h>

#include <algorithm>
#include <bit>
#include <string>

namespace kwx::wayland {

using selection::detach;
using selection::forClient;
using selection::unlink;

namespace {

#ifdef WL_DATA_DEVICE_MANAGER_RELEASE_SINCE_VERSION
constexpr std::uint32_t kVersion = 4;
#else
constexpr std::uint32_t kVersion = 3;
#endif
constexpr std::uint32_t kAllActions =
    DataSource::Copy | DataSource::Move | DataSource::Ask;

void destroyResource(wl_client *, wl_resource *resource) {
  wl_resource_destroy(resource);
}

class ClientSource final : public DataSource {
public:
  explicit ClientSource(wl_resource *resource) : resource_(resource) {}

  void send(const std::string &mime, UniqueFd fd) override {
    wl_data_source_send_send(resource_, mime.c_str(), fd.get());
  }
  void cancelled() override { wl_data_source_send_cancelled(resource_); }
  void target(const char *mime) override {
    wl_data_source_send_target(resource_, mime);
  }
  void action(std::uint32_t action) override {
    if (version() >= WL_DATA_SOURCE_ACTION_SINCE_VERSION)
      wl_data_source_send_action(resource_, action);
  }
  void dropPerformed() override {
    if (version() >= WL_DATA_SOURCE_DND_DROP_PERFORMED_SINCE_VERSION)
      wl_data_source_send_dnd_drop_performed(resource_);
  }
  void finished() override {
    if (version() >= WL_DATA_SOURCE_DND_FINISHED_SINCE_VERSION)
      wl_data_source_send_dnd_finished(resource_);
  }

  int version() const { return wl_resource_get_version(resource_); }
  void setActions(std::uint32_t actions) {
    actions_ = actions;
    actionsSet = true;
  }

  wl_resource *resource_;
  bool used = false;
  bool actionsSet = false;
};

ClientSource *clientSource(wl_resource *resource) {
  return resource
             ? static_cast<ClientSource *>(wl_resource_get_user_data(resource))
             : nullptr;
}

void destroySource(wl_resource *resource) { delete clientSource(resource); }

} // namespace

struct DataOffer {
  wl_resource *resource;
  DataSource *source;
  Signal<>::Connection sourceDestroying;
  Seat *seat;
  bool dnd;
  Drag *drag = nullptr;
  bool dropped = false;
  bool finished = false;
  bool accepted = false;
  std::uint32_t actions = 0;
  std::uint32_t preferred = 0;
  std::uint32_t chosen = 0;
};

struct DataDeviceManager::SeatDevices {
  SeatDevices(DataDeviceManager &m, Seat &s) : manager(m), seat(s) {
    wl_list_init(&devices);
  }
  DataDeviceManager &manager;
  Seat &seat;
  wl_list devices;
  std::unique_ptr<Drag> drag;
  Signal<>::Connection focusChanged;
  Signal<>::Connection selectionChanged;
  Signal<>::Connection destroying;
};

struct DataDeviceProtocol {
  // Picks the action from what both sides offer: the target's preference,
  // else copy, move, ask in that order. Old clients only copy.
  static void choose(DataOffer &offer) {
    if (!offer.source)
      return;
    const int version = wl_resource_get_version(offer.resource);
    std::uint32_t source = offer.source->actions();
    if (!source)
      source = DataSource::Copy;
    const std::uint32_t target = version >= WL_DATA_OFFER_ACTION_SINCE_VERSION
                                     ? offer.actions
                                     : DataSource::Copy;
    const std::uint32_t both = source & target;
    std::uint32_t action = 0;
    if (both & offer.preferred)
      action = offer.preferred;
    else
      for (const std::uint32_t a :
           {DataSource::Copy, DataSource::Move, DataSource::Ask})
        if (both & a) {
          action = a;
          break;
        }
    if (action == offer.chosen)
      return;
    offer.chosen = action;
    if (version >= WL_DATA_OFFER_ACTION_SINCE_VERSION)
      wl_data_offer_send_action(offer.resource, action);
    offer.source->action(action);
  }

  static DataOffer *offer(wl_resource *resource) {
    return static_cast<DataOffer *>(wl_resource_get_user_data(resource));
  }

  static constexpr struct wl_data_offer_interface kOffer = {
      .accept =
          [](wl_client *, wl_resource *resource, std::uint32_t,
             const char *mime) {
            DataOffer *o = offer(resource);
            if (!o->dnd || !o->drag || !o->source)
              return;
            o->accepted = mime != nullptr;
            o->source->target(mime);
          },
      .receive =
          [](wl_client *, wl_resource *resource, const char *mime,
             std::int32_t fd) {
            UniqueFd data(fd);
            DataOffer *o = offer(resource);
            const bool live = o->dnd ? (o->drag || o->dropped) && !o->finished
                                     : o->seat->selection() == o->source;
            if (o->source && live)
              o->source->send(mime, std::move(data));
          },
      .destroy = destroyResource,
      .finish =
          [](wl_client *, wl_resource *resource) {
            DataOffer *o = offer(resource);
            if (!o->dnd || !o->dropped || o->finished || !o->accepted ||
                !o->chosen || o->chosen == DataSource::Ask) {
              wl_resource_post_error(resource,
                                     WL_DATA_OFFER_ERROR_INVALID_FINISH,
                                     "the offer is not done");
              return;
            }
            o->finished = true;
            if (o->source)
              o->source->finished();
          },
      .set_actions =
          [](wl_client *, wl_resource *resource, std::uint32_t actions,
             std::uint32_t preferred) {
            DataOffer *o = offer(resource);
            if (!o->dnd) {
              wl_resource_post_error(resource,
                                     WL_DATA_OFFER_ERROR_INVALID_OFFER,
                                     "not a drag-and-drop offer");
              return;
            }
            if (actions & ~kAllActions) {
              wl_resource_post_error(resource,
                                     WL_DATA_OFFER_ERROR_INVALID_ACTION_MASK,
                                     "invalid actions %u", actions);
              return;
            }
            if ((preferred & ~kAllActions) || std::popcount(preferred) > 1) {
              wl_resource_post_error(resource,
                                     WL_DATA_OFFER_ERROR_INVALID_ACTION,
                                     "invalid preferred action %u", preferred);
              return;
            }
            o->actions = actions;
            o->preferred = preferred;
            choose(*o);
          },
  };

  static void destroyOffer(wl_resource *resource) {
    DataOffer *o = offer(resource);
    if (o->drag)
      std::erase(o->drag->offers_, o);
    // Clients before v3 never finish: their destroying the offer does.
    if (o->dnd && o->dropped && !o->finished && o->source) {
      if (wl_resource_get_version(resource) <
          WL_DATA_OFFER_FINISH_SINCE_VERSION)
        o->source->finished();
      else
        o->source->cancelled();
    }
    delete o;
  }

  static wl_resource *createOffer(wl_resource *device, DataSource &source,
                                  Seat &seat, bool dnd) {
    wl_client *client = wl_resource_get_client(device);
    wl_resource *resource = wl_resource_create(
        client, &wl_data_offer_interface, wl_resource_get_version(device), 0);
    if (!resource) {
      wl_client_post_no_memory(client);
      return nullptr;
    }
    auto *o = new DataOffer{resource, &source, {}, &seat, dnd};
    o->sourceDestroying =
        source.destroying.connect([o] { o->source = nullptr; });
    wl_resource_set_implementation(resource, &kOffer, o, destroyOffer);
    wl_data_device_send_data_offer(device, resource);
    for (const std::string &mime : source.mimeTypes())
      wl_data_offer_send_offer(resource, mime.c_str());
    return resource;
  }

  static constexpr struct wl_data_source_interface kSource = {
      .offer =
          [](wl_client *, wl_resource *resource, const char *mime) {
            clientSource(resource)->addMimeType(mime);
          },
      .destroy = destroyResource,
      .set_actions =
          [](wl_client *, wl_resource *resource, std::uint32_t actions) {
            ClientSource *source = clientSource(resource);
            if (actions & ~kAllActions) {
              wl_resource_post_error(resource,
                                     WL_DATA_SOURCE_ERROR_INVALID_ACTION_MASK,
                                     "invalid actions %u", actions);
              return;
            }
            if (source->actionsSet || source->used) {
              wl_resource_post_error(resource,
                                     WL_DATA_SOURCE_ERROR_INVALID_SOURCE,
                                     "actions already set or source in use");
              return;
            }
            source->setActions(actions);
          },
  };

  static DataDeviceManager::SeatDevices *devices(wl_resource *device) {
    return static_cast<DataDeviceManager::SeatDevices *>(
        wl_resource_get_user_data(device));
  }

  // Marks a client source as used, or posts why it cannot be.
  static bool use(wl_resource *device, ClientSource *source, bool dnd) {
    if (source->used) {
      wl_resource_post_error(device, WL_DATA_DEVICE_ERROR_USED_SOURCE,
                             "the source was already used");
      return false;
    }
    if (!dnd && source->actionsSet) {
      wl_resource_post_error(source->resource_,
                             WL_DATA_SOURCE_ERROR_INVALID_SOURCE,
                             "a drag-and-drop source cannot be a selection");
      return false;
    }
    source->used = true;
    return true;
  }

  class IconRole final : public SurfaceRole {
  public:
    explicit IconRole(Drag &drag) : drag_(drag) {}
    const char *name() const override { return "wl_data_device-icon"; }
    bool precommit(const SurfaceState &pending) override {
      if (pending.fields & SurfaceState::OffsetField) {
        drag_.iconX_ += pending.dx;
        drag_.iconY_ += pending.dy;
      }
      return true;
    }

  private:
    Drag &drag_;
  };

  static constexpr struct wl_data_device_interface kDevice = {
      .start_drag =
          [](wl_client *client, wl_resource *resource, wl_resource *sourceRes,
             wl_resource *originRes, wl_resource *iconRes,
             std::uint32_t serial) {
            auto *d = devices(resource);
            ClientSource *source = clientSource(sourceRes);
            if (source && !use(resource, source, true))
              return;
            Surface *icon = iconRes ? Surface::from(iconRes) : nullptr;
            if (!d || d->drag || !Surface::from(originRes) ||
                !d->seat.validatePressSerial(client, serial)) {
              if (source)
                source->cancelled();
              return;
            }
            DataDeviceManager &manager = d->manager;
            std::unique_ptr<Drag> drag(
                new Drag(manager, d->seat, client, source, icon));
            if (icon && !icon->setRole(std::make_unique<IconRole>(*drag),
                                       resource, WL_DATA_DEVICE_ERROR_ROLE))
              return;
            d->drag = std::move(drag);
            d->seat.setPointerFocus(nullptr, 0, 0);
            manager.dragStarted.emit(*d->drag);
          },
      .set_selection =
          [](wl_client *client, wl_resource *resource, wl_resource *sourceRes,
             std::uint32_t) {
            auto *d = devices(resource);
            ClientSource *source = clientSource(sourceRes);
            if (source && !use(resource, source, false))
              return;
            Surface *focus = d ? d->seat.keyboardFocus() : nullptr;
            if (!focus || focus->client() != client) {
              if (source)
                source->cancelled();
              return;
            }
            d->seat.setSelection(source);
          },
      .release = destroyResource,
  };

  static void sendSelection(wl_resource *device, Seat &seat) {
    DataSource *source = seat.selection();
    wl_data_device_send_selection(
        device, source ? createOffer(device, *source, seat, false) : nullptr);
  }

  static constexpr struct wl_data_device_manager_interface kManager = {
      .create_data_source =
          [](wl_client *client, wl_resource *resource, std::uint32_t id) {
            wl_resource *source =
                wl_resource_create(client, &wl_data_source_interface,
                                   wl_resource_get_version(resource), id);
            if (!source) {
              wl_client_post_no_memory(client);
              return;
            }
            wl_resource_set_implementation(
                source, &kSource, new ClientSource(source), destroySource);
          },
      .get_data_device =
          [](wl_client *client, wl_resource *resource, std::uint32_t id,
             wl_resource *seatRes) {
            auto *manager = static_cast<DataDeviceManager *>(
                wl_resource_get_user_data(resource));
            Seat *seat = Seat::from(seatRes);
            wl_resource *device =
                wl_resource_create(client, &wl_data_device_interface,
                                   wl_resource_get_version(resource), id);
            if (!device) {
              wl_client_post_no_memory(client);
              return;
            }
            DataDeviceManager::SeatDevices *d =
                manager && seat ? &manager->devices(*seat) : nullptr;
            wl_resource_set_implementation(device, &kDevice, d, unlink);
            if (!d) {
              wl_list_init(wl_resource_get_link(device));
              return;
            }
            wl_list_insert(&d->devices, wl_resource_get_link(device));
            Surface *focus = seat->keyboardFocus();
            if (focus && focus->client() == client)
              sendSelection(device, *seat);
          },
#ifdef WL_DATA_DEVICE_MANAGER_RELEASE_SINCE_VERSION
      .release = destroyResource,
#endif
  };
};

Drag::Drag(DataDeviceManager &manager, Seat &seat, wl_client *client,
           DataSource *source, Surface *icon)
    : manager_(manager), seat_(seat), client_(client), source_(source),
      icon_(icon) {
  if (source)
    sourceDestroying_ = source->destroying.connect([this] {
      source_ = nullptr;
      leave();
      end();
    });
  if (icon)
    iconDestroying_ = icon->destroying.connect([this] {
      icon_ = nullptr;
      iconDestroying_.disconnect();
    });
}

Drag::~Drag() {
  for (DataOffer *offer : offers_)
    offer->drag = nullptr;
  if (icon_)
    icon_->resetRole();
}

void Drag::setFocus(Surface *surface, double x, double y) {
  if (surface == focus_)
    return;
  leave();
  if (!surface || (!source_ && surface->client() != client_))
    return;
  focus_ = surface;
  focusDestroying_ = surface->destroying.connect([this] { leave(); });
  const std::uint32_t serial =
      wl_display_next_serial(wl_client_get_display(surface->client()));
  auto &devices = manager_.devices(seat_);
  forClient(&devices.devices, surface->client(), [&](wl_resource *device) {
    wl_resource *offer = nullptr;
    if (source_) {
      offer = DataDeviceProtocol::createOffer(device, *source_, seat_, true);
      if (!offer)
        return;
      DataOffer *o = DataDeviceProtocol::offer(offer);
      o->drag = this;
      offers_.push_back(o);
      if (wl_resource_get_version(offer) >=
          WL_DATA_OFFER_SOURCE_ACTIONS_SINCE_VERSION)
        wl_data_offer_send_source_actions(offer, source_->actions());
    }
    wl_data_device_send_enter(device, serial, surface->resource(),
                              wl_fixed_from_double(x), wl_fixed_from_double(y),
                              offer);
    if (offer)
      DataDeviceProtocol::choose(*DataDeviceProtocol::offer(offer));
  });
}

void Drag::leave() {
  if (!focus_)
    return;
  forClient(&manager_.devices(seat_).devices, focus_->client(),
            [](wl_resource *device) { wl_data_device_send_leave(device); });
  for (DataOffer *offer : offers_)
    offer->drag = nullptr;
  offers_.clear();
  focus_ = nullptr;
  focusDestroying_.disconnect();
}

void Drag::motion(std::uint32_t timeMs, double x, double y) {
  if (!focus_)
    return;
  forClient(&manager_.devices(seat_).devices, focus_->client(),
            [&](wl_resource *device) {
              wl_data_device_send_motion(device, timeMs,
                                         wl_fixed_from_double(x),
                                         wl_fixed_from_double(y));
            });
}

void Drag::drop(std::uint32_t) {
  const bool taken =
      focus_ && (!source_ || std::ranges::any_of(offers_, [](DataOffer *o) {
        return o->accepted && o->chosen;
      }));
  if (!taken) {
    cancel();
    return;
  }
  forClient(&manager_.devices(seat_).devices, focus_->client(),
            [](wl_resource *device) { wl_data_device_send_drop(device); });
  for (DataOffer *offer : offers_) {
    offer->dropped = true;
    offer->drag = nullptr;
  }
  offers_.clear();
  focus_ = nullptr;
  focusDestroying_.disconnect();
  if (source_)
    source_->dropPerformed();
  end();
}

void Drag::cancel() {
  if (source_)
    source_->cancelled();
  leave();
  end();
}

void Drag::end() {
  sourceDestroying_.disconnect();
  ended.emit();
  manager_.devices(seat_).drag.reset();
}

DataDeviceManager::DataDeviceManager(wl_display *display) {
  wl_list_init(&resources_);
  global_ = wl_global_create(
      display, &wl_data_device_manager_interface, kVersion, this,
      [](wl_client *client, void *data, std::uint32_t version,
         std::uint32_t id) {
        wl_resource *resource =
            wl_resource_create(client, &wl_data_device_manager_interface,
                               static_cast<int>(version), id);
        if (!resource) {
          wl_client_post_no_memory(client);
          return;
        }
        wl_resource_set_implementation(resource, &DataDeviceProtocol::kManager,
                                       data, unlink);
        wl_list_insert(&static_cast<DataDeviceManager *>(data)->resources_,
                       wl_resource_get_link(resource));
      });
}

std::unique_ptr<DataDeviceManager> DataDeviceManager::create(Display &display) {
  std::unique_ptr<DataDeviceManager> manager(
      new DataDeviceManager(display.native()));
  return manager->global_ ? std::move(manager) : nullptr;
}

DataDeviceManager::~DataDeviceManager() {
  for (auto &[seat, devices] : seats_) {
    devices->drag.reset();
    detach(&devices->devices);
  }
  detach(&resources_);
  wl_global_destroy(global_);
}

Drag *DataDeviceManager::drag(Seat &seat) const {
  const auto it = seats_.find(&seat);
  return it == seats_.end() ? nullptr : it->second->drag.get();
}

DataDeviceManager::SeatDevices &DataDeviceManager::devices(Seat &seat) {
  auto &slot = seats_[&seat];
  if (slot)
    return *slot;
  slot = std::make_unique<SeatDevices>(*this, seat);
  SeatDevices *d = slot.get();
  auto toFocus = [this, d] { sendSelection(*d); };
  d->focusChanged = seat.keyboardFocusChanged.connect(toFocus);
  d->selectionChanged = seat.selectionChanged.connect(toFocus);
  d->destroying = seat.destroying.connect([this, d] {
    d->drag.reset();
    detach(&d->devices);
    seats_.erase(&d->seat);
  });
  return *d;
}

void DataDeviceManager::sendSelection(SeatDevices &devices) {
  Surface *focus = devices.seat.keyboardFocus();
  if (!focus)
    return;
  forClient(&devices.devices, focus->client(), [&](wl_resource *device) {
    DataDeviceProtocol::sendSelection(device, devices.seat);
  });
}

} // namespace kwx::wayland
