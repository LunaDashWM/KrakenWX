#pragma once

#include "krakenwx/gfx/Swapchain.hpp"
#include "krakenwx/scene/Graphics.hpp"
#include "krakenwx/wayland/output/Output.hpp"

#include <cstdint>
#include <memory>
#include <optional>

namespace kwx::wayland {

// Shows part of a scene on an output: renders into a swapchain when the scene
// changed there, commits the frame, and sends the frame callbacks. A client
// buffer that covers the output texel for texel is shown as it is, without
// compositing (direct scanout), whenever the output takes it.
class SceneOutput {
public:
  struct Config {
    bool enabled = true;
    Mode mode;
    // Layout units to pixels.
    float scale = 1;
    Transform transform = Transform::Normal;
    // Where it is in the layout.
    int x = 0;
    int y = 0;
    PresentMode presentMode = PresentMode::Vsync;
    // What the display is told it shows (HDMI content type).
    ContentType contentType = ContentType::None;
    // HDR10 output (PQ, BT.2020) with this metadata; nullopt for SDR.
    std::optional<HdrMetadata> hdr;
    // With HDR: the luminance SDR white is shown at, in nits.
    float sdrWhite = 203;
    // Shows a qualifying client buffer without compositing it.
    bool directScanout = true;
    friend bool operator==(const Config &, const Config &) = default;
  };

  SceneOutput(Output &output, scene::Scene &scene, scene::Graphics &graphics,
              gfx::Device &device);
  ~SceneOutput();
  SceneOutput(const SceneOutput &) = delete;
  SceneOutput &operator=(const SceneOutput &) = delete;

  Output &output() const { return output_; }
  scene::Output &sceneOutput() { return sceneOutput_; }
  const scene::Output &sceneOutput() const { return sceneOutput_; }
  const Config &config() const { return config_; }
  // Whether `config` could be applied.
  bool test(const Config &config);
  // Applies `config`, showing a frame of it at once; false (and nothing
  // changed) when the output refuses it.
  bool configure(const Config &config);
  // Repaints everything at the next frame.
  void repaint();
  // The present mode and content type from the next frame on, without a
  // modeset; a mode the output lacks falls back to vsync. config() follows
  // once a frame carried them.
  void setPresentation(PresentMode mode, ContentType type);
  // A transform of linear colour (night light), applied before the output's
  // encoding; nullopt for none.
  void setColorTransform(std::optional<Mat3> matrix);
  // Whether the last frame showed a client buffer directly.
  bool scanningOut() const { return scanningOut_; }

  // Before a frame is painted, with when it is expected on screen: advance
  // animations to it.
  Signal<anim::Time> beforePaint;
  // A frame was committed.
  Signal<> painted;

private:
  struct Target {
    std::unique_ptr<gfx::Swapchain> swapchain;
    std::uint32_t format = 0;
  };
  struct Presentation {
    PresentMode mode;
    ContentType type;
  };
  // A buffer format and modifier the output refused to scan out.
  struct Refused {
    std::uint32_t format = 0;
    std::uint64_t modifier = 0;
  };

  std::optional<Target> createTarget(const Mode &mode, bool hdr) const;
  void layOut(const Config &config);
  // How the scene is encoded for `config`: night light and, with HDR, PQ in
  // BT.2020; nullopt when it is shown as it is.
  std::optional<render::Encoding> encoding(const Config &config) const;
  // A frame's state with the pending presentation.
  OutputState frameState() const;
  // Commits the scene's scanout candidate as the frame; false when there is
  // none or the output refused it.
  bool scanOut();
  // Rendering resumes: the swapchain's history no longer matches.
  void stopScanout();
  // Paints and commits `state` with the frame; false when either failed.
  bool paint(OutputState &state, Target &target);
  void frame();

  Output &output_;
  scene::Graphics &graphics_;
  gfx::Device &device_;
  scene::Output sceneOutput_;
  Config config_;
  bool configured_ = false;
  std::optional<Target> target_;
  std::optional<Presentation> pending_;
  std::optional<Mat3> colorTransform_;
  std::optional<Refused> refused_;
  bool scanningOut_ = false;
  Signal<>::Connection frame_;
  Signal<>::Connection frameNeeded_;
};

} // namespace kwx::wayland
