#include "krakenwx/wayland/output/SceneOutput.hpp"

#include "krakenwx/core/Log.hpp"

#include <drm_fourcc.h>

#include <span>
#include <utility>

namespace kwx::wayland {
namespace {

// Linear BT.709 (sRGB) primaries to BT.2020 (ITU-R BT.2087).
constexpr Mat3 kBt709ToBt2020{{0.6274f, 0.3293f, 0.0433f, //
                               0.0691f, 0.9195f, 0.0114f, //
                               0.0164f, 0.0880f, 0.8956f}};
// PQ's peak in nits: linear 1.0 is this bright.
constexpr float kPqPeak = 10000;

PresentMode supported(PresentMode mode, const OutputCapabilities &caps) {
  if ((mode == PresentMode::Adaptive && !caps.adaptiveSync) ||
      (mode == PresentMode::Tearing && !caps.tearing))
    return PresentMode::Vsync;
  return mode;
}

} // namespace

SceneOutput::SceneOutput(Output &output, scene::Scene &scene,
                         scene::Graphics &graphics, gfx::Device &device)
    : output_(output), graphics_(graphics), device_(device),
      sceneOutput_(scene) {
  frame_ = output.frame.connect([this] { frame(); });
  frameNeeded_ = sceneOutput_.frameNeeded.connect([this] {
    if (configured_ && config_.enabled)
      output_.scheduleFrame();
  });
}

SceneOutput::~SceneOutput() = default;

std::optional<SceneOutput::Target>
SceneOutput::createTarget(const Mode &mode, bool hdr) const {
  // Opaque formats first: nothing behind an output to blend with. HDR takes
  // 10 bits a channel; PQ bands at 8.
  static constexpr std::uint32_t kSdr[] = {
      DRM_FORMAT_XRGB8888, DRM_FORMAT_XBGR8888, DRM_FORMAT_ARGB8888,
      DRM_FORMAT_ABGR8888};
  static constexpr std::uint32_t kHdr[] = {
      DRM_FORMAT_XRGB2101010, DRM_FORMAT_XBGR2101010, DRM_FORMAT_ARGB2101010,
      DRM_FORMAT_ABGR2101010};
  const std::span<const std::uint32_t> formats =
      hdr ? std::span<const std::uint32_t>(kHdr)
          : std::span<const std::uint32_t>(kSdr);
  for (const std::uint32_t format : formats) {
    auto modifiers =
        output_.scanoutModifiers(format, graphics_.renderFormats());
    if (modifiers.empty())
      continue;
    auto swapchain = std::make_unique<gfx::Swapchain>(
        device_, mode.width, mode.height, format, std::move(modifiers),
        gfx::Device::Render | gfx::Device::Scanout);
    return Target{std::move(swapchain), format};
  }
  return std::nullopt;
}

void SceneOutput::layOut(const Config &config) {
  const bool swapped = swapsAxes(config.transform);
  sceneOutput_.setSize(swapped ? config.mode.height : config.mode.width,
                       swapped ? config.mode.width : config.mode.height);
  sceneOutput_.setScale(config.scale);
  sceneOutput_.setTransform(config.transform);
  sceneOutput_.setPosition(config.x, config.y);
}

std::optional<render::Encoding>
SceneOutput::encoding(const Config &config) const {
  if (!config.hdr) {
    if (!colorTransform_)
      return std::nullopt;
    render::Encoding encoding;
    encoding.matrix = *colorTransform_;
    return encoding;
  }
  // SDR content is BT.709; the display takes PQ in BT.2020.
  render::Encoding encoding;
  encoding.transfer = render::Transfer::Pq;
  encoding.matrix =
      colorTransform_ ? kBt709ToBt2020 * *colorTransform_ : kBt709ToBt2020;
  encoding.scale = config.sdrWhite / kPqPeak;
  return encoding;
}

bool SceneOutput::test(const Config &config) {
  OutputState state;
  state.setEnabled(config.enabled);
  if (config.enabled) {
    state.setMode(config.mode);
    state.setPresentMode(config.presentMode);
    if (config.hdr)
      state.setHdr(config.hdr);
  }
  return output_.test(state);
}

bool SceneOutput::configure(const Config &config) {
  OutputState state;
  state.setEnabled(config.enabled);
  if (!config.enabled) {
    if (!output_.commit(state))
      return false;
    config_ = config;
    configured_ = true;
    target_.reset();
    pending_.reset();
    stopScanout();
    return true;
  }
  const bool hdr = config.hdr.has_value();
  const bool sameTarget = configured_ && config_.enabled &&
                          config_.mode == config.mode &&
                          config_.hdr.has_value() == hdr && target_;
  std::optional<Target> target =
      sameTarget ? std::move(target_) : createTarget(config.mode, hdr);
  if (!target) {
    logWarning("%s: no format to render and scan out%s",
               output_.name().c_str(), hdr ? " in HDR" : "");
    return false;
  }
  const PresentMode presentMode =
      supported(config.presentMode, output_.capabilities());
  state.setMode(config.mode);
  state.setFormat(target->format);
  state.setPresentMode(presentMode);
  state.setContentType(config.contentType);
  if (!configured_ || config_.hdr != config.hdr) {
    state.setHdr(config.hdr);
    state.setColorimetry(hdr ? Colorimetry::Bt2020 : Colorimetry::Default);
    if (hdr)
      state.setMaxBpc(10);
  }
  const Config previous = config_;
  const std::optional<render::Encoding> previousEncoding =
      sceneOutput_.encoding();
  layOut(config);
  sceneOutput_.setEncoding(encoding(config));
  stopScanout();
  sceneOutput_.damageWhole();
  beforePaint.emit(output_.predictPresentation());
  if (!paint(state, *target)) {
    if (configured_)
      layOut(previous);
    sceneOutput_.setEncoding(previousEncoding);
    if (sameTarget)
      target_ = std::move(target);
    sceneOutput_.damageWhole();
    return false;
  }
  config_ = config;
  config_.presentMode = presentMode;
  configured_ = true;
  target_ = std::move(target);
  pending_.reset();
  refused_.reset();
  return true;
}

void SceneOutput::repaint() { sceneOutput_.damageWhole(); }

void SceneOutput::setPresentation(PresentMode mode, ContentType type) {
  mode = supported(mode, output_.capabilities());
  const Presentation wanted =
      pending_ ? *pending_
               : Presentation{config_.presentMode, config_.contentType};
  if (wanted.mode == mode && wanted.type == type)
    return;
  if (config_.presentMode == mode && config_.contentType == type)
    pending_.reset();
  else
    pending_ = Presentation{mode, type};
  // A frame carries the change even when nothing on screen moves.
  if (configured_ && config_.enabled)
    sceneOutput_.damageWhole();
}

void SceneOutput::setColorTransform(std::optional<Mat3> matrix) {
  if (colorTransform_.has_value() == matrix.has_value() &&
      (!matrix || colorTransform_->m == matrix->m))
    return;
  colorTransform_ = matrix;
  sceneOutput_.setEncoding(encoding(config_));
}

OutputState SceneOutput::frameState() const {
  OutputState state;
  if (pending_) {
    state.setPresentMode(pending_->mode);
    state.setContentType(pending_->type);
  }
  return state;
}

bool SceneOutput::scanOut() {
  std::shared_ptr<gfx::Buffer> buffer =
      config_.directScanout ? sceneOutput_.scanoutCandidate() : nullptr;
  const gfx::Dmabuf *dmabuf = buffer ? buffer->dmabuf() : nullptr;
  if (!dmabuf || (refused_ && refused_->format == dmabuf->format &&
                  refused_->modifier == dmabuf->modifier)) {
    stopScanout();
    return false;
  }
  OutputState state = frameState();
  state.setBuffer(gfx::BufferLock(std::move(buffer)), sceneOutput_.damage());
  if (!output_.commit(state)) {
    // Not something this output's plane takes: compose buffers of this
    // format and modifier until the next configure.
    refused_ = Refused{dmabuf->format, dmabuf->modifier};
    stopScanout();
    return false;
  }
  scanningOut_ = true;
  sceneOutput_.painted();
  sceneOutput_.sendFrameDone();
  painted.emit();
  return true;
}

void SceneOutput::stopScanout() {
  // The swapchain missed the frames shown directly: repaint it whole.
  if (std::exchange(scanningOut_, false))
    sceneOutput_.damageWhole();
}

bool SceneOutput::paint(OutputState &state, Target &target) {
  gfx::Swapchain::Image image = target.swapchain->acquire();
  if (!image.buffer)
    return false;
  const Region damage = sceneOutput_.damage();
  auto fence = graphics_.paint(sceneOutput_, image.buffer, image.age);
  if (!fence)
    return false;
  state.setBuffer(std::move(image.buffer), damage, std::move(*fence));
  if (!output_.commit(state)) {
    // Painted for nothing: the next frame paints it all again.
    sceneOutput_.damageWhole();
    return false;
  }
  sceneOutput_.sendFrameDone();
  painted.emit();
  return true;
}

void SceneOutput::frame() {
  if (!configured_ || !config_.enabled || !target_)
    return;
  beforePaint.emit(output_.predictPresentation());
  if (!sceneOutput_.needsFrame()) {
    // Only frame callbacks wait.
    sceneOutput_.sendFrameDone();
    return;
  }
  bool committed = scanOut();
  if (!committed) {
    OutputState state = frameState();
    committed = paint(state, *target_);
  }
  if (committed) {
    if (pending_) {
      config_.presentMode = pending_->mode;
      config_.contentType = pending_->type;
      pending_.reset();
    }
    return;
  }
  if (pending_) {
    // The output refused the presentation: keep showing frames without it.
    logWarning("%s: refused the present mode or content type",
               output_.name().c_str());
    pending_.reset();
    sceneOutput_.damageWhole();
  }
  output_.scheduleFrame();
}

} // namespace kwx::wayland
