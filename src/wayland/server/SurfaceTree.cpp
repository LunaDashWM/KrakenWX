#include "krakenwx/wayland/server/SurfaceTree.hpp"

#include "krakenwx/wayland/server/OutputGlobal.hpp"

#include <algorithm>
#include <ctime>

namespace kwx::wayland {

namespace {

std::uint32_t monotonicMilliseconds() {
  timespec now{};
  clock_gettime(CLOCK_MONOTONIC, &now);
  return static_cast<std::uint32_t>(now.tv_sec * 1000 + now.tv_nsec / 1000000);
}

} // namespace

SurfaceTree::SurfaceTree(Surface &surface, scene::Tree &parent)
    : surface_(&surface), tree_(parent), node_(tree_) {
  node_.data = &surface;
  committed_ = surface.committed.connect([this] { update(); });
  newSubsurface_ = surface.newSubsurface.connect(
      [this](Subsurface &subsurface) { add(subsurface); });
  refreshNeeded_ =
      surface.refreshNeeded.connect([this] { node_.requestFrame(); });
  destroying_ = surface.destroying.connect([this] {
    surface_ = nullptr;
    node_.data = nullptr;
    node_.setBuffer(nullptr);
    committed_.disconnect();
    newSubsurface_.disconnect();
    refreshNeeded_.disconnect();
    destroying_.disconnect();
  });
  frameDone_ = node_.frameDone.connect([this](scene::Output &output) {
    if (!surface_)
      return;
    surface_->sendFrameDone(monotonicMilliseconds());
    if (OutputGlobal *global = OutputGlobal::showing(output))
      surface_->frameSubmitted.emit(*global);
  });
  outputEnter_ = node_.outputEnter.connect(
      [this](scene::Output &output) { outputChanged(output, true); });
  outputLeave_ = node_.outputLeave.connect(
      [this](scene::Output &output) { outputChanged(output, false); });
  for (Subsurface *subsurface : surface.stack())
    if (subsurface)
      add(*subsurface);
  update();
}

void SurfaceTree::outputChanged(scene::Output &output, bool entered) {
  if (!surface_)
    return;
  if (OutputGlobal *global = OutputGlobal::showing(output))
    for (wl_resource *resource : global->resources(surface_->client())) {
      if (entered)
        surface_->sendEnter(resource);
      else
        surface_->sendLeave(resource);
    }
  // Off every output, it keeps the scale it had.
  float scale = 0;
  for (const scene::Output *shown : node_.outputs())
    scale = std::max(scale, shown->scale());
  if (scale > 0)
    surface_->setPreferredScale(scale);
}

SurfaceTree::~SurfaceTree() = default;

void SurfaceTree::add(Subsurface &subsurface) {
  Child child{&subsurface,
              std::make_unique<SurfaceTree>(subsurface.surface(), tree_),
              {}};
  child.tree->tree().setEnabled(false);
  child.destroying = subsurface.destroying.connect([this, &subsurface] {
    std::erase_if(children_,
                  [&](const Child &c) { return c.subsurface == &subsurface; });
  });
  children_.push_back(std::move(child));
}

void SurfaceTree::update() {
  const Surface &surface = *surface_;
  const SurfaceState &state = surface.current();
  node_.setBuffer(surface.buffer(), &surface.bufferDamage());
  node_.setBufferTransform(state.transform);
  node_.setSource(state.viewportSource ? surface.sourceBox() : render::Box{});
  node_.setSize(static_cast<float>(surface.width()),
                static_cast<float>(surface.height()));
  if (state.fields & SurfaceState::OpaqueField)
    node_.setOpaqueRegion(state.opaque);
  if (state.fields & SurfaceState::InputField)
    node_.setInputRegion(state.input);
  restack();
  // Nothing may have changed on screen, yet the client waits for a frame.
  if (!wl_list_empty(&surface.current().frameCallbacks))
    node_.requestFrame();
}

void SurfaceTree::restack() {
  for (Child &child : children_)
    child.tree->tree().setEnabled(false);
  for (Subsurface *entry : surface_->stack()) {
    if (!entry) {
      node_.raiseToTop();
      continue;
    }
    auto it = std::ranges::find(children_, entry, &Child::subsurface);
    if (it == children_.end())
      continue;
    scene::Tree &tree = it->tree->tree();
    tree.setPosition(static_cast<float>(entry->x()),
                     static_cast<float>(entry->y()));
    tree.setEnabled(true);
    tree.raiseToTop();
  }
}

} // namespace kwx::wayland
