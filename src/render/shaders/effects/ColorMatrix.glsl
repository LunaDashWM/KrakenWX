// Colour transforms (dim, saturation, tint, invert, night light) as one 3×4
// matrix on unpremultiplied colour. u[0..2]: rows (r, g, b, offset).
vec4 effect() {
  vec4 c = sampleImage(uv);
  if (c.a <= 0.0)
    return vec4(0.0);
  vec4 straight = vec4(c.rgb / c.a, 1.0);
  vec3 rgb = vec3(dot(p.u[0], straight), dot(p.u[1], straight),
                  dot(p.u[2], straight));
  return vec4(clamp(rgb, 0.0, 1.0) * c.a, c.a);
}
