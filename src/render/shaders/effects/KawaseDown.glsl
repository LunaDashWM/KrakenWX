// Dual Kawase blur, downsampling. u[0].xy: half a texel of `image` times the
// offset.
vec4 effect() {
  vec2 h = p.u[0].xy;
  vec4 sum = texture(image, uv) * 4.0;
  sum += texture(image, uv - h);
  sum += texture(image, uv + h);
  sum += texture(image, uv + vec2(h.x, -h.y));
  sum += texture(image, uv - vec2(h.x, -h.y));
  return sum / 8.0;
}
