#include "krakenwx/wayland/session/Session.hpp"

#include "krakenwx/core/Log.hpp"

extern "C" {
#include <libseat.h>
}
#include <libudev.h>

#include <fcntl.h>
#include <sys/stat.h>

#include <cstring>

namespace kwx::wayland {

SessionDevice::~SessionDevice() {
  libseat_close_device(session_.seatHandle_, seatId_);
}

std::unique_ptr<Session> Session::create(EventLoop &loop) {
  std::unique_ptr<Session> session(new Session);
  Session *self = session.get();
  static libseat_seat_listener kListener = {
      .enable_seat =
          [](libseat *seat, void *data) {
            auto *s = static_cast<Session *>(data);
            s->active_ = true;
            logInfo("session: %s active", libseat_seat_name(seat));
            s->activeChanged.emit(true);
          },
      .disable_seat =
          [](libseat *seat, void *data) {
            auto *s = static_cast<Session *>(data);
            s->active_ = false;
            logInfo("session: %s inactive (switched away)",
                    libseat_seat_name(seat));
            s->activeChanged.emit(false);
            libseat_disable_seat(seat);
          },
  };
  libseat_set_log_level(LIBSEAT_LOG_LEVEL_ERROR);
  self->seatHandle_ = libseat_open_seat(&kListener, self);
  if (!self->seatHandle_) {
    logCritical("session: no seat (%s)", std::strerror(errno));
    return nullptr;
  }
  self->seat_ = libseat_seat_name(self->seatHandle_);
  const int fd = libseat_get_fd(self->seatHandle_);
  self->seatSource_ =
      loop.watch(fd, EventLoop::Readable, [self](std::uint32_t) {
        if (libseat_dispatch(self->seatHandle_, 0) < 0)
          logCritical("session: seat dispatch failed");
      });
  // The seat is granted asynchronously; nothing works until it is.
  while (!self->active_)
    if (libseat_dispatch(self->seatHandle_, -1) < 0) {
      logCritical("session: seat not granted");
      return nullptr;
    }

  self->udev_ = udev_new();
  self->monitor_ = udev_monitor_new_from_netlink(self->udev_, "udev");
  if (!self->monitor_)
    return nullptr;
  udev_monitor_filter_add_match_subsystem_devtype(self->monitor_, "drm",
                                                  nullptr);
  udev_monitor_enable_receiving(self->monitor_);
  self->udevSource_ =
      loop.watch(udev_monitor_get_fd(self->monitor_), EventLoop::Readable,
                 [self](std::uint32_t) { self->dispatchUdev(); });
  return session;
}

Session::~Session() {
  udevSource_.reset();
  seatSource_.reset();
  if (monitor_)
    udev_monitor_unref(monitor_);
  if (udev_)
    udev_unref(udev_);
  if (seatHandle_)
    libseat_close_seat(seatHandle_);
}

std::unique_ptr<SessionDevice> Session::open(const std::string &path) {
  int fd = -1;
  const int id = libseat_open_device(seatHandle_, path.c_str(), &fd);
  if (id < 0) {
    logWarning("session: cannot open %s (%s)", path.c_str(),
               std::strerror(errno));
    return nullptr;
  }
  struct stat st{};
  fstat(fd, &st);
  return std::unique_ptr<SessionDevice>(
      new SessionDevice(*this, id, UniqueFd(fd), st.st_rdev, path));
}

std::vector<std::string> Session::gpus() const {
  std::vector<std::string> paths;
  udev_enumerate *enumerate = udev_enumerate_new(udev_);
  udev_enumerate_add_match_subsystem(enumerate, "drm");
  udev_enumerate_add_match_sysname(enumerate, "card[0-9]*");
  udev_enumerate_scan_devices(enumerate);
  udev_list_entry *entry;
  udev_list_entry_foreach(entry, udev_enumerate_get_list_entry(enumerate)) {
    udev_device *device =
        udev_device_new_from_syspath(udev_, udev_list_entry_get_name(entry));
    if (!device)
      continue;
    const char *seat = udev_device_get_property_value(device, "ID_SEAT");
    const char *node = udev_device_get_devnode(device);
    if (node && seat_ == (seat ? seat : "seat0")) {
      udev_device *pci =
          udev_device_get_parent_with_subsystem_devtype(device, "pci", nullptr);
      const char *bootVga =
          pci ? udev_device_get_sysattr_value(pci, "boot_vga") : nullptr;
      if (bootVga && std::strcmp(bootVga, "1") == 0)
        paths.insert(paths.begin(), node);
      else
        paths.emplace_back(node);
    }
    udev_device_unref(device);
  }
  udev_enumerate_unref(enumerate);
  return paths;
}

bool Session::switchVt(int vt) {
  return libseat_switch_session(seatHandle_, vt) == 0;
}

void Session::dispatchUdev() {
  udev_device *device = udev_monitor_receive_device(monitor_);
  if (!device)
    return;
  const char *sysname = udev_device_get_sysname(device);
  const char *action = udev_device_get_action(device);
  if (sysname && action && std::strncmp(sysname, "card", 4) == 0) {
    const dev_t id = udev_device_get_devnum(device);
    if (std::strcmp(action, "change") == 0)
      gpuChanged.emit(id);
    else if (std::strcmp(action, "remove") == 0)
      gpuRemoved.emit(id);
  }
  udev_device_unref(device);
}

} // namespace kwx::wayland
