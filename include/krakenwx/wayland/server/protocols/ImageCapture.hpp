#pragma once

#include "krakenwx/core/Geometry.hpp"
#include "krakenwx/core/Matrix.hpp"
#include "krakenwx/core/Region.hpp"
#include "krakenwx/core/Signal.hpp"
#include "krakenwx/gfx/Buffer.hpp"
#include "krakenwx/wayland/server/Display.hpp"

#include <sys/types.h>
#include <wayland-server-core.h>

#include <ctime>
#include <functional>
#include <memory>
#include <vector>

namespace kwx::wayland {

class ForeignToplevel;
class OutputGlobal;
struct ImageCaptureProtocol;

// The buffers a source can be captured into.
struct CaptureConstraints {
  struct DmabufFormat {
    std::uint32_t format;
    // Empty: any modifier.
    std::vector<std::uint64_t> modifiers;
    friend bool operator==(const DmabufFormat &,
                           const DmabufFormat &) = default;
  };
  int width = 0;
  int height = 0;
  // DRM fourccs.
  std::vector<std::uint32_t> shmFormats;
  // 0: no dmabufs.
  dev_t dmabufDevice = 0;
  std::vector<DmabufFormat> dmabufFormats;
  friend bool operator==(const CaptureConstraints &,
                         const CaptureConstraints &) = default;
};

class CaptureFrame;

// Something clients capture (an output, a window). The compositor owns it,
// keeps its constraints current and fills the frames it is asked for.
class CaptureSource {
public:
  explicit CaptureSource(CaptureConstraints constraints)
      : constraints_(std::move(constraints)) {}
  // Stops its sessions; frames in flight fail.
  ~CaptureSource() { destroying.emit(); }
  CaptureSource(const CaptureSource &) = delete;
  CaptureSource &operator=(const CaptureSource &) = delete;

  const CaptureConstraints &constraints() const { return constraints_; }
  void setConstraints(CaptureConstraints constraints);

  // Copy the source into the frame's buffer, then ready() or fail().
  Signal<CaptureFrame &> frameRequested;
  Signal<> constraintsChanged;
  Signal<> destroying;

private:
  CaptureConstraints constraints_;
};

// One capture into a client's buffer.
class CaptureFrame {
public:
  enum class Failure { Unknown, BufferConstraints, Stopped };

  ~CaptureFrame();
  CaptureFrame(const CaptureFrame &) = delete;
  CaptureFrame &operator=(const CaptureFrame &) = delete;

  const std::shared_ptr<gfx::Buffer> &buffer() const { return buffer_; }
  // What to copy, in source pixels: all of it but for wlr region captures.
  const Rect &region() const { return region_; }
  bool paintCursor() const { return paintCursor_; }
  // What changed in the buffer since the client last got it back (ext); the
  // rest still holds the previous capture.
  const Region &bufferDamage() const { return bufferDamage_; }
  // wlr copy_with_damage: answer once the source changed.
  bool waitsForDamage() const { return waitsForDamage_; }
  bool finished() const { return finished_; }

  // `damage`: what changed since the previous frame, in buffer pixels.
  void ready(const Region &damage, Transform transform,
             const timespec &presented);
  void fail(Failure failure = Failure::Unknown);

  // It will not be filled: the client destroyed it, or it failed (its
  // source went, the buffer stopped fitting).
  Signal<> cancelled;

private:
  friend ImageCaptureProtocol;
  enum class Kind { Ext, Wlr };
  CaptureFrame(Kind kind, wl_resource *resource)
      : kind_(kind), resource_(resource) {}

  Kind kind_;
  wl_resource *resource_;
  std::shared_ptr<gfx::Buffer> buffer_;
  Rect region_;
  Region bufferDamage_;
  bool paintCursor_ = false;
  bool waitsForDamage_ = false;
  bool attached_ = false;
  bool captured_ = false;
  bool finished_ = false;
  // Null once the source is gone.
  CaptureSource *source_ = nullptr;
  Signal<>::Connection sourceDestroying_;
  Signal<> gone_;
};

// ext-image-capture-source (outputs, toplevels), ext-image-copy-capture and
// wlr-screencopy over the compositor's CaptureSources. Cursor sessions are
// stopped at once.
class ImageCapture {
public:
  struct Sources {
    std::function<CaptureSource *(OutputGlobal &)> output;
    // Unset: no toplevel captures.
    std::function<CaptureSource *(ForeignToplevel &)> toplevel;
  };
  static std::unique_ptr<ImageCapture> create(Display &display,
                                              Sources sources);
  ~ImageCapture();
  ImageCapture(const ImageCapture &) = delete;
  ImageCapture &operator=(const ImageCapture &) = delete;

private:
  friend ImageCaptureProtocol;
  explicit ImageCapture(Sources sources) : sources_(std::move(sources)) {}

  Sources sources_;
  std::vector<wl_global *> globals_;
  wl_list resources_;
};

} // namespace kwx::wayland
