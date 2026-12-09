#pragma once

#include "krakenwx/wayland/seat/Seat.hpp"

#include "wayland/Resources.hpp"

namespace kwx::wayland::selection {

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

} // namespace kwx::wayland::selection
