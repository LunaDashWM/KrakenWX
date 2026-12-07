#include "krakenwx/scene/Effects.hpp"

#include <algorithm>
#include <cmath>

namespace kwx::scene {

Mesh Mesh::grid(int columns, int rows, float width, float height) {
  Mesh mesh{std::max(1, columns), std::max(1, rows), {}};
  mesh.points.reserve(
      static_cast<std::size_t>((mesh.columns + 1) * (mesh.rows + 1)));
  for (int row = 0; row <= mesh.rows; ++row)
    for (int column = 0; column <= mesh.columns; ++column)
      mesh.points.push_back(
          {width * static_cast<float>(column) /
               static_cast<float>(mesh.columns),
           height * static_cast<float>(row) / static_cast<float>(mesh.rows)});
  return mesh;
}

render::Box Mesh::bounds() const {
  if (points.empty())
    return {};
  float left = INFINITY, top = INFINITY, right = -INFINITY, bottom = -INFINITY;
  for (const auto &[x, y] : points) {
    left = std::min(left, x);
    top = std::min(top, y);
    right = std::max(right, x);
    bottom = std::max(bottom, y);
  }
  return {left, top, right - left, bottom - top};
}

} // namespace kwx::scene
