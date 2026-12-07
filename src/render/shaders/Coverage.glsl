// Coverage of a rounded rectangle of `size` at `local`, antialiased over one
// screen pixel. Radii: top-left, top-right, bottom-right, bottom-left.
float roundedCoverage(vec2 local, vec2 size, vec4 radii) {
  vec2 halfSize = size * 0.5;
  vec2 q = local - halfSize;
  float r = q.x < 0.0 ? (q.y < 0.0 ? radii.x : radii.w)
                      : (q.y < 0.0 ? radii.y : radii.z);
  if (r <= 0.0)
    return 1.0;
  vec2 d = abs(q) - halfSize + r;
  float distance = length(max(d, 0.0)) + min(max(d.x, d.y), 0.0) - r;
  return clamp(0.5 - distance / max(fwidth(distance), 1e-4), 0.0, 1.0);
}
