#pragma once

#include "krakenwx/wayland/seat/Seat.hpp"

#include <memory>
#include <unordered_map>
#include <vector>

namespace kwx::wayland {

class DataDeviceManager;
struct DataDeviceProtocol;
struct DataOffer;

// A drag a client started (wl_data_device.start_drag). The seat's pointer
// focus is cleared when it starts: the compositor routes the pointer here
// until it ends, then focuses again.
class Drag {
public:
  ~Drag();
  Drag(const Drag &) = delete;
  Drag &operator=(const Drag &) = delete;

  Seat &seat() const { return seat_; }
  wl_client *client() const { return client_; }
  // nullptr for a drag inside one client.
  DataSource *source() const { return source_; }
  Surface *icon() const { return icon_; }
  // Where the icon's origin is relative to the pointer, moved by its commits.
  int iconX() const { return iconX_; }
  int iconY() const { return iconY_; }

  Surface *focus() const { return focus_; }
  // Surface-local coordinates.
  void setFocus(Surface *surface, double x, double y);
  void motion(std::uint32_t timeMs, double x, double y);
  // Drops on the focus when it accepted a type and an action, cancels
  // otherwise. Either way the drag ends.
  void drop(std::uint32_t timeMs);
  void cancel();

  // The drag is over and is destroyed once the handlers return.
  Signal<> ended;

private:
  friend DataDeviceProtocol;
  friend class DataDeviceManager;
  Drag(DataDeviceManager &manager, Seat &seat, wl_client *client,
       DataSource *source, Surface *icon);
  void leave();
  void end();

  DataDeviceManager &manager_;
  Seat &seat_;
  wl_client *client_;
  DataSource *source_;
  Surface *icon_;
  int iconX_ = 0;
  int iconY_ = 0;
  Surface *focus_ = nullptr;
  std::vector<DataOffer *> offers_;
  Signal<>::Connection sourceDestroying_;
  Signal<>::Connection iconDestroying_;
  Signal<>::Connection focusDestroying_;
};

// wl_data_device_manager (v3, or v4 where libwayland has it): the clipboard and
// drag and drop on every seat.
class DataDeviceManager {
public:
  static std::unique_ptr<DataDeviceManager> create(Display &display);
  ~DataDeviceManager();
  DataDeviceManager(const DataDeviceManager &) = delete;
  DataDeviceManager &operator=(const DataDeviceManager &) = delete;

  Drag *drag(Seat &seat) const;

  Signal<Drag &> dragStarted;

private:
  friend DataDeviceProtocol;
  friend Drag;
  struct SeatDevices;
  explicit DataDeviceManager(wl_display *display);
  SeatDevices &devices(Seat &seat);
  void sendSelection(SeatDevices &devices);

  wl_global *global_ = nullptr;
  // Bound managers, linked through wl_resource_get_link().
  wl_list resources_;
  std::unordered_map<Seat *, std::unique_ptr<SeatDevices>> seats_;
};

} // namespace kwx::wayland
