#pragma once

#include "krakenwx/core/EventLoop.hpp"
#include "krakenwx/core/UniqueFd.hpp"
#include "krakenwx/wayland/platform/NestedInput.hpp"
#include "krakenwx/wayland/platform/Platform.hpp"

#include <memory>
#include <string>
#include <vector>

struct xcb_connection_t;
struct xkb_context;

namespace kwx::wayland::nested {

class X11Output;

// Outputs as windows of an X server (development, testing): frames go over
// DRI3 and Present, input comes from XInput 2 and XKB.
class X11Platform final : public wayland::Platform {
public:
  // Connects to `display` (DISPLAY when empty).
  static std::unique_ptr<X11Platform> create(EventLoop &loop,
                                             const std::string &display = {});
  // Over a socket already connected to the server.
  static std::unique_ptr<X11Platform> create(EventLoop &loop, UniqueFd socket);
  ~X11Platform() override;

  bool start() override;
  gfx::Device &device() override { return *device_; }

  // A new window; a fullscreen one takes the size the window manager gives
  // it. Committing another mode resizes the window.
  wayland::Output &addOutput(int width = 1280, int height = 720,
                             bool fullscreen = false);

  NestedInput input;

private:
  friend X11Output;
  explicit X11Platform(EventLoop &loop);
  bool init(xcb_connection_t *connection);
  void handle(const void *event);
  void sendKeymap();
  X11Output *outputOf(std::uint32_t window) const;

  EventLoop &loop_;
  xcb_connection_t *connection_ = nullptr;
  xkb_context *xkb_ = nullptr;
  std::unique_ptr<gfx::Device> device_;
  gfx::FormatSet formats_;
  std::vector<std::unique_ptr<X11Output>> outputs_;
  std::unique_ptr<EventLoop::Source> source_;
  Signal<>::Connection flush_;
  std::uint32_t root_ = 0;
  std::uint32_t visual_ = 0;
  std::uint8_t depth_ = 0;
  std::uint32_t cursor_ = 0;
  std::uint32_t deleteWindow_ = 0;
  std::uint32_t protocols_ = 0;
  std::uint32_t netWmName_ = 0;
  std::uint32_t utf8String_ = 0;
  std::uint32_t netWmState_ = 0;
  std::uint32_t netWmStateFullscreen_ = 0;
  std::uint8_t inputOpcode_ = 0;
  std::uint8_t xkbEvent_ = 0;
  std::int32_t keyboard_ = -1;
  X11Output *pointerOutput_ = nullptr;
  bool started_ = false;
  int next_ = 1;
};

} // namespace kwx::wayland::nested
