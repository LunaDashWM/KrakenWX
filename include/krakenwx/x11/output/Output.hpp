#pragma once

#include "krakenwx/core/Region.hpp"
#include "krakenwx/gfx/Device.hpp"
#include "krakenwx/xproto/Present.hpp"

#include <memory>
#include <string>
#include <vector>

namespace kwx::x11 {

class Connection;
class WindowManager;

// A RandR monitor: a part of the screen.
struct Monitor {
  std::string name;
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;
  bool primary = false;
  friend bool operator==(const Monitor &, const Monitor &) = default;
};

// The screen the X11 session composites into: Composite's overlay window,
// presented with DRI3 and Present and timed by Present, laid out by RandR.
class Output {
public:
  // The window manager leaves the overlay alone.
  static std::unique_ptr<Output> create(Connection &connection,
                                        WindowManager &windowManager);
  ~Output();
  Output(const Output &) = delete;
  Output &operator=(const Output &) = delete;

  // The device the X server renders with, and what it takes.
  gfx::Device &device() const { return *device_; }
  const gfx::FormatSet &formats() const { return formats_; }
  int width() const { return width_; }
  int height() const { return height_; }
  const std::vector<Monitor> &monitors() const { return monitors_; }
  xcb_window_t overlay() const { return overlay_; }

  // A frame of the whole screen; see xproto::PresentTarget.
  void present(gfx::BufferLock buffer, Region damage, UniqueFd fence,
               bool tearing);
  void requestFrame() { target_->requestFrame(); }
  // Asks the driver for variable refresh while the compositor presents
  // (_VARIABLE_REFRESH on the overlay; drivers without it ignore it).
  void setVariableRefresh(bool enabled);

  Signal<> frame;
  Signal<const xproto::PresentTarget::Completion &> presented;
  // The screen size or the monitors changed.
  Signal<> changed;

private:
  explicit Output(Connection &connection) : connection_(connection) {}
  bool init(WindowManager &windowManager);
  void readMonitors();

  Connection &connection_;
  std::unique_ptr<gfx::Device> device_;
  gfx::FormatSet formats_;
  xcb_window_t overlay_ = 0;
  int width_ = 0;
  int height_ = 0;
  std::vector<Monitor> monitors_;
  std::uint8_t randrEvent_ = 0;
  std::unique_ptr<xproto::PresentTarget> target_;
  Signal<const xcb_generic_event_t &>::Connection events_;
  Signal<const xproto::PresentTarget::Completion &>::Connection completed_;
  Signal<>::Connection framed_;
};

} // namespace kwx::x11
