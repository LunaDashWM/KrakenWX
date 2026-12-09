#pragma once

#include "krakenwx/core/EventLoop.hpp"
#include "krakenwx/wayland/platform/NestedInput.hpp"
#include "krakenwx/wayland/platform/Platform.hpp"

#include <memory>
#include <string>
#include <vector>

struct wl_display;

namespace kwx::wayland::nested {

class WaylandOutput;
struct WaylandHost;

// Outputs as windows of a host Wayland compositor (development, testing):
// frames go over linux-dmabuf, timing from presentation-time, input from the
// host's seat.
class WaylandPlatform final : public wayland::Platform {
public:
  // Connects to `display` (WAYLAND_DISPLAY when empty).
  static std::unique_ptr<WaylandPlatform>
  create(EventLoop &loop, const std::string &display = {});
  ~WaylandPlatform() override;

  bool start() override;
  gfx::Device &device() override { return *device_; }

  // A new window, `width`x`height` until the host resizes it; a fullscreen
  // one takes the size the host gives it. Committing another mode resizes
  // the window.
  wayland::Output &addOutput(int width = 1280, int height = 720,
                             bool fullscreen = false);

  NestedInput input;

private:
  friend WaylandOutput;
  friend WaylandHost;
  explicit WaylandPlatform(EventLoop &loop);
  bool connect(const std::string &display);

  EventLoop &loop_;
  std::unique_ptr<WaylandHost> host_;
  std::unique_ptr<gfx::Device> device_;
  std::vector<std::unique_ptr<WaylandOutput>> outputs_;
  std::unique_ptr<EventLoop::Source> source_;
  Signal<>::Connection flush_;
  bool started_ = false;
  int next_ = 1;
};

} // namespace kwx::wayland::nested
