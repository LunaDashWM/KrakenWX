// A border inside the quad's edge, following its corners.
// u[0].x: width; u[0].y: gradient angle (radians); u[0].z: 1 for a gradient.
// u[1]: colour (the gradient's start). u[2]: the gradient's end.
vec4 effect() {
  float width = p.u[0].x;
  float d = roundedDistance(local, vec2(width), p.shape.xy - 2.0 * width,
                            max(p.radii - width, 0.0));
  float inner = clamp(0.5 - d / max(fwidth(d), 1e-4), 0.0, 1.0);
  vec4 c = p.u[1];
  if (p.u[0].z > 0.5) {
    vec2 direction = vec2(cos(p.u[0].y), sin(p.u[0].y));
    float t = clamp(dot(local / p.shape.xy - 0.5, direction) + 0.5, 0.0, 1.0);
    c = mix(p.u[1], p.u[2], t);
  }
  return c * (1.0 - inner);
}
