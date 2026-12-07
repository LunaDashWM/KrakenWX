#pragma once

#include "krakenwx/core/EventLoop.hpp"
#include "krakenwx/core/Signal.hpp"
#include "krakenwx/core/UniqueFd.hpp"

#include <memory>
#include <string>
#include <vector>

#include <sys/types.h>

struct libseat;
struct udev;
struct udev_monitor;

namespace kwx::wayland {

class Session;

// A device node opened through the seat: revoked while the session is
// inactive, closed when this goes.
class SessionDevice {
public:
  ~SessionDevice();
  SessionDevice(const SessionDevice &) = delete;
  SessionDevice &operator=(const SessionDevice &) = delete;

  int fd() const { return fd_.get(); }
  dev_t id() const { return id_; }
  const std::string &path() const { return path_; }

private:
  friend Session;
  SessionDevice(Session &session, int seatId, UniqueFd fd, dev_t id,
                std::string path)
      : session_(session), seatId_(seatId), fd_(std::move(fd)), id_(id),
        path_(std::move(path)) {}

  Session &session_;
  int seatId_;
  UniqueFd fd_;
  dev_t id_;
  std::string path_;
};

// The user's seat (libseat: logind, seatd or direct) and udev: device access,
// VT switching and hot-plug of GPUs.
class Session {
public:
  // Waits for the seat to be granted.
  static std::unique_ptr<Session> create(EventLoop &loop);
  ~Session();
  Session(const Session &) = delete;
  Session &operator=(const Session &) = delete;

  bool active() const { return active_; }
  const std::string &seat() const { return seat_; }
  udev *udevContext() const { return udev_; }

  std::unique_ptr<SessionDevice> open(const std::string &path);
  // DRM primary nodes of this seat, the boot GPU first.
  std::vector<std::string> gpus() const;
  bool switchVt(int vt);

  // The session became active (true) or was switched away from (false).
  Signal<bool> activeChanged;
  // A GPU's connectors changed (hot-plug); carries its device number.
  Signal<dev_t> gpuChanged;
  Signal<dev_t> gpuRemoved;

private:
  friend SessionDevice;
  Session() = default;
  void dispatchUdev();

  libseat *seatHandle_ = nullptr;
  udev *udev_ = nullptr;
  udev_monitor *monitor_ = nullptr;
  std::unique_ptr<EventLoop::Source> seatSource_;
  std::unique_ptr<EventLoop::Source> udevSource_;
  std::string seat_;
  bool active_ = false;
};

} // namespace kwx::wayland
