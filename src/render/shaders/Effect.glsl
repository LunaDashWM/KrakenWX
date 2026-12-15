// The interface every effect is compiled against, after EffectParams.glsl.
// An effect defines `vec4 effect()`, returning premultiplied colour; the
// quad's rounded corners and opacity are applied after it.
BINDING(0) uniform sampler2D image;
BINDING(1) uniform sampler2D image1;

// Texture coordinates of `image`, and the position in quad units.
VARYING_IN(0) vec2 uv;
VARYING_IN(1) vec2 local;
FRAGMENT_OUTPUT

// Samples `image` decoded for the target.
vec4 sampleImage(vec2 at) {
  vec4 c = texture(image, at);
  int decode = int(p.shape.w);
  if (decode == TRANSFER_SRGB && c.a > 0.0)
    c.rgb = srgbToLinear(c.rgb / c.a) * c.a;
  else if (decode == TRANSFER_PQ && c.a > 0.0)
    c.rgb = pqToLinear(c.rgb / c.a) * c.a;
  return c;
}

// Signed distance to a rounded rectangle at `origin` of `size`; radii as in
// roundedCoverage.
float roundedDistance(vec2 at, vec2 origin, vec2 size, vec4 radii) {
  vec2 halfSize = size * 0.5;
  vec2 q = at - origin - halfSize;
  float r = q.x < 0.0 ? (q.y < 0.0 ? radii.x : radii.w)
                      : (q.y < 0.0 ? radii.y : radii.z);
  r = min(r, min(halfSize.x, halfSize.y));
  vec2 d = abs(q) - halfSize + r;
  return length(max(d, 0.0)) + min(max(d.x, d.y), 0.0) - r;
}

float hash(vec2 at) {
  return fract(sin(dot(at, vec2(12.9898, 78.233))) * 43758.5453);
}
