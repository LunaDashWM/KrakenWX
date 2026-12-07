#ifdef EXTERNAL
BINDING(0) uniform samplerExternalOES image;
#else
BINDING(0) uniform sampler2D image;
#endif

layout(location = 0) in vec2 uv;
layout(location = 1) in vec2 local;
layout(location = 0) out vec4 color;

void main() {
  vec4 c = texture(image, uv);
  int decode = int(p.shape.w);
  if (decode == TRANSFER_SRGB && c.a > 0.0)
    c.rgb = srgbToLinear(c.rgb / c.a) * c.a;
  else if (decode == TRANSFER_PQ && c.a > 0.0)
    c.rgb = pqToLinear(c.rgb / c.a) * c.a;
  color = c * (p.shape.z * roundedCoverage(local, p.shape.xy, p.radii));
}
