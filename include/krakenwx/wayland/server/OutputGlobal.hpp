#pragma once

#include "krakenwx/core/Matrix.hpp"
#include "krakenwx/core/Signal.hpp"
#include "krakenwx/scene/Scene.hpp"
#include "krakenwx/wayland/output/Output.hpp"
#include "krakenwx/wayland/server/Display.hpp"

#include <wayland-server-core.h>

#include <memory>
#include <string>
#include <vector>

namespace kwx::wayland {

// What clients are told about an output.
struct OutputInfo {
  std::string name;
  std::string description;
  std::string make;
  std::string model;
  // Millimetres.
  int physicalWidth = 0;
  int physicalHeight = 0;
  Mode mode;
  // In the layout, logical pixels.
  int x = 0;
  int y = 0;
  int logicalWidth = 0;
  int logicalHeight = 0;
  double scale = 1;
  Transform transform = Transform::Normal;
  friend bool operator==(const OutputInfo &, const OutputInfo &) = default;
};

// A wl_output global (v4), and xdg_output for it when XdgOutputManager runs.
class OutputGlobal {
public:
  static std::unique_ptr<OutputGlobal> create(Display &display,
                                              OutputInfo info);
  static OutputGlobal *from(wl_resource *resource);
  // Removed from clients at once, destroyed once they cannot bind it.
  ~OutputGlobal();
  OutputGlobal(const OutputGlobal &) = delete;
  OutputGlobal &operator=(const OutputGlobal &) = delete;

  const OutputInfo &info() const { return info_; }
  // Sends what changed, then done.
  void update(OutputInfo info);
  // The client's wl_output resources for this output.
  std::vector<wl_resource *> resources(wl_client *client) const;
  // Sends `done` to `resource` (wl_output v2 and later).
  void sendDone(wl_resource *resource) const;

  // The part of the scene the output shows: surfaces shown there are told
  // they entered it.
  const scene::Output *sceneOutput() const { return sceneOutput_; }
  void setSceneOutput(const scene::Output *output) { sceneOutput_ = output; }
  // The global for the output showing `output`; nullptr when none is.
  static OutputGlobal *showing(const scene::Output &output);

  // A client bound it, before `done`: extensions send their part.
  Signal<wl_resource *> bound;
  // update() changed it, before `done`.
  Signal<> changed;
  Signal<> destroying;

private:
  friend struct OutputProtocol;
  OutputGlobal(wl_display *display, OutputInfo info);
  void send(wl_resource *resource, const OutputInfo *previous) const;

  wl_display *display_;
  wl_global *global_ = nullptr;
  OutputInfo info_;
  wl_list resources_;
  const scene::Output *sceneOutput_ = nullptr;
};

} // namespace kwx::wayland
