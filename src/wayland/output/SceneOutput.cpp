#include "krakenwx/wayland/output/SceneOutput.hpp"

#include "krakenwx/core/Log.hpp"

#include <drm_fourcc.h>

namespace kwx::wayland {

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
SceneOutput::createTarget(const Mode &mode) const {
  // Opaque formats first: nothing behind an output to blend with.
  for (const std::uint32_t format :
       {DRM_FORMAT_XRGB8888, DRM_FORMAT_XBGR8888, DRM_FORMAT_ARGB8888,
        DRM_FORMAT_ABGR8888}) {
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

bool SceneOutput::test(const Config &config) {
  OutputState state;
  state.setEnabled(config.enabled);
  if (config.enabled) {
    state.setMode(config.mode);
    state.setPresentMode(config.presentMode);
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
    return true;
  }
  const bool sameMode =
      configured_ && config_.enabled && config_.mode == config.mode && target_;
  std::optional<Target> target =
      sameMode ? std::move(target_) : createTarget(config.mode);
  if (!target) {
    logWarning("%s: no format to render and scan out", output_.name().c_str());
    return false;
  }
  state.setMode(config.mode);
  state.setFormat(target->format);
  state.setPresentMode(config.presentMode);
  const Config previous = config_;
  layOut(config);
  sceneOutput_.damageWhole();
  beforePaint.emit(output_.predictPresentation());
  if (!paint(state, *target)) {
    if (configured_)
      layOut(previous);
    if (sameMode)
      target_ = std::move(target);
    sceneOutput_.damageWhole();
    return false;
  }
  config_ = config;
  configured_ = true;
  target_ = std::move(target);
  return true;
}

void SceneOutput::repaint() { sceneOutput_.damageWhole(); }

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
  OutputState state;
  if (!paint(state, *target_))
    output_.scheduleFrame();
}

} // namespace kwx::wayland
