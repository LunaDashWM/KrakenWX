#pragma once

#include "krakenwx/gfx/Swapchain.hpp"
#include "krakenwx/scene/Graphics.hpp"
#include "krakenwx/wayland/output/Output.hpp"

#include <memory>
#include <optional>

namespace kwx::wayland {

// Shows part of a scene on an output: renders into a swapchain when the scene
// changed there, commits the frame, and sends the frame callbacks.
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
  std::optional<Target> createTarget(const Mode &mode) const;
  void layOut(const Config &config);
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
  Signal<>::Connection frame_;
  Signal<>::Connection frameNeeded_;
};

} // namespace kwx::wayland
