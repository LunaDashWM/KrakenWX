#pragma once

#include "krakenwx/wayland/output/Output.hpp"
#include "krakenwx/wayland/server/Display.hpp"

#include <wayland-server-core.h>

#include <memory>
#include <unordered_map>

struct wl_global;

namespace kwx::wayland {

class OutputGlobal;
class Surface;

// wp_presentation: tells clients when their content reached the screen.
// Feedback follows a surface's commits; a surface's frameSubmitted (or the
// compositor, through submitted()) says which output showed the content,
// and the compositor says when that output presented it.
class PresentationTime {
public:
  static std::unique_ptr<PresentationTime> create(Display &display);
  ~PresentationTime();
  PresentationTime(const PresentationTime &) = delete;
  PresentationTime &operator=(const PresentationTime &) = delete;

  // A frame showing the surface's current content went to `output`.
  void submitted(Surface &surface, OutputGlobal &output);
  // The frame last submitted to `output` reached the screen (or was dropped).
  void presented(OutputGlobal &output, const Presentation &presentation);

private:
  friend struct PresentationProtocol;
  struct Tracked;
  struct Submitted;
  PresentationTime() = default;
  Tracked &track(Surface &surface);

  wl_global *global_ = nullptr;
  std::unordered_map<Surface *, std::unique_ptr<Tracked>> surfaces_;
  std::unordered_map<OutputGlobal *, std::unique_ptr<Submitted>> outputs_;
};

} // namespace kwx::wayland
