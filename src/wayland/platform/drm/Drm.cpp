#include "krakenwx/wayland/platform/drm/Drm.hpp"

#include "Kms.hpp"

#include "krakenwx/core/Log.hpp"

#include <drm_fourcc.h>
extern "C" {
#include <libdisplay-info/info.h>
}
#include <libxcvt/libxcvt.h>

#include <fcntl.h>
#include <poll.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace kwx::wayland::drm {

namespace {

constexpr std::uint8_t kEotfPq = 2;
constexpr std::uint8_t kStaticMetadataType1 = 0;

int refreshOf(const drmModeModeInfo &mode) {
  if (!mode.htotal || !mode.vtotal)
    return 0;
  long long refresh =
      (mode.clock * 1'000'000LL / mode.htotal + mode.vtotal / 2) / mode.vtotal;
  if (mode.flags & DRM_MODE_FLAG_INTERLACE)
    refresh *= 2;
  if (mode.flags & DRM_MODE_FLAG_DBLSCAN)
    refresh /= 2;
  if (mode.vscan > 1)
    refresh /= mode.vscan;
  return static_cast<int>(refresh);
}

// A CVT timing for a mode the display does not list.
std::optional<drmModeModeInfo> cvtMode(const Mode &mode) {
  libxcvt_mode_info *cvt = libxcvt_gen_mode_info(
      mode.width, mode.height, static_cast<float>(mode.refresh) / 1000.0f,
      false, false);
  if (!cvt)
    return std::nullopt;
  drmModeModeInfo info{};
  info.clock = static_cast<std::uint32_t>(cvt->dot_clock);
  info.hdisplay = static_cast<std::uint16_t>(cvt->hdisplay);
  info.hsync_start = cvt->hsync_start;
  info.hsync_end = cvt->hsync_end;
  info.htotal = cvt->htotal;
  info.vdisplay = static_cast<std::uint16_t>(cvt->vdisplay);
  info.vsync_start = cvt->vsync_start;
  info.vsync_end = cvt->vsync_end;
  info.vtotal = cvt->vtotal;
  info.vrefresh = static_cast<std::uint32_t>(std::lround(cvt->vrefresh));
  if (cvt->mode_flags & LIBXCVT_MODE_FLAG_HSYNC_POSITIVE)
    info.flags |= DRM_MODE_FLAG_PHSYNC;
  if (cvt->mode_flags & LIBXCVT_MODE_FLAG_HSYNC_NEGATIVE)
    info.flags |= DRM_MODE_FLAG_NHSYNC;
  if (cvt->mode_flags & LIBXCVT_MODE_FLAG_VSYNC_POSITIVE)
    info.flags |= DRM_MODE_FLAG_PVSYNC;
  if (cvt->mode_flags & LIBXCVT_MODE_FLAG_VSYNC_NEGATIVE)
    info.flags |= DRM_MODE_FLAG_NVSYNC;
  info.type = DRM_MODE_TYPE_USERDEF;
  std::snprintf(info.name, sizeof info.name, "%dx%d", mode.width, mode.height);
  std::free(cvt);
  return info;
}

// S31.32 sign-magnitude, as the CTM property wants.
std::uint64_t ctmValue(float value) {
  const auto magnitude =
      static_cast<std::uint64_t>(std::fabs(value) * 4294967296.0);
  return value < 0 ? magnitude | (1ull << 63) : magnitude;
}

std::uint16_t chromaticity(float value) {
  return static_cast<std::uint16_t>(std::lround(value * 50000.0f));
}

std::string take(char *text) {
  std::string result = text ? text : "";
  std::free(text);
  return result;
}

anim::Time monotonic(unsigned seconds, unsigned microseconds) {
  return anim::Time(std::chrono::duration_cast<anim::Clock::duration>(
      std::chrono::seconds(seconds) + std::chrono::microseconds(microseconds)));
}

using AtomicRequest =
    std::unique_ptr<drmModeAtomicReq, decltype(&drmModeAtomicFree)>;

// The same change, made again later.
OutputState clone(const OutputState &state) {
  OutputState copy;
  if (state.has(OutputState::Enabled))
    copy.setEnabled(state.enabled());
  if (state.has(OutputState::ModeField))
    copy.setMode(state.mode());
  if (state.has(OutputState::BufferField))
    copy.setBuffer(state.buffer(), state.damage(),
                   state.fence() ? state.fence().duplicate() : UniqueFd());
  if (state.has(OutputState::PresentModeField))
    copy.setPresentMode(state.presentMode());
  if (state.has(OutputState::FormatField))
    copy.setFormat(state.format());
  if (state.has(OutputState::HdrField))
    copy.setHdr(state.hdr());
  if (state.has(OutputState::ColorimetryField))
    copy.setColorimetry(state.colorimetry());
  if (state.has(OutputState::GammaField))
    copy.setGamma(state.gamma());
  if (state.has(OutputState::ColorMatrixField))
    copy.setColorMatrix(state.colorMatrix());
  if (state.has(OutputState::MaxBpcField))
    copy.setMaxBpc(state.maxBpc());
  if (state.has(OutputState::ContentTypeField))
    copy.setContentType(state.contentType());
  return copy;
}

} // namespace

// One connector, driven through the CRTC and planes it takes when enabled.
class Output final : public wayland::Output {
public:
  Output(EventLoop &loop, Kms &kms, drmModeConnector *connector, void *events)
      : loop_(loop), kms_(kms), connector_(connector->connector_id),
        events_(events), tick_(loop.timer([this] { vblank(); })),
        stats_(loop.timer([this] { logStats(); })),
        // A legacy SetCrtc shows its buffer when it returns: the frame is
        // presented from the loop, as a flip event would be.
        setCrtcDone_(loop.timer([this] {
          flipped(0, anim::Clock::now());
        })) {
    const char *type = drmModeGetConnectorTypeName(connector->connector_type);
    name_ = std::string(type ? type : "Unknown") + "-" +
            std::to_string(connector->connector_type_id);
    possibleCrtcs_ = drmModeConnectorGetPossibleCrtcs(kms.fd(), connector);
    update(connector);
  }

  ~Output() override {
    destroying.emit();
    if (crtc_) {
      flipPending_ = false;
      OutputState off;
      off.setEnabled(false);
      apply(off, false);
    }
    if (cursorHandle_)
      drmCloseBufferHandle(kms_.fd(), cursorHandle_);
    release();
  }

  std::uint32_t connector() const { return connector_; }
  const Crtc *crtc() const { return crtc_; }

  // The connector was probed again (hot-plug, start).
  void update(drmModeConnector *connector) {
    props_ = Properties(kms_.fd(), connector_, DRM_MODE_OBJECT_CONNECTOR);
    physicalWidth_ = static_cast<int>(connector->mmWidth);
    physicalHeight_ = static_cast<int>(connector->mmHeight);
    std::vector<Mode> modes;
    drmModes_.clear();
    for (int i = 0; i < connector->count_modes; ++i) {
      const drmModeModeInfo &info = connector->modes[i];
      modes.push_back({info.hdisplay, info.vdisplay, refreshOf(info),
                       (info.type & DRM_MODE_TYPE_PREFERRED) != 0});
      drmModes_.push_back(info);
    }
    readEdid();
    readCapabilities();
    const bool changed = modes != modes_;
    modes_ = std::move(modes);
    const auto link = props_.value("link-status");
    if (changed || (link && link == props_.enumValue("link-status", "Bad")))
      needsConfiguration.emit();
  }

  // The session was switched away: KMS is another master's until
  // reactivated(), so nothing is committed meanwhile.
  void suspended() {
    sessionActive_ = false;
    tick_->disarm();
  }

  // The session came back: KMS may hold another master's state.
  void reactivated() {
    sessionActive_ = true;
    flipPending_ = cursorFlip_ = vblankQueued_ = false;
    pending_.reset();
    queued_.reset();
    fenceSource_.reset();
    fence_.reset();
    modeset_ = cursorDirty_ = true;
    needsConfiguration.emit();
  }

  bool test(const OutputState &state) override { return apply(state, true); }

  bool commit(const OutputState &state) override {
    // A cursor-only flip is on its way: this frame follows it.
    if (cursorFlip_) {
      if (queued_ || !apply(state, true))
        return false;
      queued_ = clone(state);
      return true;
    }
    return apply(state, false);
  }

  void scheduleFrame() override {
    frameRequested_ = true;
    if (flipPending_ || vblankQueued_ || !crtc_ || !sessionActive_)
      return;
    vblankQueued_ = true;
    std::uint64_t queued = 0;
    if (drmCrtcQueueSequence(kms_.fd(), crtc_->id,
                             DRM_CRTC_SEQUENCE_RELATIVE |
                                 DRM_CRTC_SEQUENCE_NEXT_ON_MISS,
                             1, &queued, crtc_->id) == 0)
      return;
    // Without vblank events from the driver, frames follow the refresh
    // period instead of stopping.
    if (!tickWarned_) {
      tickWarned_ = true;
      logWarning("drm: %s: no vblank events (%s); frames follow a timer",
                 name_.c_str(), std::strerror(errno));
    }
    const auto refresh = period();
    tick_->armAfter(refresh.count() > 0 ? refresh
                                        : std::chrono::nanoseconds(16'666'667));
  }

  bool setCursor(std::shared_ptr<gfx::Buffer> buffer, int hotspotX,
                 int hotspotY) override {
    if (!capabilities_.cursorPlane)
      return false;
    if (!kms_.atomic())
      return setLegacyCursor(std::move(buffer), hotspotX, hotspotY);
    std::uint32_t framebuffer = 0;
    if (buffer) {
      if (buffer->width() > kms_.cursorWidth() ||
          buffer->height() > kms_.cursorHeight())
        return false;
      framebuffer = kms_.framebuffer(*buffer);
      if (!framebuffer)
        return false;
    }
    cursorBuffer_ = std::move(buffer);
    cursorFramebuffer_ = framebuffer;
    hotspotX_ = hotspotX;
    hotspotY_ = hotspotY;
    cursorDirty_ = true;
    updateCursor();
    return true;
  }

  void moveCursor(int x, int y) override {
    if (x == cursorX_ && y == cursorY_)
      return;
    cursorX_ = x;
    cursorY_ = y;
    if (!kms_.atomic()) {
      // The legacy cursor moves at once, without a flip.
      if (crtc_ && sessionActive_ && cursorHandle_)
        drmModeMoveCursor(kms_.fd(), crtc_->id, cursorX_ - hotspotX_,
                          cursorY_ - hotspotY_);
      return;
    }
    cursorDirty_ = true;
    updateCursor();
  }

  void flipped(unsigned sequence, anim::Time when) {
    flipPending_ = cursorFlip_ = false;
    ++(pending_ ? frames_ : cursorFlips_);
    if (pending_) {
      shown_ = std::move(pending_);
      pending_.reset();
      Presentation presentation;
      presentation.when = when;
      presentation.sequence = sequence;
      presentation.refresh = presentMode() == PresentMode::Vsync
                                 ? period()
                                 : std::chrono::nanoseconds(0);
      presentation.vsync = !asyncFlip_;
      presentation.hardwareClock = true;
      presentation.hardwareCompletion = true;
      presentation.zeroCopy = true;
      present(presentation);
    }
    if (queued_) {
      OutputState state = std::move(*queued_);
      queued_.reset();
      if (!apply(state, false) && state.has(OutputState::BufferField))
        dropped();
    }
    emitFrame();
  }

  void vblank() {
    vblankQueued_ = false;
    if (!flipPending_)
      emitFrame();
  }

private:
  std::chrono::nanoseconds period() const {
    return mode().refresh > 0
               ? std::chrono::nanoseconds(1'000'000'000'000LL / mode().refresh)
               : std::chrono::nanoseconds(0);
  }

  void readEdid() {
    make_ = model_ = serial_ = {};
    maxLuminance_ = 0;
    const auto id = props_.value("EDID");
    drmModePropertyBlobRes *blob =
        id && *id
            ? drmModeGetPropertyBlob(kms_.fd(), static_cast<std::uint32_t>(*id))
            : nullptr;
    if (blob) {
      if (di_info *info = di_info_parse_edid(blob->data, blob->length)) {
        make_ = take(di_info_get_make(info));
        model_ = take(di_info_get_model(info));
        serial_ = take(di_info_get_serial(info));
        const di_hdr_static_metadata *hdr =
            di_info_get_hdr_static_metadata(info);
        const di_supported_signal_colorimetry *colorimetry =
            di_info_get_supported_signal_colorimetry(info);
        // Displays that leave their peak out get HDR10's reference.
        if (hdr->pq && colorimetry->bt2020_rgb)
          maxLuminance_ = hdr->desired_content_max_luminance > 0
                              ? hdr->desired_content_max_luminance
                              : 1000.0f;
        di_info_destroy(info);
      }
      drmModeFreePropertyBlob(blob);
    }
    description_ = make_.empty() && model_.empty()
                       ? name_
                       : make_ + " " + model_ + " (" + name_ + ")";
  }

  // What the first CRTC it can use offers.
  void readCapabilities() {
    capabilities_ = {};
    for (Crtc &crtc : kms_.crtcs()) {
      if (!(possibleCrtcs_ & (1u << crtc.index)))
        continue;
      capabilities_.adaptiveSync =
          props_.value("vrr_capable") == 1u && crtc.props.id("VRR_ENABLED");
      capabilities_.gamma = crtc.props.id("GAMMA_LUT") &&
                            crtc.props.value("GAMMA_LUT_SIZE").value_or(0) > 0;
      capabilities_.colorMatrix = crtc.props.id("CTM") != 0;
      for (const Plane &plane : kms_.planes())
        if (plane.possibleCrtcs & (1u << crtc.index)) {
          if (plane.type == Plane::Primary && formats_.empty())
            formats_ = plane.formats;
          capabilities_.cursorPlane |= plane.type == Plane::Cursor;
        }
      break;
    }
    if (capabilities_.cursorPlane) {
      capabilities_.cursorWidth = kms_.cursorWidth();
      capabilities_.cursorHeight = kms_.cursorHeight();
    }
    capabilities_.tearing = kms_.asyncFlips();
    capabilities_.hdr = maxLuminance_ > 0 && props_.id("HDR_OUTPUT_METADATA") &&
                        props_.enumValue("Colorspace", "BT2020_RGB");
    if (!kms_.atomic()) {
      // Legacy: the cursor ioctls and the CRTC's gamma ramp, nothing else.
      capabilities_.adaptiveSync = capabilities_.hdr = false;
      capabilities_.colorMatrix = false;
      capabilities_.gamma = false;
      for (Crtc &crtc : kms_.crtcs())
        if (possibleCrtcs_ & (1u << crtc.index)) {
          if (drmModeCrtc *info = drmModeGetCrtc(kms_.fd(), crtc.id)) {
            capabilities_.gamma = info->gamma_size > 0;
            drmModeFreeCrtc(info);
          }
          break;
        }
      capabilities_.cursorPlane = true;
      capabilities_.cursorWidth = kms_.cursorWidth();
      capabilities_.cursorHeight = kms_.cursorHeight();
    }
  }

  std::optional<drmModeModeInfo> modeInfo(const Mode &mode) const {
    for (std::size_t i = 0; i < modes_.size(); ++i)
      if (modes_[i].width == mode.width && modes_[i].height == mode.height &&
          modes_[i].refresh == mode.refresh)
        return drmModes_[i];
    return cvtMode(mode);
  }

  void release() {
    for (void **owner : {crtc_ ? &crtc_->owner : nullptr,
                         primary_ ? &primary_->owner : nullptr,
                         cursor_ ? &cursor_->owner : nullptr})
      if (owner)
        *owner = nullptr;
    crtc_ = nullptr;
    primary_ = cursor_ = nullptr;
  }

  void addCursor(drmModeAtomicReq *request, const Crtc &crtc,
                 const Plane &plane) {
    auto add = [&](const char *name, std::uint64_t value) {
      if (const std::uint32_t id = plane.props.id(name))
        drmModeAtomicAddProperty(request, plane.id, id, value);
    };
    if (!cursorFramebuffer_) {
      add("FB_ID", 0);
      add("CRTC_ID", 0);
      return;
    }
    const auto w = static_cast<std::uint64_t>(cursorBuffer_->width());
    const auto h = static_cast<std::uint64_t>(cursorBuffer_->height());
    add("FB_ID", cursorFramebuffer_);
    add("CRTC_ID", crtc.id);
    add("SRC_X", 0);
    add("SRC_Y", 0);
    add("SRC_W", w << 16);
    add("SRC_H", h << 16);
    add("CRTC_X", static_cast<std::uint64_t>(cursorX_ - hotspotX_));
    add("CRTC_Y", static_cast<std::uint64_t>(cursorY_ - hotspotY_));
    add("CRTC_W", w);
    add("CRTC_H", h);
  }

  bool apply(const OutputState &state, bool test) {
    if (!sessionActive_)
      return false;
    if (!kms_.atomic())
      return applyLegacy(state, test);
    const bool enabled =
        state.has(OutputState::Enabled) ? state.enabled() : this->enabled();
    const Mode &mode =
        state.has(OutputState::ModeField) ? state.mode() : this->mode();
    const PresentMode presentMode = state.has(OutputState::PresentModeField)
                                        ? state.presentMode()
                                        : this->presentMode();
    const bool hasBuffer =
        state.has(OutputState::BufferField) && state.buffer();
    std::optional<drmModeModeInfo> info;
    if (enabled && !(info = modeInfo(mode)))
      return false;
    if ((presentMode == PresentMode::Adaptive && !capabilities_.adaptiveSync) ||
        (presentMode == PresentMode::Tearing && !capabilities_.tearing) ||
        (state.has(OutputState::HdrField) && state.hdr() &&
         !capabilities_.hdr) ||
        (state.has(OutputState::GammaField) && !state.gamma().empty() &&
         !capabilities_.gamma) ||
        (state.has(OutputState::ColorMatrixField) && state.colorMatrix() &&
         !capabilities_.colorMatrix))
      return false;
    if (hasBuffer && (!enabled || state.buffer()->width() != mode.width ||
                      state.buffer()->height() != mode.height))
      return false;
    const bool modeset =
        enabled &&
        (modeset_ || !this->enabled() ||
         (state.has(OutputState::ModeField) && !(mode == this->mode())));
    if (!test && flipPending_ && (hasBuffer || modeset || !enabled))
      return false;

    Crtc *crtc = crtc_;
    Plane *primary = primary_;
    Plane *cursor = cursor_;
    if (enabled && !crtc) {
      for (Crtc &candidate : kms_.crtcs())
        if (!candidate.owner && (possibleCrtcs_ & (1u << candidate.index))) {
          crtc = &candidate;
          break;
        }
      if (!crtc || !(primary = kms_.freePlane(Plane::Primary, crtc->index)))
        return false;
      cursor = kms_.freePlane(Plane::Cursor, crtc->index);
    }
    if (!crtc) {
      if (!test)
        applied(state);
      return true;
    }

    std::uint32_t framebuffer = 0;
    if (hasBuffer && !(framebuffer = kms_.framebuffer(*state.buffer().get())))
      return false;

    AtomicRequest request(drmModeAtomicAlloc(), &drmModeAtomicFree);
    std::vector<Blob> blobs;
    auto add = [&](std::uint32_t object, const Properties &props,
                   const char *name, std::uint64_t value) {
      const std::uint32_t id = props.id(name);
      if (id)
        drmModeAtomicAddProperty(request.get(), object, id, value);
      return id != 0;
    };
    auto blob = [&](const void *data, std::size_t size) {
      return blobs.emplace_back(kms_.fd(), data, size).id();
    };

    std::uint32_t flags = 0;
    // Async flips may change nothing but the framebuffer.
    constexpr std::uint32_t kDisplayFields =
        OutputState::HdrField | OutputState::ColorimetryField |
        OutputState::GammaField | OutputState::ColorMatrixField |
        OutputState::MaxBpcField | OutputState::ContentTypeField;
    const bool async = presentMode == PresentMode::Tearing && hasBuffer &&
                       !modeset && this->enabled() &&
                       !(state.fields() & kDisplayFields) &&
                       this->presentMode() != PresentMode::Adaptive;
    const bool includeCursor =
        enabled && cursor && (cursorDirty_ || modeset) && !async;
    if (!enabled) {
      add(connector_, props_, "CRTC_ID", 0);
      add(crtc->id, crtc->props, "ACTIVE", 0);
      add(crtc->id, crtc->props, "MODE_ID", 0);
      for (Plane *plane : {primary, cursor})
        if (plane) {
          add(plane->id, plane->props, "FB_ID", 0);
          add(plane->id, plane->props, "CRTC_ID", 0);
        }
      flags |= DRM_MODE_ATOMIC_ALLOW_MODESET;
    } else if (async) {
      add(primary->id, primary->props, "FB_ID", framebuffer);
      flags |= DRM_MODE_PAGE_FLIP_ASYNC;
    } else {
      if (modeset) {
        add(connector_, props_, "CRTC_ID", crtc->id);
        if (const auto good = props_.enumValue("link-status", "Good"))
          add(connector_, props_, "link-status", *good);
        add(crtc->id, crtc->props, "MODE_ID", blob(&*info, sizeof *info));
        add(crtc->id, crtc->props, "ACTIVE", 1);
        flags |= DRM_MODE_ATOMIC_ALLOW_MODESET;
      }
      if (hasBuffer) {
        const auto w = static_cast<std::uint64_t>(mode.width);
        const auto h = static_cast<std::uint64_t>(mode.height);
        const auto id = primary->id;
        const Properties &p = primary->props;
        add(id, p, "FB_ID", framebuffer);
        add(id, p, "CRTC_ID", crtc->id);
        add(id, p, "SRC_X", 0);
        add(id, p, "SRC_Y", 0);
        add(id, p, "SRC_W", w << 16);
        add(id, p, "SRC_H", h << 16);
        add(id, p, "CRTC_X", 0);
        add(id, p, "CRTC_Y", 0);
        add(id, p, "CRTC_W", w);
        add(id, p, "CRTC_H", h);
        if (state.fence())
          add(id, p, "IN_FENCE_FD",
              static_cast<std::uint64_t>(state.fence().get()));
        if (!state.damage().empty() && p.id("FB_DAMAGE_CLIPS")) {
          const auto boxes = state.damage().boxes();
          static_assert(sizeof(drm_mode_rect) == sizeof(boxes[0]));
          add(id, p, "FB_DAMAGE_CLIPS", blob(boxes.data(), boxes.size_bytes()));
        }
      }
      if (state.has(OutputState::PresentModeField) || modeset)
        add(crtc->id, crtc->props, "VRR_ENABLED",
            presentMode == PresentMode::Adaptive);
      if (state.has(OutputState::HdrField)) {
        std::uint32_t id = 0;
        if (const auto &hdr = state.hdr()) {
          hdr_output_metadata metadata{};
          metadata.metadata_type = kStaticMetadataType1;
          auto &frame = metadata.hdmi_metadata_type1;
          frame.eotf = kEotfPq;
          frame.metadata_type = kStaticMetadataType1;
          for (int i = 0; i < 3; ++i) {
            frame.display_primaries[i].x = chromaticity(hdr->primaries[2 * i]);
            frame.display_primaries[i].y =
                chromaticity(hdr->primaries[2 * i + 1]);
          }
          frame.white_point.x = chromaticity(hdr->primaries[6]);
          frame.white_point.y = chromaticity(hdr->primaries[7]);
          frame.max_display_mastering_luminance =
              static_cast<std::uint16_t>(hdr->maxLuminance);
          frame.min_display_mastering_luminance =
              static_cast<std::uint16_t>(hdr->minLuminance * 10000.0f);
          frame.max_cll = static_cast<std::uint16_t>(hdr->maxContentLight);
          frame.max_fall =
              static_cast<std::uint16_t>(hdr->maxFrameAverageLight);
          id = blob(&metadata, sizeof metadata);
        }
        add(connector_, props_, "HDR_OUTPUT_METADATA", id);
      }
      if (state.has(OutputState::ColorimetryField)) {
        const bool bt2020 = state.colorimetry() == Colorimetry::Bt2020;
        const auto value =
            props_.enumValue("Colorspace", bt2020 ? "BT2020_RGB" : "Default");
        if (value)
          add(connector_, props_, "Colorspace", *value);
        else if (bt2020)
          return false;
      }
      if (state.has(OutputState::GammaField)) {
        const auto &gamma = state.gamma();
        std::uint32_t id = 0;
        if (!gamma.empty()) {
          const std::size_t size = gamma.size() / 3;
          if (gamma.size() % 3 ||
              size != crtc->props.value("GAMMA_LUT_SIZE").value_or(0))
            return false;
          std::vector<drm_color_lut> lut(size);
          for (std::size_t i = 0; i < size; ++i)
            lut[i] = {gamma[i], gamma[size + i], gamma[2 * size + i], 0};
          id = blob(lut.data(), lut.size() * sizeof lut[0]);
        }
        add(crtc->id, crtc->props, "GAMMA_LUT", id);
      }
      if (state.has(OutputState::ColorMatrixField)) {
        std::uint32_t id = 0;
        if (const auto &matrix = state.colorMatrix()) {
          drm_color_ctm ctm{};
          for (int i = 0; i < 9; ++i)
            ctm.matrix[i] = ctmValue(matrix->m[static_cast<std::size_t>(i)]);
          id = blob(&ctm, sizeof ctm);
        }
        add(crtc->id, crtc->props, "CTM", id);
      }
      if (state.has(OutputState::MaxBpcField))
        if (const auto range = props_.range("max bpc"))
          add(connector_, props_, "max bpc",
              std::clamp<std::uint64_t>(
                  static_cast<std::uint64_t>(state.maxBpc()), range->first,
                  range->second));
      if (state.has(OutputState::ContentTypeField)) {
        static constexpr const char *kNames[] = {"No Data", "Graphics", "Photo",
                                                 "Cinema", "Game"};
        if (const auto value = props_.enumValue(
                "content type", kNames[static_cast<int>(state.contentType())]))
          add(connector_, props_, "content type", *value);
      }
      if (includeCursor)
        addCursor(request.get(), *crtc, *cursor);
    }

    if (async && !test) {
      pending_ = state.buffer();
      flipPending_ = true;
      cursorFlip_ = false;
      // Async flips take no fence: wait for rendering here.
      if (state.fence()) {
        fenceSource_.reset();
        fence_ = state.fence().duplicate();
        fenceSource_ = loop_.watch(fence_.get(), EventLoop::Readable,
                                   [this, framebuffer](std::uint32_t) {
                                     fenceSource_.reset();
                                     fence_.reset();
                                     if (!tear(framebuffer)) {
                                       dropped();
                                       emitFrame();
                                     }
                                   });
      } else if (!tear(framebuffer)) {
        flipPending_ = false;
        pending_.reset();
        return false;
      }
      applied(state);
      return true;
    }

    const bool event = enabled && (hasBuffer || includeCursor);
    if (test)
      flags |= DRM_MODE_ATOMIC_TEST_ONLY;
    else if (event)
      flags |= DRM_MODE_PAGE_FLIP_EVENT | DRM_MODE_ATOMIC_NONBLOCK;
    if (drmModeAtomicCommit(kms_.fd(), request.get(), flags, events_) != 0) {
      if (!test) {
        ++failures_;
        logWarning("drm: %s: commit failed (%s)", name_.c_str(),
                   std::strerror(errno));
      }
      return false;
    }
    if (test)
      return true;
    if (!enabled)
      logInfo("drm: %s: off", name_.c_str());
    else if (modeset)
      logInfo("drm: %s: %dx%d@%.3f Hz on CRTC %u", name_.c_str(), mode.width,
              mode.height, mode.refresh / 1000.0, crtc->id);
    if (enabled && !stats_->armed())
      stats_->armAfter(statsInterval_);

    if (!enabled) {
      release();
      pending_.reset();
      shown_.reset();
      flipPending_ = cursorFlip_ = vblankQueued_ = false;
    } else if (!crtc_) {
      crtc_ = crtc;
      primary_ = primary;
      cursor_ = cursor;
      for (void **owner : {&crtc->owner, &primary->owner})
        *owner = this;
      if (cursor)
        cursor->owner = this;
    }
    if (enabled)
      modeset_ = false;
    if (includeCursor)
      cursorDirty_ = false;
    if (event) {
      flipPending_ = true;
      cursorFlip_ = !hasBuffer;
      asyncFlip_ = false;
    }
    if (hasBuffer)
      pending_ = state.buffer();
    else if (modeset)
      vblankQueued_ = false;
    applied(state);
    return true;
  }

  // Flips to `framebuffer` at once, or on vblank when the driver will not
  // tear this frame.
  bool tear(std::uint32_t framebuffer) {
    for (const std::uint32_t flags :
         {DRM_MODE_PAGE_FLIP_ASYNC | DRM_MODE_PAGE_FLIP_EVENT |
              DRM_MODE_ATOMIC_NONBLOCK,
          DRM_MODE_PAGE_FLIP_EVENT | DRM_MODE_ATOMIC_NONBLOCK}) {
      AtomicRequest request(drmModeAtomicAlloc(), &drmModeAtomicFree);
      drmModeAtomicAddProperty(request.get(), primary_->id,
                               primary_->props.id("FB_ID"), framebuffer);
      if (drmModeAtomicCommit(kms_.fd(), request.get(), flags, events_) == 0) {
        asyncFlip_ = flags & DRM_MODE_PAGE_FLIP_ASYNC;
        return true;
      }
    }
    ++failures_;
    logWarning("drm: %s: flip failed (%s)", name_.c_str(),
               std::strerror(errno));
    return false;
  }

  // A frame that never reached the screen.
  void dropped() {
    flipPending_ = false;
    pending_.reset();
    Presentation presentation;
    presentation.when = anim::Clock::now();
    presentation.presented = false;
    present(presentation);
  }

  // A cursor-only flip, unless a frame is coming that carries the cursor.
  void updateCursor() {
    if (!crtc_ || !cursor_ || flipPending_ || frameRequested_ ||
        !sessionActive_)
      return;
    AtomicRequest request(drmModeAtomicAlloc(), &drmModeAtomicFree);
    addCursor(request.get(), *crtc_, *cursor_);
    if (drmModeAtomicCommit(kms_.fd(), request.get(),
                            DRM_MODE_PAGE_FLIP_EVENT | DRM_MODE_ATOMIC_NONBLOCK,
                            events_) == 0) {
      flipPending_ = cursorFlip_ = true;
      cursorDirty_ = false;
    } else {
      ++failures_;
    }
  }

  // What reached the screen lately: shows a stalled output in the log.
  void logStats() {
    logInfo("drm: %s: %u frames, %u cursor moves, %u failed commits in %llds%s",
            name_.c_str(), frames_, cursorFlips_, failures_,
            static_cast<long long>(statsInterval_.count()),
            !enabled()        ? " (off)"
            : flipPending_    ? " (a flip is pending)"
            : frameRequested_ ? " (a frame is waiting)"
                              : "");
    frames_ = cursorFlips_ = failures_ = 0;
    // Often at first, then every ten minutes.
    statsInterval_ = std::min(statsInterval_ * 2, std::chrono::seconds(600));
    stats_->armAfter(statsInterval_);
  }

  void emitFrame() {
    if (frameRequested_) {
      frameRequested_ = false;
      frame.emit();
    }
    if (cursorDirty_ && kms_.atomic())
      updateCursor();
  }

  // Legacy modesetting (Kms::atomic() false): SetCrtc for a mode, page flips
  // for frames. There is no test commit: `test` checks what can be checked.
  bool applyLegacy(const OutputState &state, bool test) {
    const bool enabled =
        state.has(OutputState::Enabled) ? state.enabled() : this->enabled();
    const Mode &mode =
        state.has(OutputState::ModeField) ? state.mode() : this->mode();
    const PresentMode presentMode = state.has(OutputState::PresentModeField)
                                        ? state.presentMode()
                                        : this->presentMode();
    const bool hasBuffer =
        state.has(OutputState::BufferField) && state.buffer();
    std::optional<drmModeModeInfo> info;
    if (enabled && !(info = modeInfo(mode)))
      return false;
    if (presentMode == PresentMode::Adaptive ||
        (presentMode == PresentMode::Tearing && !capabilities_.tearing) ||
        (state.has(OutputState::HdrField) && state.hdr()) ||
        (state.has(OutputState::ColorimetryField) &&
         state.colorimetry() != Colorimetry::Default) ||
        (state.has(OutputState::ColorMatrixField) && state.colorMatrix()) ||
        (state.has(OutputState::GammaField) && !state.gamma().empty() &&
         !capabilities_.gamma))
      return false;
    if (hasBuffer && (!enabled || state.buffer()->width() != mode.width ||
                      state.buffer()->height() != mode.height))
      return false;
    const bool modeset =
        enabled &&
        (modeset_ || !this->enabled() ||
         (state.has(OutputState::ModeField) && !(mode == this->mode())));
    // SetCrtc needs a framebuffer: a mode is committed with a frame.
    if (modeset && !hasBuffer && !test)
      return false;
    if (!test && flipPending_ && (hasBuffer || modeset || !enabled))
      return false;

    Crtc *crtc = crtc_;
    Plane *primary = primary_;
    if (enabled && !crtc) {
      for (Crtc &candidate : kms_.crtcs())
        if (!candidate.owner && (possibleCrtcs_ & (1u << candidate.index))) {
          crtc = &candidate;
          break;
        }
      if (!crtc || !(primary = kms_.freePlane(Plane::Primary, crtc->index)))
        return false;
    }
    std::uint32_t framebuffer = 0;
    if (hasBuffer && !(framebuffer = kms_.framebuffer(*state.buffer().get())))
      return false;
    if (test || !crtc) {
      if (!test)
        applied(state);
      return true;
    }

    const int fd = kms_.fd();
    if (!enabled) {
      if (drmModeSetCrtc(fd, crtc->id, 0, 0, 0, nullptr, 0, nullptr) != 0) {
        ++failures_;
        logWarning("drm: %s: could not turn off (%s)", name_.c_str(),
                   std::strerror(errno));
        return false;
      }
      logInfo("drm: %s: off", name_.c_str());
      release();
      pending_.reset();
      shown_.reset();
      flipPending_ = cursorFlip_ = vblankQueued_ = false;
      applied(state);
      return true;
    }

    if (modeset) {
      // SetCrtc takes no fence: rendering finishes first.
      if (state.fence()) {
        pollfd fence{state.fence().get(), POLLIN, 0};
        while (poll(&fence, 1, -1) < 0 && errno == EINTR) {
        }
      }
      drmModeModeInfo modeInfo = *info;
      std::uint32_t connector = connector_;
      if (drmModeSetCrtc(fd, crtc->id, framebuffer, 0, 0, &connector, 1,
                         &modeInfo) != 0) {
        ++failures_;
        logWarning("drm: %s: SetCrtc failed (%s)", name_.c_str(),
                   std::strerror(errno));
        return false;
      }
      logInfo("drm: %s: %dx%d@%.3f Hz on CRTC %u (legacy)", name_.c_str(),
              mode.width, mode.height, mode.refresh / 1000.0, crtc->id);
      if (!crtc_) {
        crtc_ = crtc;
        primary_ = primary;
        crtc->owner = primary->owner = this;
      }
      modeset_ = false;
      pending_ = state.buffer();
      flipPending_ = true;
      cursorFlip_ = asyncFlip_ = false;
      setCrtcDone_->armAfter(std::chrono::nanoseconds(0));
      // A new mode drops the cursor image on some drivers.
      if (cursorBuffer_)
        setLegacyCursor(cursorBuffer_, hotspotX_, hotspotY_);
    } else if (hasBuffer) {
      const bool async = presentMode == PresentMode::Tearing;
      pending_ = state.buffer();
      flipPending_ = true;
      cursorFlip_ = false;
      // Page flips take no fence either: wait for it on the loop.
      if (state.fence()) {
        fenceSource_.reset();
        fence_ = state.fence().duplicate();
        fenceSource_ = loop_.watch(fence_.get(), EventLoop::Readable,
                                   [this, framebuffer, async](std::uint32_t) {
                                     fenceSource_.reset();
                                     fence_.reset();
                                     if (!pageFlip(framebuffer, async)) {
                                       dropped();
                                       emitFrame();
                                     }
                                   });
      } else if (!pageFlip(framebuffer, async)) {
        flipPending_ = false;
        pending_.reset();
        return false;
      }
    }
    if (state.has(OutputState::GammaField) && !state.gamma().empty()) {
      const auto &gamma = state.gamma();
      const auto size = static_cast<int>(gamma.size() / 3);
      std::vector<std::uint16_t> ramps = gamma;
      if (drmModeCrtcSetGamma(fd, crtc->id, static_cast<std::uint32_t>(size),
                              ramps.data(), ramps.data() + size,
                              ramps.data() + 2 * size) != 0)
        logWarning("drm: %s: gamma refused (%s)", name_.c_str(),
                   std::strerror(errno));
    }
    if (!stats_->armed())
      stats_->armAfter(statsInterval_);
    applied(state);
    return true;
  }

  // A legacy page flip to `framebuffer`; async (tearing) when asked and the
  // driver takes it, else on vblank.
  bool pageFlip(std::uint32_t framebuffer, bool async) {
    if (!crtc_)
      return false;
    for (const bool tearing : {async, false}) {
      if (tearing && !capabilities_.tearing)
        continue;
      const std::uint32_t flags =
          DRM_MODE_PAGE_FLIP_EVENT | (tearing ? DRM_MODE_PAGE_FLIP_ASYNC : 0);
      if (drmModePageFlip(kms_.fd(), crtc_->id, framebuffer, flags, events_) ==
          0) {
        asyncFlip_ = tearing;
        return true;
      }
      if (!tearing)
        break;
    }
    ++failures_;
    logWarning("drm: %s: page flip failed (%s)", name_.c_str(),
               std::strerror(errno));
    return false;
  }

  // The legacy cursor: a buffer handle set on the CRTC, moved by ioctl.
  bool setLegacyCursor(std::shared_ptr<gfx::Buffer> buffer, int hotspotX,
                       int hotspotY) {
    std::uint32_t handle = 0;
    if (buffer) {
      const gfx::Dmabuf *dmabuf = buffer->dmabuf();
      if (!dmabuf || buffer->width() > kms_.cursorWidth() ||
          buffer->height() > kms_.cursorHeight() ||
          drmPrimeFDToHandle(kms_.fd(), dmabuf->planes[0].fd.get(), &handle) !=
              0)
        return false;
    }
    if (crtc_ && sessionActive_ &&
        drmModeSetCursor(kms_.fd(), crtc_->id, handle,
                         buffer ? static_cast<std::uint32_t>(buffer->width()) : 0,
                         buffer ? static_cast<std::uint32_t>(buffer->height())
                                : 0) != 0) {
      if (handle)
        drmCloseBufferHandle(kms_.fd(), handle);
      return false;
    }
    // The CRTC holds the buffer now; the old handle can go.
    if (cursorHandle_ && cursorHandle_ != handle)
      drmCloseBufferHandle(kms_.fd(), cursorHandle_);
    cursorHandle_ = handle;
    cursorBuffer_ = std::move(buffer);
    hotspotX_ = hotspotX;
    hotspotY_ = hotspotY;
    if (crtc_ && sessionActive_ && handle)
      drmModeMoveCursor(kms_.fd(), crtc_->id, cursorX_ - hotspotX_,
                        cursorY_ - hotspotY_);
    return true;
  }

  EventLoop &loop_;
  Kms &kms_;
  std::uint32_t connector_;
  void *events_;
  Properties props_;
  std::uint32_t possibleCrtcs_ = 0;
  std::vector<drmModeModeInfo> drmModes_;
  Crtc *crtc_ = nullptr;
  Plane *primary_ = nullptr;
  Plane *cursor_ = nullptr;

  gfx::BufferLock pending_;
  gfx::BufferLock shown_;
  std::optional<OutputState> queued_;
  UniqueFd fence_;
  std::unique_ptr<EventLoop::Source> fenceSource_;
  bool flipPending_ = false;
  bool cursorFlip_ = false;
  bool asyncFlip_ = false;
  bool vblankQueued_ = false;
  bool frameRequested_ = false;
  bool modeset_ = false;
  bool sessionActive_ = true;
  std::unique_ptr<EventLoop::Timer> tick_;
  bool tickWarned_ = false;
  std::unique_ptr<EventLoop::Timer> stats_;
  std::unique_ptr<EventLoop::Timer> setCrtcDone_;
  std::chrono::seconds statsInterval_{10};
  unsigned frames_ = 0;
  unsigned cursorFlips_ = 0;
  unsigned failures_ = 0;

  std::shared_ptr<gfx::Buffer> cursorBuffer_;
  std::uint32_t cursorFramebuffer_ = 0;
  // Legacy: the cursor buffer's handle while the CRTC shows it.
  std::uint32_t cursorHandle_ = 0;
  int cursorX_ = 0;
  int cursorY_ = 0;
  int hotspotX_ = 0;
  int hotspotY_ = 0;
  bool cursorDirty_ = false;
};

namespace {
thread_local Platform *dispatching = nullptr;
} // namespace

Platform::Platform(EventLoop &loop, Session *session,
                   std::unique_ptr<SessionDevice> card, UniqueFd fd)
    : loop_(loop), session_(session), card_(std::move(card)),
      ownFd_(std::move(fd)) {}

std::unique_ptr<Platform> Platform::create(EventLoop &loop, Session &session) {
  for (const std::string &path : session.gpus()) {
    auto card = session.open(path);
    if (!card)
      continue;
    std::unique_ptr<Platform> platform(
        new Platform(loop, &session, std::move(card), {}));
    if (platform->init())
      return platform;
  }
  logCritical("drm: no usable GPU on %s", session.seat().c_str());
  return nullptr;
}

std::unique_ptr<Platform> Platform::create(EventLoop &loop, UniqueFd fd) {
  std::unique_ptr<Platform> platform(
      new Platform(loop, nullptr, nullptr, std::move(fd)));
  return platform->init() ? std::move(platform) : nullptr;
}

Platform::~Platform() {
  source_.reset();
  outputs_.clear();
}

int Platform::fd() const { return card_ ? card_->fd() : ownFd_.get(); }

bool Platform::init() {
  kms_ = std::make_unique<Kms>(fd());
  if (kms_->crtcs().empty())
    return false;
  // Rendering goes through the render node; KMS imports the dmabufs.
  std::string renderNode = "the KMS node";
  if (char *node = drmGetRenderDeviceNameFromFd(fd())) {
    device_ = gfx::Device::create(UniqueFd(open(node, O_RDWR | O_CLOEXEC)));
    if (device_)
      renderNode = node;
    std::free(node);
  }
  if (!device_)
    device_ = gfx::Device::create(UniqueFd(fcntl(fd(), F_DUPFD_CLOEXEC, 0)));
  if (!device_)
    return false;
  if (drmVersionPtr version = drmGetVersion(fd())) {
    logInfo("drm: %s (%s), rendering on %s",
            card_ ? card_->path().c_str() : "a lease", version->name,
            renderNode.c_str());
    drmFreeVersion(version);
  }

  source_ = loop_.watch(fd(), EventLoop::Readable, [this](std::uint32_t) {
    drmEventContext context{};
    context.version = 4;
    context.page_flip_handler2 = [](int, unsigned sequence, unsigned seconds,
                                    unsigned microseconds, unsigned crtc,
                                    void *data) {
      auto *platform = static_cast<Platform *>(data);
      for (auto &output : platform->outputs_)
        if (output->crtc() && output->crtc()->id == crtc) {
          output->flipped(sequence, monotonic(seconds, microseconds));
          return;
        }
    };
    context.sequence_handler = [](int, std::uint64_t, std::uint64_t,
                                  std::uint64_t crtc) {
      for (auto &output : dispatching->outputs_)
        if (output->crtc() && output->crtc()->id == crtc) {
          output->vblank();
          return;
        }
    };
    dispatching = this;
    drmHandleEvent(fd(), &context);
    dispatching = nullptr;
  });
  if (session_) {
    active_ = session_->activeChanged.connect(
        [this](bool active) { activeChanged(active); });
    changed_ = session_->gpuChanged.connect([this](dev_t id) {
      // Switched away, the session scans again when it comes back.
      if (id == card_->id() && session_->active())
        scan();
    });
  }
  scan();
  return true;
}

bool Platform::start() {
  started_ = true;
  for (auto &output : outputs_)
    newOutput.emit(*output);
  return true;
}

std::vector<wayland::Output *> Platform::outputs() const {
  std::vector<wayland::Output *> outputs;
  for (const auto &output : outputs_)
    outputs.push_back(output.get());
  return outputs;
}

void Platform::scan() {
  drmModeRes *resources = drmModeGetResources(fd());
  if (!resources)
    return;
  std::vector<std::uint32_t> connected;
  std::vector<LeaseConnector> leasable;
  leaseCrtcs_.clear();
  for (int i = 0; i < resources->count_connectors; ++i) {
    drmModeConnector *connector =
        drmModeGetConnector(fd(), resources->connectors[i]);
    if (!connector)
      continue;
    const Properties props(fd(), connector->connector_id,
                           DRM_MODE_OBJECT_CONNECTOR);
    const bool nonDesktop = props.value("non-desktop").value_or(0) != 0;
    if (connector->connection == DRM_MODE_CONNECTED && nonDesktop) {
      const char *type = drmModeGetConnectorTypeName(connector->connector_type);
      const std::string name = std::string(type ? type : "Unknown") + "-" +
                               std::to_string(connector->connector_type_id);
      leasable.push_back({connector->connector_id, name, name});
      leaseCrtcs_[connector->connector_id] =
          drmModeConnectorGetPossibleCrtcs(fd(), connector);
    }
    if (connector->connection == DRM_MODE_CONNECTED && !nonDesktop) {
      connected.push_back(connector->connector_id);
      auto it = std::find_if(outputs_.begin(), outputs_.end(), [&](auto &o) {
        return o->connector() == connector->connector_id;
      });
      if (it != outputs_.end()) {
        (*it)->update(connector);
      } else {
        outputs_.push_back(
            std::make_unique<Output>(loop_, *kms_, connector, this));
        logInfo("drm: %s connected: %s", outputs_.back()->name().c_str(),
                outputs_.back()->description().c_str());
        if (started_)
          newOutput.emit(*outputs_.back());
      }
    }
    drmModeFreeConnector(connector);
  }
  drmModeFreeResources(resources);
  std::erase_if(outputs_, [&](const std::unique_ptr<Output> &output) {
    if (std::find(connected.begin(), connected.end(), output->connector()) !=
        connected.end())
      return false;
    logInfo("drm: %s disconnected", output->name().c_str());
    return true;
  });
  if (leasable != leaseConnectors_) {
    leaseConnectors_ = std::move(leasable);
    leaseConnectorsChanged.emit();
  }
}

// The KMS objects a lease holds; their owner is this.
struct Platform::Leased {
  std::uint32_t lessee = 0;
  std::vector<void **> owners;
  ~Leased() {
    for (void **owner : owners)
      *owner = nullptr;
  }
};

UniqueFd Platform::readOnlyFd() {
  char *name = drmGetDeviceNameFromFd2(fd());
  if (!name)
    return {};
  UniqueFd fd(open(name, O_RDWR | O_CLOEXEC));
  std::free(name);
  if (fd && drmIsMaster(fd.get()))
    drmDropMaster(fd.get());
  return fd;
}

std::optional<DrmLeaseProvider::Lease>
Platform::createLease(const std::vector<std::uint32_t> &connectors) {
  auto leased = std::make_unique<Leased>();
  std::vector<std::uint32_t> objects;
  for (const std::uint32_t connector : connectors) {
    const auto possible = leaseCrtcs_.find(connector);
    if (possible == leaseCrtcs_.end())
      return std::nullopt;
    Crtc *crtc = nullptr;
    for (Crtc &candidate : kms_->crtcs())
      if (!candidate.owner && possible->second & (1u << candidate.index)) {
        crtc = &candidate;
        break;
      }
    Plane *primary =
        crtc ? kms_->freePlane(Plane::Primary, crtc->index) : nullptr;
    if (!primary)
      return std::nullopt;
    crtc->owner = primary->owner = leased.get();
    leased->owners.push_back(&crtc->owner);
    leased->owners.push_back(&primary->owner);
    objects.insert(objects.end(), {connector, crtc->id, primary->id});
  }
  std::uint32_t lessee = 0;
  const int lease =
      drmModeCreateLease(fd(), objects.data(), static_cast<int>(objects.size()),
                         O_CLOEXEC, &lessee);
  if (lease < 0)
    return std::nullopt;
  leased->lessee = lessee;
  leases_.push_back(std::move(leased));
  return Lease{UniqueFd(lease), lessee};
}

void Platform::revokeLease(std::uint32_t lessee) {
  const auto it = std::ranges::find_if(
      leases_, [&](const auto &l) { return l->lessee == lessee; });
  if (it == leases_.end())
    return;
  drmModeRevokeLease(fd(), lessee);
  leases_.erase(it);
}

void Platform::activeChanged(bool active) {
  for (auto &output : outputs_)
    if (active)
      output->reactivated();
    else
      output->suspended();
  if (active)
    scan();
}

} // namespace kwx::wayland::drm
