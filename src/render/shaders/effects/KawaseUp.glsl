// Dual Kawase blur, upsampling. u[0].xy: half a texel of `image` times the
// offset.
vec4 effect() {
  vec2 h = p.u[0].xy;
  vec4 sum = texture(image, uv + vec2(-h.x * 2.0, 0.0));
  sum += texture(image, uv + vec2(-h.x, h.y)) * 2.0;
  sum += texture(image, uv + vec2(0.0, h.y * 2.0));
  sum += texture(image, uv + vec2(h.x, h.y)) * 2.0;
  sum += texture(image, uv + vec2(h.x * 2.0, 0.0));
  sum += texture(image, uv + vec2(h.x, -h.y)) * 2.0;
  sum += texture(image, uv + vec2(0.0, -h.y * 2.0));
  sum += texture(image, uv + vec2(-h.x, -h.y)) * 2.0;
  return sum / 12.0;
}
