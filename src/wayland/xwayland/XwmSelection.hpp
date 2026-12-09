#pragma once

#include "krakenwx/core/EventLoop.hpp"
#include "krakenwx/core/Signal.hpp"

#include <xcb/xcb.h>

#include <array>
#include <memory>
#include <string>
#include <unordered_map>

namespace kwx::wayland {

class Seat;
class Xwm;
struct XSelection;

// The clipboard and primary selection shared between X clients and a seat.
class XwmSelections {
public:
  explicit XwmSelections(Xwm &xwm);
  ~XwmSelections();

  void setSeat(Seat *seat);
  // Consumes selection events.
  bool handle(const xcb_generic_event_t *event);

private:
  friend XSelection;
  std::string mimeOf(xcb_atom_t target);
  xcb_atom_t atomOf(const std::string &mime);

  Xwm &xwm_;
  std::uint8_t xfixesEvent_ = 0;
  xcb_atom_t transferProperty_ = 0;
  Seat *seat_ = nullptr;
  std::array<std::unique_ptr<XSelection>, 2> selections_;
  std::unordered_map<xcb_atom_t, std::string> names_;
  std::unordered_map<std::string, xcb_atom_t> atoms_;
  Signal<>::Connection selectionChanged_;
  Signal<>::Connection primaryChanged_;
  Signal<>::Connection seatDestroying_;
};

} // namespace kwx::wayland
