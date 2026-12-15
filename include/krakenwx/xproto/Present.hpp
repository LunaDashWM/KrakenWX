#pragma once

#include "krakenwx/core/EventLoop.hpp"
#include "krakenwx/core/Region.hpp"
#include "krakenwx/core/UniqueFd.hpp"
#include "krakenwx/gfx/Buffer.hpp"
#include "krakenwx/gfx/Format.hpp"

#include <xcb/xcb.h>

#include <sys/types.h>

#include <cstdint>
#include <memory>
#include <unordered_map>

namespace kwx::xproto {

// The device the X server renders with (DRI3), 0 when it says none.
dev_t dri3Device(xcb_connection_t *connection, xcb_window_t root);
// What DRI3 takes for windows of `depth`: XRGB/ARGB8888 with the screen's
// modifiers (or the implicit one).
gfx::FormatSet dri3Formats(xcb_connection_t *connection, xcb_window_t root,
                           std::uint8_t depth);
// A pixmap's storage as a dmabuf (a composited window's content); nullptr
// when DRI3 cannot export it.
std::shared_ptr<gfx::Buffer> bufferFromPixmap(xcb_connection_t *connection,
                                              xcb_pixmap_t pixmap);

// Shows dmabufs on a window through DRI3 pixmaps and Present: what the
// nested X11 platform and the X11 session's overlay present with.
class PresentTarget {
public:
  PresentTarget(xcb_connection_t *connection, EventLoop &loop,
                xcb_window_t window, std::uint8_t depth);
  ~PresentTarget();
  PresentTarget(const PresentTarget &) = delete;
  PresentTarget &operator=(const PresentTarget &) = delete;

  // Shows `buffer` once `fence` (none: at once) signals; `damage` empty means
  // all of it. `async` tears instead of waiting for vblank.
  void present(gfx::BufferLock buffer, Region damage, UniqueFd fence,
               bool async);
  // `frame` when it is time to render: after the presents in flight, or at
  // the next vblank.
  void requestFrame();
  // Present events of this window; false for others.
  bool handle(const xcb_generic_event_t *event);

  struct Completion {
    // CLOCK_MONOTONIC.
    std::uint64_t microseconds;
    std::uint64_t msc;
    bool presented;
    bool flipped;
    bool async;
  };
  Signal<const Completion &> completed;
  Signal<> frame;

private:
  struct Imported {
    xcb_pixmap_t pixmap;
    gfx::BufferLock held;
    Signal<>::Connection destroying;
  };
  struct Frame {
    gfx::BufferLock buffer;
    Region damage;
    bool async;
  };
  xcb_pixmap_t import(const gfx::BufferLock &lock);
  void submit(const Frame &frame);
  void framed();

  xcb_connection_t *c_;
  EventLoop &loop_;
  xcb_window_t window_;
  std::uint8_t depth_;
  std::uint8_t opcode_;
  std::uint32_t eid_;
  std::unordered_map<const gfx::Buffer *, std::unique_ptr<Imported>> imported_;
  // Declared before its watch, so the watch is destroyed first.
  UniqueFd fence_;
  std::unique_ptr<EventLoop::Source> fenceSource_;
  std::uint32_t serial_ = 0;
  int inFlight_ = 0;
  bool async_ = false;
  bool notifyPending_ = false;
  bool frameRequested_ = false;
};

} // namespace kwx::xproto
