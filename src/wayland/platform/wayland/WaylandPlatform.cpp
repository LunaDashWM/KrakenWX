#include "krakenwx/wayland/platform/wayland/WaylandPlatform.hpp"

#include "krakenwx/core/Log.hpp"
#include "krakenwx/gfx/Device.hpp"

#include "linux-dmabuf-v1-client-protocol.h"
#include "presentation-time-client-protocol.h"
#include "xdg-decoration-unstable-v1-client-protocol.h"
#include "xdg-shell-client-protocol.h"

#include <drm_fourcc.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>

#include <algorithm>
#include <cstring>
#include <unordered_map>

namespace kwx::wayland::nested {

namespace {

anim::Time timeOf(std::uint64_t sec, std::uint32_t nsec) {
  return anim::Time(std::chrono::nanoseconds(sec * 1'000'000'000 + nsec));
}

} // namespace

// The host connection and its globals.
struct WaylandHost {
  explicit WaylandHost(WaylandPlatform &platform) : platform(platform) {}
  ~WaylandHost() {
    if (keyboard)
      wl_keyboard_release(keyboard);
    if (pointer)
      wl_pointer_release(pointer);
    if (seat)
      wl_seat_release(seat);
    if (decorations)
      zxdg_decoration_manager_v1_destroy(decorations);
    if (presentation)
      wp_presentation_destroy(presentation);
    if (dmabuf)
      zwp_linux_dmabuf_v1_destroy(dmabuf);
    if (wmBase)
      xdg_wm_base_destroy(wmBase);
    if (compositor)
      wl_compositor_destroy(compositor);
    if (registry)
      wl_registry_destroy(registry);
    if (display)
      wl_display_disconnect(display);
  }

  WaylandOutput *outputOf(wl_surface *surface) const;

  WaylandPlatform &platform;
  wl_display *display = nullptr;
  wl_registry *registry = nullptr;
  wl_compositor *compositor = nullptr;
  xdg_wm_base *wmBase = nullptr;
  zwp_linux_dmabuf_v1 *dmabuf = nullptr;
  wp_presentation *presentation = nullptr;
  zxdg_decoration_manager_v1 *decorations = nullptr;
  wl_seat *seat = nullptr;
  wl_keyboard *keyboard = nullptr;
  wl_pointer *pointer = nullptr;
  std::uint32_t pointerSerial = 0;
  WaylandOutput *pointerOutput = nullptr;
  std::int32_t value120[2] = {0, 0};
  dev_t mainDevice = 0;
  gfx::FormatSet formats;
  // The feedback's format table, mapped while it is read.
  void *table = nullptr;
  std::size_t tableSize = 0;
};

// A window of the host.
class WaylandOutput final : public wayland::Output {
public:
  WaylandOutput(WaylandPlatform &platform, int number, int width, int height,
                bool fullscreen);
  ~WaylandOutput() override;

  bool test(const OutputState &state) override;
  bool commit(const OutputState &state) override;
  void scheduleFrame() override;
  bool setCursor(std::shared_ptr<gfx::Buffer> buffer, int hotspotX,
                 int hotspotY) override;
  void moveCursor(int, int) override {}

  wl_surface *surface() const { return surface_; }
  bool configured() const { return configured_; }
  void pointerEntered();

private:
  struct Imported {
    wl_buffer *buffer;
    gfx::BufferLock held;
    Signal<>::Connection destroying;
  };

  wl_buffer *import(const gfx::BufferLock &lock);
  void submit(const OutputState &state);
  void requestFrame();
  void framed();

  static const xdg_surface_listener kXdgSurface;
  static const xdg_toplevel_listener kToplevel;
  static const wl_callback_listener kFrame;
  static const wp_presentation_feedback_listener kFeedback;
  static const wl_buffer_listener kBuffer;

  WaylandPlatform &platform_;
  WaylandHost &host_;
  wl_surface *surface_;
  xdg_surface *xdgSurface_;
  xdg_toplevel *toplevel_;
  zxdg_toplevel_decoration_v1 *decoration_ = nullptr;
  wl_callback *frameCallback_ = nullptr;
  wl_surface *cursorSurface_ = nullptr;
  std::shared_ptr<gfx::Buffer> cursor_;
  int hotspotX_ = 0;
  int hotspotY_ = 0;
  std::unordered_map<const gfx::Buffer *, std::unique_ptr<Imported>> imported_;
  UniqueFd fence_;
  std::unique_ptr<EventLoop::Source> fenceSource_;
  int pendingWidth_ = 0;
  int pendingHeight_ = 0;
  bool configured_ = false;
  bool frameRequested_ = false;
  std::uint64_t sequence_ = 0;
};

WaylandOutput *WaylandHost::outputOf(wl_surface *surface) const {
  for (const auto &output : platform.outputs_)
    if (output->surface() == surface)
      return output.get();
  return nullptr;
}

const xdg_surface_listener WaylandOutput::kXdgSurface = {
    .configure =
        [](void *data, xdg_surface *surface, std::uint32_t serial) {
          auto *self = static_cast<WaylandOutput *>(data);
          xdg_surface_ack_configure(surface, serial);
          const bool first = !self->configured_;
          self->configured_ = true;
          Mode &mode = self->modes_.front();
          if (self->pendingWidth_ > 0 && self->pendingHeight_ > 0 &&
              (self->pendingWidth_ != mode.width ||
               self->pendingHeight_ != mode.height)) {
            mode.width = self->pendingWidth_;
            mode.height = self->pendingHeight_;
            if (!first)
              self->needsConfiguration.emit();
          }
          if (first && self->frameRequested_)
            self->requestFrame();
        },
};

const xdg_toplevel_listener WaylandOutput::kToplevel = {
    .configure =
        [](void *data, xdg_toplevel *, std::int32_t width, std::int32_t height,
           wl_array *) {
          auto *self = static_cast<WaylandOutput *>(data);
          self->pendingWidth_ = width;
          self->pendingHeight_ = height;
        },
    .close =
        [](void *data, xdg_toplevel *) {
          auto *self = static_cast<WaylandOutput *>(data);
          std::erase_if(self->platform_.outputs_,
                        [self](const auto &o) { return o.get() == self; });
        },
    .configure_bounds = [](void *, xdg_toplevel *, std::int32_t,
                           std::int32_t) {},
    .wm_capabilities = [](void *, xdg_toplevel *, wl_array *) {},
};

const wl_callback_listener WaylandOutput::kFrame = {
    .done =
        [](void *data, wl_callback *callback, std::uint32_t) {
          auto *self = static_cast<WaylandOutput *>(data);
          wl_callback_destroy(callback);
          self->frameCallback_ = nullptr;
          if (!self->host_.presentation) {
            Presentation p;
            p.when = anim::Clock::now();
            p.sequence = ++self->sequence_;
            self->present(p);
          }
          self->framed();
        },
};

const wp_presentation_feedback_listener WaylandOutput::kFeedback = {
    .sync_output = [](void *, struct wp_presentation_feedback *,
                      wl_output *) {},
    .presented =
        [](void *data, struct wp_presentation_feedback *feedback,
           std::uint32_t secHi, std::uint32_t secLo, std::uint32_t nsec,
           std::uint32_t refresh, std::uint32_t seqHi, std::uint32_t seqLo,
           std::uint32_t flags) {
          auto *self = static_cast<WaylandOutput *>(data);
          wp_presentation_feedback_destroy(feedback);
          Presentation p;
          p.when = timeOf(std::uint64_t(secHi) << 32 | secLo, nsec);
          p.sequence = std::uint64_t(seqHi) << 32 | seqLo;
          p.refresh = std::chrono::nanoseconds(refresh);
          p.vsync = flags & WP_PRESENTATION_FEEDBACK_KIND_VSYNC;
          p.hardwareClock = flags & WP_PRESENTATION_FEEDBACK_KIND_HW_CLOCK;
          p.hardwareCompletion =
              flags & WP_PRESENTATION_FEEDBACK_KIND_HW_COMPLETION;
          p.zeroCopy = flags & WP_PRESENTATION_FEEDBACK_KIND_ZERO_COPY;
          self->present(p);
        },
    .discarded =
        [](void *data, struct wp_presentation_feedback *feedback) {
          auto *self = static_cast<WaylandOutput *>(data);
          wp_presentation_feedback_destroy(feedback);
          Presentation p;
          p.when = anim::Clock::now();
          p.presented = false;
          self->present(p);
        },
};

const wl_buffer_listener WaylandOutput::kBuffer = {
    .release = [](void *data,
                  wl_buffer *) { static_cast<Imported *>(data)->held.reset(); },
};

WaylandOutput::WaylandOutput(WaylandPlatform &platform, int number, int width,
                             int height, bool fullscreen)
    : platform_(platform), host_(*platform.host_),
      surface_(wl_compositor_create_surface(host_.compositor)),
      xdgSurface_(xdg_wm_base_get_xdg_surface(host_.wmBase, surface_)),
      toplevel_(xdg_surface_get_toplevel(xdgSurface_)) {
  name_ = "WL-" + std::to_string(number);
  description_ = "Wayland window " + std::to_string(number);
  make_ = "KrakenWX";
  model_ = "Wayland";
  modes_ = {{width, height, 60000, true}};
  formats_ = host_.formats;
  capabilities_.cursorPlane = true;
  xdg_surface_add_listener(xdgSurface_, &kXdgSurface, this);
  xdg_toplevel_add_listener(toplevel_, &kToplevel, this);
  const std::string title = "KrakenWX - " + name_;
  xdg_toplevel_set_title(toplevel_, title.c_str());
  xdg_toplevel_set_app_id(toplevel_, "krakenwx");
  if (host_.decorations) {
    decoration_ = zxdg_decoration_manager_v1_get_toplevel_decoration(
        host_.decorations, toplevel_);
    zxdg_toplevel_decoration_v1_set_mode(
        decoration_, ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
  }
  if (fullscreen)
    xdg_toplevel_set_fullscreen(toplevel_, nullptr);
  cursorSurface_ = wl_compositor_create_surface(host_.compositor);
  wl_surface_commit(surface_);
}

WaylandOutput::~WaylandOutput() {
  destroying.emit();
  if (host_.pointerOutput == this) {
    host_.pointerOutput = nullptr;
    platform_.input.pointerFocus.emit(nullptr);
  }
  for (auto &[buffer, imported] : imported_)
    wl_buffer_destroy(imported->buffer);
  if (frameCallback_)
    wl_callback_destroy(frameCallback_);
  if (decoration_)
    zxdg_toplevel_decoration_v1_destroy(decoration_);
  xdg_toplevel_destroy(toplevel_);
  xdg_surface_destroy(xdgSurface_);
  wl_surface_destroy(cursorSurface_);
  wl_surface_destroy(surface_);
}

wl_buffer *WaylandOutput::import(const gfx::BufferLock &lock) {
  if (const auto it = imported_.find(lock.get()); it != imported_.end())
    return it->second->buffer;
  const gfx::Dmabuf *d = lock->dmabuf();
  if (!d || !host_.dmabuf)
    return nullptr;
  zwp_linux_buffer_params_v1 *params =
      zwp_linux_dmabuf_v1_create_params(host_.dmabuf);
  for (int i = 0; i < d->planeCount; ++i)
    zwp_linux_buffer_params_v1_add(
        params, d->planes[i].fd.get(), static_cast<std::uint32_t>(i),
        d->planes[i].offset, d->planes[i].stride,
        static_cast<std::uint32_t>(d->modifier >> 32),
        static_cast<std::uint32_t>(d->modifier & 0xffffffff));
  wl_buffer *buffer = zwp_linux_buffer_params_v1_create_immed(
      params, d->width, d->height, d->format, 0);
  zwp_linux_buffer_params_v1_destroy(params);
  auto imported = std::make_unique<Imported>(Imported{buffer, {}, {}});
  wl_buffer_add_listener(buffer, &kBuffer, imported.get());
  const gfx::Buffer *key = lock.get();
  imported->destroying = lock->destroying.connect([this, key] {
    const auto it = imported_.find(key);
    wl_buffer_destroy(it->second->buffer);
    imported_.erase(it);
  });
  imported_.emplace(key, std::move(imported));
  return buffer;
}

bool WaylandOutput::test(const OutputState &state) {
  const Mode &mode =
      state.has(OutputState::ModeField) ? state.mode() : modes_.front();
  if (mode.width <= 0 || mode.height <= 0)
    return false;
  const gfx::BufferLock &buffer = state.buffer();
  if (state.has(OutputState::BufferField) && buffer &&
      (buffer->width() != mode.width || buffer->height() != mode.height ||
       !buffer->dmabuf()))
    return false;
  const bool enabled =
      state.has(OutputState::Enabled) ? state.enabled() : this->enabled();
  return !(state.has(OutputState::BufferField) && buffer && !enabled);
}

bool WaylandOutput::commit(const OutputState &state) {
  if (!test(state) || !configured_)
    return false;
  if (state.has(OutputState::ModeField)) {
    // The window takes the size of the buffers attached to it.
    modes_.front().width = state.mode().width;
    modes_.front().height = state.mode().height;
  }
  applied(state);
  if (state.has(OutputState::Enabled) && !state.enabled()) {
    wl_surface_attach(surface_, nullptr, 0, 0);
    wl_surface_commit(surface_);
    return true;
  }
  if (!state.has(OutputState::BufferField) || !state.buffer())
    return true;
  // Attached once rendering into it is done.
  // The old watch goes before its fd (see EventLoop::watch).
  fenceSource_.reset();
  fence_ = state.fence() ? state.fence().duplicate() : UniqueFd();
  if (!fence_) {
    submit(state);
    return true;
  }
  auto pending = std::make_shared<OutputState>();
  pending->setBuffer(state.buffer(), state.damage());
  fenceSource_ = platform_.loop_.watch(fence_.get(), EventLoop::Readable,
                                       [this, pending](std::uint32_t) {
                                         // Copies first: resetting the source
                                         // destroys this handler.
                                         auto state = pending;
                                         WaylandOutput *self = this;
                                         self->fenceSource_.reset();
                                         self->fence_.reset();
                                         self->submit(*state);
                                       });
  return true;
}

void WaylandOutput::submit(const OutputState &state) {
  wl_buffer *buffer = import(state.buffer());
  if (!buffer)
    return;
  imported_.at(state.buffer().get())->held = state.buffer();
  wl_surface_attach(surface_, buffer, 0, 0);
  if (state.damage().empty()) {
    wl_surface_damage_buffer(surface_, 0, 0, INT32_MAX, INT32_MAX);
  } else {
    for (const pixman_box32_t &b : state.damage().boxes())
      wl_surface_damage_buffer(surface_, b.x1, b.y1, b.x2 - b.x1, b.y2 - b.y1);
  }
  if (host_.presentation)
    wp_presentation_feedback_add_listener(
        wp_presentation_feedback(host_.presentation, surface_), &kFeedback,
        this);
  if (!frameCallback_) {
    frameCallback_ = wl_surface_frame(surface_);
    wl_callback_add_listener(frameCallback_, &kFrame, this);
  }
  wl_surface_commit(surface_);
}

void WaylandOutput::requestFrame() {
  if (frameCallback_ || !configured_)
    return;
  frameCallback_ = wl_surface_frame(surface_);
  wl_callback_add_listener(frameCallback_, &kFrame, this);
  wl_surface_commit(surface_);
}

void WaylandOutput::scheduleFrame() {
  frameRequested_ = true;
  requestFrame();
}

void WaylandOutput::framed() {
  if (!frameRequested_)
    return;
  frameRequested_ = false;
  frame.emit();
}

bool WaylandOutput::setCursor(std::shared_ptr<gfx::Buffer> buffer, int hotspotX,
                              int hotspotY) {
  if (buffer && !buffer->dmabuf())
    return false;
  cursor_ = std::move(buffer);
  hotspotX_ = hotspotX;
  hotspotY_ = hotspotY;
  if (cursor_) {
    const gfx::BufferLock lock(cursor_);
    wl_surface_attach(cursorSurface_, import(lock), 0, 0);
    imported_.at(cursor_.get())->held = lock;
    wl_surface_damage_buffer(cursorSurface_, 0, 0, INT32_MAX, INT32_MAX);
  } else {
    wl_surface_attach(cursorSurface_, nullptr, 0, 0);
  }
  wl_surface_commit(cursorSurface_);
  if (host_.pointerOutput == this)
    pointerEntered();
  return true;
}

void WaylandOutput::pointerEntered() {
  wl_pointer_set_cursor(host_.pointer, host_.pointerSerial,
                        cursor_ ? cursorSurface_ : nullptr, hotspotX_,
                        hotspotY_);
}

namespace {

WaylandHost &host(void *data) { return *static_cast<WaylandHost *>(data); }

const wl_keyboard_listener kKeyboard = {
    .keymap =
        [](void *data, wl_keyboard *, std::uint32_t format, std::int32_t fd,
           std::uint32_t size) {
          UniqueFd owned(fd);
          if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 || !size)
            return;
          void *map = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
          if (map == MAP_FAILED)
            return;
          const auto *text = static_cast<const char *>(map);
          host(data).platform.input.keymap.emit(
              std::string_view(text, strnlen(text, size)));
          munmap(map, size);
        },
    .enter = [](void *, wl_keyboard *, std::uint32_t, wl_surface *,
                wl_array *) {},
    .leave = [](void *, wl_keyboard *, std::uint32_t, wl_surface *) {},
    .key =
        [](void *data, wl_keyboard *, std::uint32_t, std::uint32_t time,
           std::uint32_t key, std::uint32_t state) {
          host(data).platform.input.key.emit(
              time, key, state == WL_KEYBOARD_KEY_STATE_PRESSED);
        },
    .modifiers =
        [](void *data, wl_keyboard *, std::uint32_t, std::uint32_t depressed,
           std::uint32_t latched, std::uint32_t locked, std::uint32_t group) {
          host(data).platform.input.modifiers.emit(depressed, latched, locked,
                                                   group);
        },
    .repeat_info = [](void *, wl_keyboard *, std::int32_t, std::int32_t) {},
};

const wl_pointer_listener kPointer = {
    .enter =
        [](void *data, wl_pointer *, std::uint32_t serial, wl_surface *surface,
           wl_fixed_t x, wl_fixed_t y) {
          WaylandHost &h = host(data);
          h.pointerSerial = serial;
          h.pointerOutput = h.outputOf(surface);
          if (!h.pointerOutput)
            return;
          h.pointerOutput->pointerEntered();
          h.platform.input.pointerFocus.emit(h.pointerOutput);
          h.platform.input.pointerMotion.emit(0, wl_fixed_to_double(x),
                                              wl_fixed_to_double(y));
        },
    .leave =
        [](void *data, wl_pointer *, std::uint32_t, wl_surface *) {
          WaylandHost &h = host(data);
          if (std::exchange(h.pointerOutput, nullptr))
            h.platform.input.pointerFocus.emit(nullptr);
        },
    .motion =
        [](void *data, wl_pointer *, std::uint32_t time, wl_fixed_t x,
           wl_fixed_t y) {
          if (host(data).pointerOutput)
            host(data).platform.input.pointerMotion.emit(
                time, wl_fixed_to_double(x), wl_fixed_to_double(y));
        },
    .button =
        [](void *data, wl_pointer *, std::uint32_t, std::uint32_t time,
           std::uint32_t button, std::uint32_t state) {
          if (host(data).pointerOutput)
            host(data).platform.input.pointerButton.emit(
                time, button, state == WL_POINTER_BUTTON_STATE_PRESSED);
        },
    .axis =
        [](void *data, wl_pointer *, std::uint32_t time, std::uint32_t axis,
           wl_fixed_t value) {
          WaylandHost &h = host(data);
          const bool vertical = axis == WL_POINTER_AXIS_VERTICAL_SCROLL;
          if (h.pointerOutput)
            h.platform.input.pointerScroll.emit(
                time, vertical, wl_fixed_to_double(value),
                std::exchange(h.value120[vertical], 0));
        },
    .frame =
        [](void *data, wl_pointer *) {
          if (host(data).pointerOutput)
            host(data).platform.input.pointerFrame.emit();
        },
    .axis_source = [](void *, wl_pointer *, std::uint32_t) {},
    .axis_stop = [](void *, wl_pointer *, std::uint32_t, std::uint32_t) {},
    .axis_discrete = [](void *, wl_pointer *, std::uint32_t, std::int32_t) {},
    .axis_value120 =
        [](void *data, wl_pointer *, std::uint32_t axis, std::int32_t value) {
          host(data).value120[axis == WL_POINTER_AXIS_VERTICAL_SCROLL] = value;
        },
    .axis_relative_direction = [](void *, wl_pointer *, std::uint32_t,
                                  std::uint32_t) {},
#ifdef WL_POINTER_WARP_SINCE_VERSION
    .warp = [](void *, wl_pointer *, wl_fixed_t, wl_fixed_t) {},
#endif
};

const wl_seat_listener kSeat = {
    .capabilities =
        [](void *data, wl_seat *seat, std::uint32_t caps) {
          WaylandHost &h = host(data);
          if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !h.keyboard) {
            h.keyboard = wl_seat_get_keyboard(seat);
            wl_keyboard_add_listener(h.keyboard, &kKeyboard, data);
          } else if (!(caps & WL_SEAT_CAPABILITY_KEYBOARD) && h.keyboard) {
            wl_keyboard_release(std::exchange(h.keyboard, nullptr));
          }
          if ((caps & WL_SEAT_CAPABILITY_POINTER) && !h.pointer) {
            h.pointer = wl_seat_get_pointer(seat);
            wl_pointer_add_listener(h.pointer, &kPointer, data);
          } else if (!(caps & WL_SEAT_CAPABILITY_POINTER) && h.pointer) {
            wl_pointer_release(std::exchange(h.pointer, nullptr));
            if (std::exchange(h.pointerOutput, nullptr))
              h.platform.input.pointerFocus.emit(nullptr);
          }
        },
    .name = [](void *, wl_seat *, const char *) {},
};

const xdg_wm_base_listener kWmBase = {
    .ping = [](void *, xdg_wm_base *base,
               std::uint32_t serial) { xdg_wm_base_pong(base, serial); },
};

const zwp_linux_dmabuf_feedback_v1_listener kFeedback = {
    .done =
        [](void *data, zwp_linux_dmabuf_feedback_v1 *feedback) {
          WaylandHost &h = host(data);
          if (h.table)
            munmap(h.table, h.tableSize);
          h.table = nullptr;
          zwp_linux_dmabuf_feedback_v1_destroy(feedback);
        },
    .format_table =
        [](void *data, zwp_linux_dmabuf_feedback_v1 *, std::int32_t fd,
           std::uint32_t size) {
          UniqueFd owned(fd);
          WaylandHost &h = host(data);
          void *map = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
          if (map == MAP_FAILED)
            return;
          h.table = map;
          h.tableSize = size;
        },
    .main_device =
        [](void *data, zwp_linux_dmabuf_feedback_v1 *, wl_array *device) {
          if (device->size == sizeof(dev_t))
            std::memcpy(&host(data).mainDevice, device->data, sizeof(dev_t));
        },
    .tranche_done = [](void *, zwp_linux_dmabuf_feedback_v1 *) {},
    .tranche_target_device = [](void *, zwp_linux_dmabuf_feedback_v1 *,
                                wl_array *) {},
    .tranche_formats =
        [](void *data, zwp_linux_dmabuf_feedback_v1 *, wl_array *indices) {
          WaylandHost &h = host(data);
          if (!h.table)
            return;
          struct Entry {
            std::uint32_t format;
            std::uint32_t padding;
            std::uint64_t modifier;
          };
          const auto *entries = static_cast<const Entry *>(h.table);
          const std::size_t count = h.tableSize / sizeof(Entry);
          const auto *index = static_cast<const std::uint16_t *>(indices->data);
          for (std::size_t i = 0; i < indices->size / sizeof *index; ++i)
            if (index[i] < count)
              h.formats.add(entries[index[i]].format,
                            entries[index[i]].modifier);
        },
    .tranche_flags = [](void *, zwp_linux_dmabuf_feedback_v1 *,
                        std::uint32_t) {},
};

const zwp_linux_dmabuf_v1_listener kDmabuf = {
    .format = [](void *, zwp_linux_dmabuf_v1 *, std::uint32_t) {},
    .modifier =
        [](void *data, zwp_linux_dmabuf_v1 *, std::uint32_t format,
           std::uint32_t hi, std::uint32_t lo) {
          host(data).formats.add(format, std::uint64_t(hi) << 32 | lo);
        },
};

const wl_registry_listener kRegistry = {
    .global =
        [](void *data, wl_registry *registry, std::uint32_t name,
           const char *interface, std::uint32_t version) {
          WaylandHost &h = host(data);
          auto is = [&](const wl_interface &type) {
            return std::strcmp(interface, type.name) == 0;
          };
          auto bind = [&](const wl_interface &type, std::uint32_t want) {
            return wl_registry_bind(registry, name, &type,
                                    std::min(version, want));
          };
          if (is(wl_compositor_interface)) {
            h.compositor =
                static_cast<wl_compositor *>(bind(wl_compositor_interface, 4));
          } else if (is(xdg_wm_base_interface)) {
            h.wmBase =
                static_cast<xdg_wm_base *>(bind(xdg_wm_base_interface, 5));
            xdg_wm_base_add_listener(h.wmBase, &kWmBase, data);
          } else if (is(zwp_linux_dmabuf_v1_interface) && version >= 3) {
            h.dmabuf = static_cast<zwp_linux_dmabuf_v1 *>(
                bind(zwp_linux_dmabuf_v1_interface, 4));
            if (version >= 4)
              zwp_linux_dmabuf_feedback_v1_add_listener(
                  zwp_linux_dmabuf_v1_get_default_feedback(h.dmabuf),
                  &kFeedback, data);
            else
              zwp_linux_dmabuf_v1_add_listener(h.dmabuf, &kDmabuf, data);
          } else if (is(wp_presentation_interface)) {
            h.presentation = static_cast<wp_presentation *>(
                bind(wp_presentation_interface, 1));
          } else if (is(zxdg_decoration_manager_v1_interface)) {
            h.decorations = static_cast<zxdg_decoration_manager_v1 *>(
                bind(zxdg_decoration_manager_v1_interface, 1));
          } else if (is(wl_seat_interface) && !h.seat) {
            h.seat = static_cast<wl_seat *>(bind(wl_seat_interface, 8));
            wl_seat_add_listener(h.seat, &kSeat, data);
          }
        },
    .global_remove = [](void *, wl_registry *, std::uint32_t) {},
};

} // namespace

WaylandPlatform::WaylandPlatform(EventLoop &loop) : loop_(loop) {}

WaylandPlatform::~WaylandPlatform() {
  outputs_.clear();
  source_.reset();
}

std::unique_ptr<WaylandPlatform>
WaylandPlatform::create(EventLoop &loop, const std::string &display) {
  std::unique_ptr<WaylandPlatform> self(new WaylandPlatform(loop));
  if (!self->connect(display))
    return nullptr;
  return self;
}

bool WaylandPlatform::connect(const std::string &name) {
  host_ = std::make_unique<WaylandHost>(*this);
  WaylandHost &h = *host_;
  h.display = wl_display_connect(name.empty() ? nullptr : name.c_str());
  if (!h.display) {
    logWarning("cannot connect to the host Wayland display");
    return false;
  }
  h.registry = wl_display_get_registry(h.display);
  wl_registry_add_listener(h.registry, &kRegistry, &h);
  // Globals, then the dmabuf feedback and the seat's capabilities.
  wl_display_roundtrip(h.display);
  wl_display_roundtrip(h.display);
  if (!h.compositor || !h.wmBase || !h.dmabuf) {
    logWarning("the host lacks wl_compositor, xdg_wm_base or linux-dmabuf");
    return false;
  }
  device_ = gfx::Device::openRenderNode(h.mainDevice);
  if (!device_)
    return false;
  source_ = loop_.watch(wl_display_get_fd(h.display), EventLoop::Readable,
                        [this](std::uint32_t events) {
                          if (events & (EventLoop::Hangup | EventLoop::Error) ||
                              wl_display_dispatch(host_->display) < 0) {
                            logWarning("lost the host Wayland display");
                            source_.reset();
                          }
                        });
  flush_ = loop_.beforeWait.connect([this] {
    wl_display_dispatch_pending(host_->display);
    wl_display_flush(host_->display);
  });
  return true;
}

bool WaylandPlatform::start() {
  started_ = true;
  for (auto &output : outputs_)
    newOutput.emit(*output);
  return true;
}

wayland::Output &WaylandPlatform::addOutput(int width, int height,
                                            bool fullscreen) {
  outputs_.push_back(std::make_unique<WaylandOutput>(*this, next_++, width,
                                                     height, fullscreen));
  WaylandOutput &output = *outputs_.back();
  // Its size comes with the first configure, the answer to its first commit.
  for (int i = 0; i < 4 && !output.configured(); ++i)
    if (wl_display_roundtrip(host_->display) < 0)
      break;
  if (started_)
    newOutput.emit(output);
  return output;
}

} // namespace kwx::wayland::nested
