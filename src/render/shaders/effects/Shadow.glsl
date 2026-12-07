// A soft shadow of a rounded rectangle: the rectangle convolved with a
// Gaussian, exact along straight edges.
// u[0]: the shape (x, y, width, height) in quad units. u[1]: its radii.
// u[2]: colour. u[3].x: sigma; u[3].y: 1 to leave the node clear, whose
// shape is u[4] with radii u[5].
float erf(float x) {
  float s = sign(x), a = abs(x);
  float t = 1.0 + (0.278393 + (0.230389 + (0.000972 + 0.078108 * a) * a) * a) * a;
  t *= t;
  return s - s / (t * t);
}

vec4 effect() {
  float d = roundedDistance(local, p.u[0].xy, p.u[0].zw, p.u[1]);
  float sigma = max(p.u[3].x, 1e-3);
  float alpha = 0.5 - 0.5 * erf(d / (sigma * 1.41421356));
  if (p.u[3].y > 0.5) {
    float inside = roundedDistance(local, p.u[4].xy, p.u[4].zw, p.u[5]);
    alpha *= clamp(inside / max(fwidth(inside), 1e-4) + 0.5, 0.0, 1.0);
  }
  return p.u[2] * alpha;
}
