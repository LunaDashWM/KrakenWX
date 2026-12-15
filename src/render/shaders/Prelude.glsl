// One source for every target: Vulkan (VULKAN), OpenGL ES 3.1 and 3.2, 3.0
// (GLES3_0: no binding or varying locations; the renderer binds by name) and
// 2.0 (GLES2, GLSL ES 1.00: uniform structs, attributes and varyings). Shaders
// declare their interface with the macros below rather than with layouts.
// MEDIUMP: OpenGL ES 2.0 without highp in fragment shaders. Both stages then
// take mediump, as uniforms they share must agree.
#ifdef MEDIUMP
precision mediump float;
precision mediump int;
#else
precision highp float;
precision highp int;
#endif

#ifdef VULKAN
#define PARAMS layout(push_constant) uniform
#define BINDING(n) layout(set = 0, binding = n)
#define VARYING_OUT(n) layout(location = n) out
#define VARYING_IN(n) layout(location = n) in
#define FRAGMENT_OUTPUT layout(location = 0) out vec4 fragColor;
#define VERTEX_INDEX gl_VertexIndex
#elif defined(GLES2)
#define PARAMS uniform struct
#define BINDING(n)
#define VARYING_OUT(n) varying
#define VARYING_IN(n) varying
#define FRAGMENT_OUTPUT
#define fragColor gl_FragColor
#define texture texture2D
#ifndef GL_OES_standard_derivatives
#define fwidth(x) 1.0
#endif
// No gl_VertexID: the corner comes from a vertex attribute.
#ifdef VERTEX_STAGE
attribute vec2 kwxCorner;
#endif
#define UNIT_CORNER kwxCorner
#elif defined(GLES3_0)
#define PARAMS layout(std140) uniform
#define BINDING(n)
#define VARYING_OUT(n) out
#define VARYING_IN(n) in
#define FRAGMENT_OUTPUT layout(location = 0) out vec4 fragColor;
#define VERTEX_INDEX gl_VertexID
#else
#define PARAMS layout(std140, binding = 0) uniform
#define BINDING(n) layout(binding = n)
#define VARYING_OUT(n) layout(location = n) out
#define VARYING_IN(n) layout(location = n) in
#define FRAGMENT_OUTPUT layout(location = 0) out vec4 fragColor;
#define VERTEX_INDEX gl_VertexID
#endif

// Transfer numbers match kwx::render::Transfer.
#define TRANSFER_SRGB 0
#define TRANSFER_LINEAR 1
#define TRANSFER_PQ 2

// The corner of the unit square for this vertex of a 4-vertex strip.
#ifndef UNIT_CORNER
#define UNIT_CORNER vec2(float(VERTEX_INDEX & 1), float(VERTEX_INDEX >> 1))
#endif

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
