#pragma once

#include "krakenwx/wayland/seat/Seat.hpp"

#include "wayland/Resources.hpp"

#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>

namespace kwx::wayland {

// Resources per seat (a protocol's devices). A seat going makes its
// resources inert.
class SeatResources {
public:
  struct Entry {
    Seat &seat;
    wl_list devices;
    std::vector<Signal<>::Connection> connections;
  };
  using Setup = std::function<void(Entry &)>;

  // `setup` connects a new entry to its seat; `gone` runs before a seat's
  // devices go inert.
  SeatResources(Setup setup, std::function<void(Entry &)> gone = {})
      : setup_(std::move(setup)), gone_(std::move(gone)) {}
  ~SeatResources() {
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

} // namespace kwx::wayland
