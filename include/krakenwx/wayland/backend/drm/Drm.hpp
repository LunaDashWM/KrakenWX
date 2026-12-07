#pragma once

#include "krakenwx/core/EventLoop.hpp"
#include "krakenwx/wayland/backend/Backend.hpp"
#include "krakenwx/wayland/session/Session.hpp"

#include <memory>
#include <vector>

namespace kwx::wayland::drm {

class Kms;
class Output;

// Displays on one GPU through atomic KMS: page flips paced by vblank events,
// tearing (async flips), VRR, HDR10, gamma and colour matrices in the display
// engine, and a cursor plane.
class Backend final : public wayland::Backend {
public:
  // The seat's boot GPU, opened through the session.
  static std::unique_ptr<Backend> create(EventLoop &loop, Session &session);
  // A KMS fd of the caller's: a DRM lease, or read-only probing.
  static std::unique_ptr<Backend> create(EventLoop &loop, UniqueFd fd);
  ~Backend() override;

  bool start() override;
  gfx::Device &device() override { return *device_; }

  // Connected displays.
  std::vector<wayland::Output *> outputs() const;
  int fd() const;

private:
  Backend(EventLoop &loop, Session *session,
          std::unique_ptr<SessionDevice> card, UniqueFd fd);
  bool init();
  void scan();
  void activeChanged(bool active);

  EventLoop &loop_;
  Session *session_;
  std::unique_ptr<SessionDevice> card_;
  UniqueFd ownFd_;
  std::unique_ptr<Kms> kms_;
  std::unique_ptr<gfx::Device> device_;
  std::vector<std::unique_ptr<Output>> outputs_;
  std::unique_ptr<EventLoop::Source> source_;
  Signal<bool>::Connection active_;
  Signal<dev_t>::Connection changed_;
  bool started_ = false;
};

} // namespace kwx::wayland::drm
