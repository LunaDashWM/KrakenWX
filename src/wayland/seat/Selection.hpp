#pragma once

#include "krakenwx/wayland/seat/Seat.hpp"

#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>

namespace kwx::wayland::selection {

template <typename F> void forClient(wl_list *list, wl_client *client, F f) {
  wl_resource *resource;
  wl_resource_for_each(resource, list) if (wl_resource_get_client(resource) ==
                                           client) f(resource);
}

// Unlinks resources and drops their user data, so their requests do nothing.
inline void detach(wl_list *list) {
  wl_resource *resource, *next;
  wl_resource_for_each_safe(resource, next, list) {
    wl_resource_set_user_data(resource, nullptr);
    wl_list_remove(wl_resource_get_link(resource));
    wl_list_init(wl_resource_get_link(resource));
  }
}

inline void unlink(wl_resource *resource) {
  wl_list_remove(wl_resource_get_link(resource));
}

// A source made by a client: its requests fill the mime types, its events
// are the generated send and cancelled functions.
template <auto Send, auto Cancel> class ClientSource final : public DataSource {
public:
  explicit ClientSource(wl_resource *resource) : resource(resource) {}
  void send(const std::string &mime, UniqueFd fd) override {
    Send(resource, mime.c_str(), fd.get());
  }
  void cancelled() override { Cancel(resource); }

  wl_resource *resource;
  bool used = false;
};

// An offer of a seat's selection or primary selection: it reads only while
// its source is still the one set.
struct Offer {
  DataSource *source;
  Seat *seat;
  bool primary;
  Signal<>::Connection sourceDestroying;

  Offer(DataSource &s, Seat &seat, bool primary)
      : source(&s), seat(&seat), primary(primary) {
    sourceDestroying = s.destroying.connect([this] { source = nullptr; });
  }
  void receive(const char *mime, int fd) {
    UniqueFd data(fd);
    if (source &&
        source == (primary ? seat->primarySelection() : seat->selection()))
      source->send(mime, std::move(data));
  }
};

// Device resources per seat. A seat going makes its devices inert.
class SeatDevices {
public:
  struct Entry {
    Seat &seat;
    wl_list devices;
    std::vector<Signal<>::Connection> connections;
  };
  using Setup = std::function<void(Entry &)>;

  // `setup` connects a new entry to its seat; `gone` runs before a seat's
  // devices go inert.
  SeatDevices(Setup setup, std::function<void(Entry &)> gone = {})
      : setup_(std::move(setup)), gone_(std::move(gone)) {}
  ~SeatDevices() {
    for (auto &[seat, entry] : entries_)
      detach(&entry->devices);
  }

  Entry &operator[](Seat &seat) {
    auto &slot = entries_[&seat];
    if (slot)
      return *slot;
    slot.reset(new Entry{seat, {}, {}});
    Entry *entry = slot.get();
    wl_list_init(&entry->devices);
    setup_(*entry);
    entry->connections.push_back(seat.destroying.connect([this, entry] {
      if (gone_)
        gone_(*entry);
      detach(&entry->devices);
      entries_.erase(&entry->seat);
    }));
    return *entry;
  }

private:
  Setup setup_;
  std::function<void(Entry &)> gone_;
  std::unordered_map<Seat *, std::unique_ptr<Entry>> entries_;
};

} // namespace kwx::wayland::selection
