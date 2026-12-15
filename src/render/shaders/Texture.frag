#ifdef EXTERNAL
BINDING(0) uniform samplerExternalOES image;
#else
BINDING(0) uniform sampler2D image;
#endif

VARYING_IN(0) vec2 uv;
VARYING_IN(1) vec2 local;
FRAGMENT_OUTPUT

void main() {
  vec4 c = texture(image, uv);
  // Pixels whose alpha channel is padding (p.color.a is 1 for them).
  if (p.color.a > 0.5)
    c.a = 1.0;
  int decode = int(p.shape.w);
  if (decode == TRANSFER_SRGB && c.a > 0.0)
    c.rgb = srgbToLinear(c.rgb / c.a) * c.a;
  else if (decode == TRANSFER_PQ && c.a > 0.0)
    c.rgb = pqToLinear(c.rgb / c.a) * c.a;
  fragColor = c * (p.shape.z * roundedCoverage(local, p.shape.xy, p.radii));
}
