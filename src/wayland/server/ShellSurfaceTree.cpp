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
  entry->tree->tree().setEnabled(xdg.mapped());
  entry->committed = xdg.committed.connect([this, raw] { place(*raw); });
  entry->repositioned =
      popup.repositioned.connect([this, raw] { place(*raw); });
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
