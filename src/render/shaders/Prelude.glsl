precision highp float;
precision highp int;

#ifdef VULKAN
#define PARAMS layout(push_constant) uniform
#define VERTEX_INDEX gl_VertexIndex
#define BINDING(n) layout(set = 0, binding = n)
#else
#define PARAMS layout(std140, binding = 0) uniform
#define VERTEX_INDEX gl_VertexID
#define BINDING(n) layout(binding = n)
#endif

// Transfer numbers match kwx::render::Transfer.
#define TRANSFER_SRGB 0
#define TRANSFER_LINEAR 1
#define TRANSFER_PQ 2

// The corner of the unit square for this vertex of a 4-vertex strip.
#define UNIT_CORNER vec2(float(VERTEX_INDEX & 1), float(VERTEX_INDEX >> 1))

vec3 srgbToLinear(vec3 c) {
  return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)),
             step(vec3(0.04045), c));
}

vec3 linearToSrgb(vec3 c) {
  return mix(c * 12.92, 1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055,
             step(vec3(0.0031308), c));
}

vec3 pqToLinear(vec3 c) {
  const float m1 = 0.1593017578125, m2 = 78.84375;
  const float c1 = 0.8359375, c2 = 18.8515625, c3 = 18.6875;
  vec3 e = pow(clamp(c, 0.0, 1.0), vec3(1.0 / m2));
  return pow(max(e - c1, 0.0) / (c2 - c3 * e), vec3(1.0 / m1));
}

vec3 linearToPq(vec3 c) {
  const float m1 = 0.1593017578125, m2 = 78.84375;
  const float c1 = 0.8359375, c2 = 18.8515625, c3 = 18.6875;
  vec3 p = pow(clamp(c, 0.0, 1.0), vec3(m1));
  return pow((c1 + c2 * p) / (1.0 + c3 * p), vec3(m2));
}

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
