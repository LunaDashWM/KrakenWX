#pragma once

#include "krakenwx/core/Geometry.hpp"

#include <span>

#include <pixman.h>

namespace kwx {

// A set of pixels made of non-overlapping rectangles (damage, opaque and input
// regions).
class Region {
public:
  Region() { pixman_region32_init(&region_); }
  explicit Region(const Rect &rect);
  Region(const Region &other);
  Region(Region &&other) noexcept;
  Region &operator=(Region other) noexcept;
  ~Region() { pixman_region32_fini(&region_); }

  bool empty() const { return !pixman_region32_not_empty(&region_); }
  Rect bounds() const;
  std::span<const pixman_box32_t> boxes() const;
  bool contains(Point point) const;
  bool intersects(const Rect &rect) const;

  void clear();
  void add(const Rect &rect);
  void add(const Region &other);
  void subtract(const Region &other);
  void intersect(const Rect &rect);
  void intersect(const Region &other);
  void translate(int dx, int dy);
  // Grows every rectangle by `pixels` on each side (blur needs neighbours).
  void expand(int pixels);

  void swap(Region &other) noexcept { std::swap(region_, other.region_); }
  pixman_region32_t *native() { return &region_; }
  const pixman_region32_t *native() const { return &region_; }

private:
  pixman_region32_t region_;
};

} // namespace kwx
