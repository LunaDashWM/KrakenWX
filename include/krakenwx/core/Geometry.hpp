#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace kwx {

struct PointF;

struct Point {
  int x = 0;
  int y = 0;

  constexpr bool isNull() const noexcept { return x == 0 && y == 0; }

  constexpr operator PointF() const noexcept;

  constexpr Point &operator+=(Point other) noexcept {
    x += other.x;
    y += other.y;
    return *this;
  }
  constexpr Point &operator-=(Point other) noexcept {
    x -= other.x;
    y -= other.y;
    return *this;
  }
  friend constexpr Point operator+(Point a, Point b) noexcept {
    return {a.x + b.x, a.y + b.y};
  }
  friend constexpr Point operator-(Point a, Point b) noexcept {
    return {a.x - b.x, a.y - b.y};
  }
  friend constexpr Point operator-(Point a) noexcept { return {-a.x, -a.y}; }
  friend constexpr bool operator==(Point, Point) noexcept = default;
};

struct PointF {
  double x = 0.0;
  double y = 0.0;

  Point toPoint() const noexcept {
    return {static_cast<int>(std::lround(x)), static_cast<int>(std::lround(y))};
  }
  friend constexpr PointF operator+(PointF a, PointF b) noexcept {
    return {a.x + b.x, a.y + b.y};
  }
  friend constexpr PointF operator-(PointF a, PointF b) noexcept {
    return {a.x - b.x, a.y - b.y};
  }
  friend constexpr bool operator==(PointF, PointF) noexcept = default;
};

constexpr Point::operator PointF() const noexcept {
  return {static_cast<double>(x), static_cast<double>(y)};
}

// -1 by -1 when unset, so "no size" differs from 0 by 0.
struct Size {
  int width = -1;
  int height = -1;

  constexpr bool isNull() const noexcept { return width == 0 && height == 0; }
  constexpr bool isEmpty() const noexcept { return width <= 0 || height <= 0; }
  constexpr bool isValid() const noexcept { return width >= 0 && height >= 0; }
  constexpr Size boundedTo(Size other) const noexcept {
    return {std::min(width, other.width), std::min(height, other.height)};
  }
  constexpr Size expandedTo(Size other) const noexcept {
    return {std::max(width, other.width), std::max(height, other.height)};
  }
  // Largest size inside bounds that keeps this size's aspect ratio.
  constexpr Size scaledToFit(Size bounds) const noexcept {
    if (width == 0 || height == 0)
      return bounds;
    const auto scaledWidth =
        static_cast<std::int64_t>(bounds.height) * width / height;
    if (scaledWidth <= bounds.width)
      return {static_cast<int>(scaledWidth), bounds.height};
    return {bounds.width,
            static_cast<int>(static_cast<std::int64_t>(bounds.width) * height /
                             width)};
  }
  friend constexpr bool operator==(Size, Size) noexcept = default;
};

// right() and bottom() are the last pixel inside.
struct Rect {
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;

  constexpr int right() const noexcept { return x + width - 1; }
  constexpr int bottom() const noexcept { return y + height - 1; }
  constexpr Size size() const noexcept { return {width, height}; }
  constexpr Point center() const noexcept {
    return {static_cast<int>((static_cast<std::int64_t>(x) + right()) / 2),
            static_cast<int>((static_cast<std::int64_t>(y) + bottom()) / 2)};
  }

  constexpr bool isNull() const noexcept { return width == 0 && height == 0; }
  constexpr bool isEmpty() const noexcept { return width <= 0 || height <= 0; }
  constexpr bool isValid() const noexcept { return width > 0 && height > 0; }

  constexpr void moveCenter(Point point) noexcept {
    x = point.x - (width - 1) / 2;
    y = point.y - (height - 1) / 2;
  }
  constexpr Rect translated(int dx, int dy) const noexcept {
    return {x + dx, y + dy, width, height};
  }
  constexpr Rect translated(Point delta) const noexcept {
    return translated(delta.x, delta.y);
  }
  // Moves each edge by its own amount.
  constexpr Rect adjusted(int left, int top, int rightEdge,
                          int bottomEdge) const noexcept {
    return {x + left, y + top, width + rightEdge - left,
            height + bottomEdge - top};
  }

  constexpr bool contains(Point point) const noexcept {
    return isValid() && point.x >= x && point.x <= right() && point.y >= y &&
           point.y <= bottom();
  }
  constexpr bool contains(int px, int py) const noexcept {
    return contains(Point{px, py});
  }
  constexpr bool contains(const Rect &other) const noexcept {
    return isValid() && other.isValid() && other.x >= x &&
           other.right() <= right() && other.y >= y &&
           other.bottom() <= bottom();
  }
  constexpr bool intersects(const Rect &other) const noexcept {
    return isValid() && other.isValid() && x <= other.right() &&
           other.x <= right() && y <= other.bottom() && other.y <= bottom();
  }
  constexpr Rect intersected(const Rect &other) const noexcept {
    if (!intersects(other))
      return {};
    const int left = std::max(x, other.x);
    const int top = std::max(y, other.y);
    return {left, top, std::min(right(), other.right()) - left + 1,
            std::min(bottom(), other.bottom()) - top + 1};
  }
  constexpr Rect united(const Rect &other) const noexcept {
    if (isNull())
      return other;
    if (other.isNull())
      return *this;
    const int left = std::min(x, other.x);
    const int top = std::min(y, other.y);
    return {left, top, std::max(right(), other.right()) - left + 1,
            std::max(bottom(), other.bottom()) - top + 1};
  }
  friend constexpr bool operator==(const Rect &,
                                   const Rect &) noexcept = default;
};

} // namespace kwx
