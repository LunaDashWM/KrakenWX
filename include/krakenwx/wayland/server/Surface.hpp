#pragma once

#include "krakenwx/core/Geometry.hpp"
#include "krakenwx/core/Matrix.hpp"
#include "krakenwx/core/Region.hpp"
#include "krakenwx/core/Signal.hpp"
#include "krakenwx/gfx/Buffer.hpp"
#include "krakenwx/render/Types.hpp"
#include "krakenwx/wayland/server/Display.hpp"

#include <wayland-server-core.h>

#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <vector>

namespace kwx::wayland {

class OutputGlobal;
class Surface;
class Subsurface;

// What a commit applies. Fields not set keep the current value.
struct SurfaceState {
  enum Field : std::uint32_t {
    BufferField = 1 << 0,
    DamageField = 1 << 1,
    OpaqueField = 1 << 2,
    InputField = 1 << 3,
    TransformField = 1 << 4,
    ScaleField = 1 << 5,
    OffsetField = 1 << 6,
    ViewportSourceField = 1 << 7,
    ViewportDestinationField = 1 << 8,
    AlphaField = 1 << 9,
    TearingField = 1 << 10,
    ContentTypeField = 1 << 11,
    BlurField = 1 << 12,
  };
  enum class ContentType : std::uint8_t { None, Photo, Video, Game };

  SurfaceState();
  ~SurfaceState();
  SurfaceState(const SurfaceState &) = delete;
  SurfaceState &operator=(const SurfaceState &) = delete;

  std::uint32_t fields = 0;
  std::shared_ptr<gfx::Buffer> buffer;
  // Surface-local and buffer-local damage, as the client sent them.
  Region damage;
  Region bufferDamage;
  Region opaque;
  // nullopt: the whole surface takes input.
  std::optional<Region> input;
  Transform transform = Transform::Normal;
  int scale = 1;
  int dx = 0;
  int dy = 0;
  // In buffer coordinates after transform and scale; nullopt: all of it.
  std::optional<render::Box> viewportSource;
  // Surface size; 0: from the source or the buffer.
  int viewportWidth = 0;
  int viewportHeight = 0;
  // alpha-modifier: multiplies the surface's alpha.
  float alpha = 1;
  // tearing-control: the client takes tearing for lower latency.
  bool tearing = false;
  ContentType contentType = ContentType::None;
  // ext-background-effect: where to blur what is behind the surface;
  // empty for none.
  Region blur;
  // wl_callback resources, linked through wl_resource_get_link().
  wl_list frameCallbacks;
};

// Something a surface is (toplevel, popup, cursor, layer...). A surface takes
// one role for its whole life.
class SurfaceRole {
public:
  virtual ~SurfaceRole() = default;
  virtual const char *name() const = 0;
  // Before `pending` becomes current; false refuses the commit (the role
  // posted an error).
  virtual bool precommit(const SurfaceState &) { return true; }
  // After the commit was applied.
  virtual void applied() {}
};

// A wl_surface.
class Surface {
public:
  static Surface *from(wl_resource *resource);
  ~Surface();
  Surface(const Surface &) = delete;
  Surface &operator=(const Surface &) = delete;

  wl_resource *resource() const { return resource_; }
  wl_client *client() const { return wl_resource_get_client(resource_); }

  const SurfaceState &current() const { return current_; }
  // The next commit's state, for protocol extensions (viewporter...).
  SurfaceState &pending() { return pending_; }
  const std::shared_ptr<gfx::Buffer> &buffer() const { return current_.buffer; }
  // Surface-local size of what is on screen; 0x0 without a buffer.
  int width() const { return width_; }
  int height() const { return height_; }
  // What changed in the last commit, in buffer pixels (for uploads).
  const Region &bufferDamage() const { return bufferDamage_; }
  // The part of the buffer that is shown, in buffer pixels.
  render::Box sourceBox() const;
  bool hasBuffer() const { return current_.buffer != nullptr; }

  SurfaceRole *role() const { return role_.get(); }
  // Gives the surface `role` unless it has another; posts `error` on
  // `errorResource` and returns false when it does.
  bool setRole(std::unique_ptr<SurfaceRole> role, wl_resource *errorResource,
               std::uint32_t error);
  // The role object goes (its protocol object was destroyed); the role name
  // stays.
  void resetRole();
  const char *roleName() const { return roleName_; }

  // Subsurfaces in stacking order, with nullptr where this surface is.
  const std::vector<Subsurface *> &stack() const { return stack_; }
  Subsurface *subsurface() const { return subsurface_; }

  // Sends wl_callback.done to the callbacks of what is on screen.
  void sendFrameDone(std::uint32_t milliseconds);
  void sendEnter(wl_resource *output);
  void sendLeave(wl_resource *output);
  // The scale the compositor wants buffers at (that of the outputs it is
  // on); wl_surface gets it rounded up, fractional-scale exactly.
  double preferredScale() const { return preferredScale_; }
  void setPreferredScale(double scale);

  // Holds the commit being validated back until unlock(): explicit sync,
  // FIFO barriers and commit timing. Later commits queue behind it.
  std::uint64_t lockPending();
  void unlock(std::uint64_t lock);
  // The last commit that left the queue (applied, or cached by a
  // synchronized subsurface).
  std::uint64_t commitId() const { return proceeded_; }

  // Before a commit is taken: protocol extensions check `pending` and set
  // the flag to false after posting an error.
  Signal<const SurfaceState &, bool &> validating;
  // After a commit became current (also for cached subsurface states).
  Signal<> committed;
  Signal<Subsurface &> newSubsurface;
  Signal<> preferredScaleChanged;
  // A frame of the output showing its current content went out (from a
  // SurfaceTree on an output with a global).
  Signal<OutputGlobal &> frameSubmitted;
  // An output showing the surface refreshed (sendFrameDone): FIFO barriers
  // clear.
  Signal<> refreshed;
  // A commit waits for the next refresh: what shows the surface should
  // paint a frame even when nothing on screen changed.
  Signal<> refreshNeeded;
  Signal<> destroying;

private:
  friend class Subsurface;
  friend struct SurfaceProtocol;
  friend struct CompositorProtocol;
  Surface(wl_client *client, std::uint32_t version, std::uint32_t id);
  void commit();
  // A commit that passed validation and its locks.
  void proceed(SurfaceState &state);
  // Applies `state` (pending or cached) and the cached states of
  // synchronized subsurfaces below.
  void apply(SurfaceState &state);

  wl_resource *resource_;
  SurfaceState pending_;
  SurfaceState current_;
  Region bufferDamage_;
  int width_ = 0;
  int height_ = 0;
  std::unique_ptr<SurfaceRole> role_;
  const char *roleName_ = nullptr;
  std::vector<Subsurface *> stack_{nullptr};
  std::vector<Subsurface *> pendingStack_{nullptr};
  struct Queued {
    std::uint64_t id;
    int locks;
    std::unique_ptr<SurfaceState> state;
    std::vector<Subsurface *> stack;
  };
  std::deque<Queued> queue_;
  std::uint64_t commits_ = 0;
  std::uint64_t proceeded_ = 0;
  int pendingLocks_ = 0;
  Subsurface *subsurface_ = nullptr;
  double preferredScale_ = 1;
};

// wl_subsurface: a surface placed relative to its parent and stacked with it.
class Subsurface final : public SurfaceRole {
public:
  ~Subsurface() override;
  const char *name() const override { return "wl_subsurface"; }

  Surface &surface() const { return surface_; }
  Surface *parent() const { return parent_; }
  int x() const { return x_; }
  int y() const { return y_; }
  bool synchronized() const;
  // Shown: it has a buffer and its parent is shown.
  bool mapped() const;

  Signal<> destroying;

private:
  friend class Surface;
  friend struct SubsurfaceProtocol;
  friend struct CompositorProtocol;
  Subsurface(Surface &surface, Surface &parent, wl_resource *resource);
  void setPosition(int x, int y);
  // Above or below `sibling` (nullptr: the parent) in the parent's next
  // stacking order.
  void place(Subsurface *sibling, bool above);
  void setSync(bool sync);
  void parentCommitted();

  Surface &surface_;
  Surface *parent_;
  wl_resource *resource_;
  int x_ = 0;
  int y_ = 0;
  int pendingX_ = 0;
  int pendingY_ = 0;
  bool positionPending_ = false;
  bool sync_ = true;
  // A commit made while synchronized, applied with the parent's.
  SurfaceState cached_;
  bool hasCached_ = false;
  Signal<>::Connection parentDestroying_;
};

// wl_compositor, wl_subcompositor, wl_region and wl_shm.
class Compositor {
public:
  // `shmFormats`: DRM fourccs the renderer uploads.
  static std::unique_ptr<Compositor>
  create(Display &display, const std::vector<std::uint32_t> &shmFormats);
  ~Compositor();
  Compositor(const Compositor &) = delete;
  Compositor &operator=(const Compositor &) = delete;

  Signal<Surface &> newSurface;

private:
  friend struct CompositorProtocol;
  Compositor() { wl_list_init(&resources_); }
  wl_global *compositor_ = nullptr;
  wl_global *subcompositor_ = nullptr;
  wl_list resources_;
};

// The region of a wl_region resource.
const Region *regionFromResource(wl_resource *resource);

} // namespace kwx::wayland
