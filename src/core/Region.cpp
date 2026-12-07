#include "krakenwx/core/Region.hpp"

#include <vector>

namespace kwx {

Region::Region(const Rect &rect) {
  pixman_region32_init(&region_);
  add(rect);
}

Region::Region(const Region &other) {
  pixman_region32_init(&region_);
  pixman_region32_copy(&region_, &other.region_);
}

Region::Region(Region &&other) noexcept {
  pixman_region32_init(&region_);
  swap(other);
}

Region &Region::operator=(Region other) noexcept {
  swap(other);
  return *this;
}

Rect Region::bounds() const {
  const auto *box = pixman_region32_extents(&region_);
  return {box->x1, box->y1, box->x2 - box->x1, box->y2 - box->y1};
}

std::span<const pixman_box32_t> Region::boxes() const {
  int count = 0;
  const auto *boxes = pixman_region32_rectangles(&region_, &count);
  return {boxes, static_cast<std::size_t>(count)};
}

bool Region::contains(Point point) const {
  return pixman_region32_contains_point(&region_, point.x(), point.y(),
                                        nullptr);
}

bool Region::intersects(const Rect &rect) const {
  if (rect.isEmpty())
    return false;
  pixman_box32_t box{rect.x(), rect.y(), rect.x() + rect.width(),
                     rect.y() + rect.height()};
  return pixman_region32_contains_rectangle(
             const_cast<pixman_region32_t *>(&region_), &box) != PIXMAN_REGION_OUT;
}

void Region::clear() { pixman_region32_clear(&region_); }

void Region::add(const Rect &rect) {
  if (rect.isEmpty())
    return;
  pixman_region32_union_rect(&region_, &region_, rect.x(), rect.y(),
                             static_cast<unsigned>(rect.width()),
                             static_cast<unsigned>(rect.height()));
}

void Region::add(const Region &other) {
  pixman_region32_union(&region_, &region_, &other.region_);
}

void Region::subtract(const Region &other) {
  pixman_region32_subtract(&region_, &region_, &other.region_);
}

void Region::intersect(const Rect &rect) {
  if (rect.isEmpty()) {
    clear();
    return;
  }
  pixman_region32_intersect_rect(&region_, &region_, rect.x(), rect.y(),
                                 static_cast<unsigned>(rect.width()),
                                 static_cast<unsigned>(rect.height()));
}

void Region::intersect(const Region &other) {
  pixman_region32_intersect(&region_, &region_, &other.region_);
}

void Region::translate(int dx, int dy) {
  pixman_region32_translate(&region_, dx, dy);
}

void Region::expand(int pixels) {
  if (pixels <= 0)
    return;
  std::vector<pixman_box32_t> grown;
  for (const auto &box : boxes())
    grown.push_back({box.x1 - pixels, box.y1 - pixels, box.x2 + pixels,
                     box.y2 + pixels});
  pixman_region32_fini(&region_);
  pixman_region32_init_rects(&region_, grown.data(),
                             static_cast<int>(grown.size()));
}

} // namespace kwx
