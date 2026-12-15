#include "krakenwx/xproto/Present.hpp"

#include <drm_fourcc.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <xcb/dri3.h>
#include <xcb/present.h>
#include <xcb/xfixes.h>

#include <cstdlib>
#include <vector>

namespace kwx::xproto {

namespace {

template <typename Reply> struct Freed {
  Reply *reply;
  ~Freed() { std::free(reply); }
  Reply *operator->() const { return reply; }
  explicit operator bool() const { return reply; }
};

std::uint32_t formatOf(std::uint8_t depth) {
  switch (depth) {
  case 32:
    return DRM_FORMAT_ARGB8888;
  case 30:
    return DRM_FORMAT_XRGB2101010;
  default:
    return DRM_FORMAT_XRGB8888;
  }
}

} // namespace

dev_t dri3Device(xcb_connection_t *c, xcb_window_t root) {
  Freed<xcb_dri3_open_reply_t> opened{
      xcb_dri3_open_reply(c, xcb_dri3_open(c, root, 0), nullptr)};
  if (!opened)
    return 0;
  const UniqueFd fd(xcb_dri3_open_reply_fds(c, opened.reply)[0]);
  struct stat st{};
  return fstat(fd.get(), &st) == 0 ? st.st_rdev : 0;
}

gfx::FormatSet dri3Formats(xcb_connection_t *c, xcb_window_t root,
                           std::uint8_t depth) {
  Freed<xcb_dri3_get_supported_modifiers_reply_t> modifiers{
      xcb_dri3_get_supported_modifiers_reply(
          c, xcb_dri3_get_supported_modifiers(c, root, depth, 32), nullptr)};
  gfx::FormatSet formats;
  for (const std::uint32_t format :
       {DRM_FORMAT_XRGB8888, DRM_FORMAT_ARGB8888}) {
    if (!modifiers || !modifiers->num_screen_modifiers) {
      formats.add(format, DRM_FORMAT_MOD_INVALID);
      continue;
    }
    const std::uint64_t *list =
        xcb_dri3_get_supported_modifiers_screen_modifiers(modifiers.reply);
    for (std::uint32_t i = 0; i < modifiers->num_screen_modifiers; ++i)
      formats.add(format, list[i]);
  }
  return formats;
}

std::shared_ptr<gfx::Buffer> bufferFromPixmap(xcb_connection_t *c,
                                              xcb_pixmap_t pixmap) {
  Freed<xcb_dri3_buffers_from_pixmap_reply_t> reply{
      xcb_dri3_buffers_from_pixmap_reply(
          c, xcb_dri3_buffers_from_pixmap(c, pixmap), nullptr)};
  if (!reply)
    return nullptr;
  const int *fds = xcb_dri3_buffers_from_pixmap_reply_fds(c, reply.reply);
  gfx::Dmabuf d;
  d.width = reply->width;
  d.height = reply->height;
  d.format = formatOf(reply->depth);
  d.modifier = reply->modifier;
  d.planeCount = reply->nfd;
  const std::uint32_t *strides =
      xcb_dri3_buffers_from_pixmap_strides(reply.reply);
  const std::uint32_t *offsets =
      xcb_dri3_buffers_from_pixmap_offsets(reply.reply);
  for (int i = 0; i < d.planeCount && i < 4; ++i)
    d.planes[static_cast<std::size_t>(i)] = {UniqueFd(fds[i]), offsets[i],
                                             strides[i]};
  return gfx::DmabufBuffer::create(std::move(d));
}

PresentTarget::PresentTarget(xcb_connection_t *connection, EventLoop &loop,
                             xcb_window_t window, std::uint8_t depth)
    : c_(connection), loop_(loop), window_(window), depth_(depth),
      opcode_(
          xcb_get_extension_data(connection, &xcb_present_id)->major_opcode),
      eid_(xcb_generate_id(connection)) {
  xcb_present_select_input(c_, eid_, window_,
                           XCB_PRESENT_EVENT_MASK_COMPLETE_NOTIFY |
                               XCB_PRESENT_EVENT_MASK_IDLE_NOTIFY);
}

PresentTarget::~PresentTarget() {
  for (auto &[buffer, imported] : imported_)
    xcb_free_pixmap(c_, imported->pixmap);
  xcb_present_select_input(c_, eid_, window_, XCB_PRESENT_EVENT_MASK_NO_EVENT);
}

xcb_pixmap_t PresentTarget::import(const gfx::BufferLock &lock) {
  if (const auto it = imported_.find(lock.get()); it != imported_.end())
    return it->second->pixmap;
  const gfx::Dmabuf &d = *lock->dmabuf();
  std::uint32_t strides[4] = {};
  std::uint32_t offsets[4] = {};
  std::int32_t fds[4];
  for (int i = 0; i < d.planeCount; ++i) {
    const auto &plane = d.planes[static_cast<std::size_t>(i)];
    // The request takes the descriptors and closes them.
    fds[i] = fcntl(plane.fd.get(), F_DUPFD_CLOEXEC, 0);
    strides[i] = plane.stride;
    offsets[i] = plane.offset;
  }
  const xcb_pixmap_t pixmap = xcb_generate_id(c_);
  xcb_dri3_pixmap_from_buffers(
      c_, pixmap, window_, static_cast<std::uint8_t>(d.planeCount),
      static_cast<std::uint16_t>(d.width), static_cast<std::uint16_t>(d.height),
      strides[0], offsets[0], strides[1], offsets[1], strides[2], offsets[2],
      strides[3], offsets[3], depth_, 32, d.modifier, fds);
  auto imported = std::make_unique<Imported>(Imported{pixmap, {}, {}});
  const gfx::Buffer *key = lock.get();
  imported->destroying = lock->destroying.connect([this, key] {
    const auto it = imported_.find(key);
    xcb_free_pixmap(c_, it->second->pixmap);
    imported_.erase(it);
  });
  imported_.emplace(key, std::move(imported));
  return pixmap;
}

void PresentTarget::present(gfx::BufferLock buffer, Region damage,
                            UniqueFd fence, bool async) {
  Frame frame{std::move(buffer), std::move(damage), async};
  // The old watch goes before its fd (see EventLoop::watch).
  fenceSource_.reset();
  fence_ = std::move(fence);
  if (!fence_) {
    submit(frame);
    return;
  }
  // Presented once rendering into it is done.
  fenceSource_ =
      loop_.watch(fence_.get(), EventLoop::Readable,
                  [this, frame = std::move(frame)](std::uint32_t) mutable {
                    // Moved first: resetting the source destroys this handler.
                    Frame ready = std::move(frame);
                    PresentTarget *self = this;
                    self->fenceSource_.reset();
                    self->fence_.reset();
                    self->submit(ready);
                  });
}

void PresentTarget::submit(const Frame &frame) {
  const xcb_pixmap_t pixmap = import(frame.buffer);
  imported_.at(frame.buffer.get())->held = frame.buffer;
  xcb_xfixes_region_t update = XCB_NONE;
  if (!frame.damage.empty()) {
    std::vector<xcb_rectangle_t> rects;
    for (const pixman_box32_t &b : frame.damage.boxes())
      rects.push_back({static_cast<std::int16_t>(b.x1),
                       static_cast<std::int16_t>(b.y1),
                       static_cast<std::uint16_t>(b.x2 - b.x1),
                       static_cast<std::uint16_t>(b.y2 - b.y1)});
    update = xcb_generate_id(c_);
    xcb_xfixes_create_region(
        c_, update, static_cast<std::uint32_t>(rects.size()), rects.data());
  }
  async_ = frame.async;
  xcb_present_pixmap(c_, window_, pixmap, ++serial_, XCB_NONE, update, 0, 0,
                     XCB_NONE, XCB_NONE, XCB_NONE,
                     frame.async ? XCB_PRESENT_OPTION_ASYNC
                                 : XCB_PRESENT_OPTION_NONE,
                     0, 0, 0, 0, nullptr);
  if (update)
    xcb_xfixes_destroy_region(c_, update);
  ++inFlight_;
}

void PresentTarget::requestFrame() {
  frameRequested_ = true;
  if (inFlight_ || notifyPending_)
    return;
  // The next vblank: divisor 1 at any MSC past the current one.
  xcb_present_notify_msc(c_, window_, ++serial_, 0, 1, 0);
  notifyPending_ = true;
}

void PresentTarget::framed() {
  if (!frameRequested_)
    return;
  frameRequested_ = false;
  frame.emit();
}

bool PresentTarget::handle(const xcb_generic_event_t *event) {
  if ((event->response_type & 0x7f) != XCB_GE_GENERIC)
    return false;
  const auto *generic = reinterpret_cast<const xcb_ge_generic_event_t *>(event);
  if (generic->extension != opcode_)
    return false;
  if (generic->event_type == XCB_PRESENT_EVENT_IDLE_NOTIFY) {
    const auto &idle =
        *reinterpret_cast<const xcb_present_idle_notify_event_t *>(event);
    if (idle.window != window_)
      return false;
    for (auto &[buffer, imported] : imported_)
      if (imported->pixmap == idle.pixmap)
        imported->held.reset();
    return true;
  }
  if (generic->event_type != XCB_PRESENT_EVENT_COMPLETE_NOTIFY)
    return false;
  const auto &complete =
      *reinterpret_cast<const xcb_present_complete_notify_event_t *>(event);
  if (complete.window != window_)
    return false;
  if (complete.kind == XCB_PRESENT_COMPLETE_KIND_NOTIFY_MSC) {
    notifyPending_ = false;
    framed();
    return true;
  }
  --inFlight_;
  completed.emit({complete.ust, complete.msc,
                  complete.mode != XCB_PRESENT_COMPLETE_MODE_SKIP,
                  complete.mode == XCB_PRESENT_COMPLETE_MODE_FLIP, async_});
  if (!inFlight_)
    framed();
  return true;
}

} // namespace kwx::xproto
