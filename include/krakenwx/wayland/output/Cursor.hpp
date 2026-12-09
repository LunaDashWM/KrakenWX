#pragma once

#include "krakenwx/core/EventLoop.hpp"
#include "krakenwx/gfx/CursorTheme.hpp"
#include "krakenwx/gfx/Device.hpp"
#include "krakenwx/scene/Scene.hpp"
#include "krakenwx/wayland/output/Output.hpp"
#include "krakenwx/wayland/server/SurfaceTree.hpp"

#include <map>
#include <memory>
#include <string>
#include <vector>

namespace kwx::wayland {

// The pointer's image at a place in the layout: an XCursor of a theme or a
// client's cursor surface. It goes on an output's cursor plane when the
// image fits it exactly, and is drawn in the scene (in its own tree, which
// the compositor keeps on top) on the other outputs.
class Cursor {
public:
  Cursor(EventLoop &loop, scene::Scene &scene, gfx::Device &device);
  ~Cursor();
  Cursor(const Cursor &) = delete;
  Cursor &operator=(const Cursor &) = delete;

  // A child of the scene's root; raise it above the compositor's layers.
  scene::Tree &tree() { return tree_; }

  // Shows on `output`, whose part of the scene is `shown`, until it goes.
  void addOutput(Output &output, scene::Output &shown);
  // An output moved, was resized or changed scale.
  void outputsChanged();

  double x() const { return x_; }
  double y() const { return y_; }
  // In layout coordinates.
  void moveTo(double x, double y);

  // Theme name ("" for XCURSOR_THEME) and size in layout units.
  void setTheme(std::string name, int size);
  // Draws theme cursors `factor` times larger (a shaken pointer).
  void setMagnification(double factor);
  // A theme cursor, falling back to "default".
  void showNamed(std::string name);
  // A client's cursor surface (its role is the client's business).
  void showSurface(Surface &surface, int hotspotX, int hotspotY);
  void hide();
  bool hidden() const { return kind_ == Kind::Hidden; }

private:
  enum class Kind { Hidden, Named, Surface };
  struct Shown {
    Output *output;
    scene::Output *scene;
    bool plane = false;
    Signal<>::Connection destroying;
  };
  // An image for a buffer scale, with its hotspot and size in layout units.
  struct Image {
    std::shared_ptr<gfx::Buffer> buffer;
    int hotspotX = 0;
    int hotspotY = 0;
    double width = 0;
    double height = 0;
    // Its pixels match the scale exactly (planes do not scale).
    bool exact = false;
  };
  std::optional<Image> imageAt(float scale);
  const std::vector<gfx::CursorImage> &named(int pixelSize);
  // The image changed: planes and the scene's copy follow.
  void refresh();
  void place();
  bool putOnPlane(Shown &shown, const Image &image);
  void scheduleAnimation();

  EventLoop &loop_;
  gfx::Device &device_;
  scene::Tree tree_;
  scene::BufferNode node_;
  std::unique_ptr<SurfaceTree> surfaceTree_;
  std::vector<std::unique_ptr<Shown>> shown_;
  double x_ = 0;
  double y_ = 0;

  Kind kind_ = Kind::Hidden;
  std::string themeName_;
  int size_ = 24;
  double magnification_ = 1;
  std::string name_;
  // Themes by pixel size.
  std::map<int, std::unique_ptr<gfx::CursorTheme>> themes_;
  // The frames shown last, for animation timing.
  const std::vector<gfx::CursorImage> *frames_ = nullptr;
  anim::Time animationStart_{};
  std::unique_ptr<EventLoop::Timer> animation_;
  Surface *surface_ = nullptr;
  int hotspotX_ = 0;
  int hotspotY_ = 0;
  Signal<>::Connection surfaceCommitted_;
  Signal<>::Connection surfaceDestroying_;
};

} // namespace kwx::wayland
