#pragma once

#include "krakenwx/wayland/server/Display.hpp"

#include <wayland-server-core.h>

#include <memory>

namespace kwx::wayland {

namespace selection {
class SeatDevices;
}

// zwp_primary_selection_device_manager_v1: middle-click paste. The seat's
// primary selection is offered to the client with keyboard focus.
class PrimarySelectionManager {
public:
  static std::unique_ptr<PrimarySelectionManager> create(Display &display);
  ~PrimarySelectionManager();
  PrimarySelectionManager(const PrimarySelectionManager &) = delete;
  PrimarySelectionManager &operator=(const PrimarySelectionManager &) = delete;

private:
  struct Protocol;
  explicit PrimarySelectionManager(wl_display *display);

  wl_global *global_ = nullptr;
  wl_list resources_;
  std::unique_ptr<selection::SeatDevices> seats_;
};

// ext-data-control-v1: clipboard managers read and set a seat's selection
// and primary selection without focus. Privileged.
class DataControlManager {
public:
  static std::unique_ptr<DataControlManager> create(Display &display);
  ~DataControlManager();
  DataControlManager(const DataControlManager &) = delete;
  DataControlManager &operator=(const DataControlManager &) = delete;

private:
  struct Protocol;
  explicit DataControlManager(wl_display *display);

  wl_global *global_ = nullptr;
  wl_list resources_;
  std::unique_ptr<selection::SeatDevices> seats_;
};

} // namespace kwx::wayland
