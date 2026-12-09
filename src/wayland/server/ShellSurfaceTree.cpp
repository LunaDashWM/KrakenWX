#include "krakenwx/wayland/server/ShellSurfaceTree.hpp"

namespace kwx::wayland {

ShellSurfaceTree::ShellSurfaceTree(XdgSurface &xdg, scene::Tree &parent)
    : tree_(parent), surface_(xdg.surface(), tree_), xdg_(&xdg) {
  newPopup_ = xdg.newPopup.connect([this](XdgPopup &popup) { add(popup); });
  // Its window geometry moves the popups.
  committed_ = xdg.committed.connect([this] {
    for (const auto &popup : popups_)
      place(*popup);
  });
}

ShellSurfaceTree::ShellSurfaceTree(LayerSurface &layer, scene::Tree &parent)
    : tree_(parent), surface_(layer.surface(), tree_) {
  newPopup_ = layer.newPopup.connect([this](XdgPopup &popup) { add(popup); });
}

ShellSurfaceTree::~ShellSurfaceTree() = default;

void ShellSurfaceTree::add(XdgPopup &popup) {
  auto entry = std::make_unique<Popup>();
  Popup *raw = entry.get();
  XdgSurface &xdg = popup.xdgSurface();
  entry->popup = &popup;
  entry->tree = std::make_unique<ShellSurfaceTree>(xdg, tree_);
  entry->tree->parent_ = this;
  entry->tree->tree().setEnabled(xdg.mapped());
  entry->initialCommit =
      xdg.initialCommit.connect([this, raw] { constrain(*raw); });
  entry->committed = xdg.committed.connect([this, raw] { place(*raw); });
  entry->repositioned =
      popup.repositioned.connect([this, raw] { constrain(*raw); });
  entry->mapping =
      xdg.mapping.connect([raw] { raw->tree->tree().setEnabled(true); });
  entry->unmapping =
      xdg.unmapping.connect([raw] { raw->tree->tree().setEnabled(false); });
  entry->destroying = popup.destroying.connect([this, raw] {
    std::erase_if(popups_, [raw](const auto &p) { return p.get() == raw; });
  });
  place(*entry);
  popups_.push_back(std::move(entry));
}

Point ShellSurfaceTree::offset() const {
  if (!parent_)
    return {};
  const Point above = parent_->offset();
  return {above.x() + static_cast<int>(tree_.x()),
          above.y() + static_cast<int>(tree_.y())};
}

void ShellSurfaceTree::constrain(Popup &popup) const {
  const ShellSurfaceTree *root = this;
  while (root->parent_)
    root = root->parent_;
  if (!root->bounds_) {
    popup.popup->configure(popup.popup->positioner().place());
    return;
  }
  // The bounds relative to this surface's window geometry, which popup
  // positions are relative to.
  const Point at = offset();
  const Rect origin = xdg_ ? xdg_->geometry() : Rect();
  const Rect &bounds = *root->bounds_;
  popup.popup->unconstrain(Rect(bounds.x() - at.x() - origin.x(),
                                bounds.y() - at.y() - origin.y(),
                                bounds.width(), bounds.height()));
}

void ShellSurfaceTree::place(Popup &popup) const {
  // Popup geometry is relative to the parent's window geometry; the popup's
  // own window geometry is inside its surface.
  const Rect origin = xdg_ ? xdg_->geometry() : Rect();
  const Rect inner = popup.popup->xdgSurface().geometry();
  const Rect &box = popup.popup->geometry();
  popup.tree->tree().setPosition(
      static_cast<float>(origin.x() + box.x() - inner.x()),
      static_cast<float>(origin.y() + box.y() - inner.y()));
}

} // namespace kwx::wayland
