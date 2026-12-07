// Dissolves the image into noise. u[0].x: progress (0 whole, 1 gone);
// u[0].y: glowing edge width (in progress units); u[0].z: noise cell size in
// quad units; u[0].w: seed. u[1]: edge colour.
vec4 effect() {
  vec2 cell = floor(local / max(p.u[0].z, 1.0));
  float n = hash(cell + p.u[0].w);
  float progress = p.u[0].x * (1.0 + p.u[0].y);
  if (n < progress - p.u[0].y)
    return vec4(0.0);
  vec4 c = sampleImage(uv);
  if (n < progress)
    return mix(c, p.u[1] * c.a, 1.0 - (progress - n) / max(p.u[0].y, 1e-4));
  return c;
}
