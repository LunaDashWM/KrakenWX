// Frosted glass: the blurred backdrop behind the quad, looked up by target
// pixel. u[0]: target pixels to `image` coordinates (origin xy, 1 / size zw).
// u[1].x: saturation; u[1].y: noise; u[1].z: brightness. u[2]: tint
// (premultiplied, laid over).
vec4 effect() {
  vec3 c = texture(image, (gl_FragCoord.xy - p.u[0].xy) * p.u[0].zw).rgb;
  float luma = dot(c, vec3(0.2126, 0.7152, 0.0722));
  c = mix(vec3(luma), c, p.u[1].x) * p.u[1].z;
  c += (hash(gl_FragCoord.xy) - 0.5) * p.u[1].y;
  c = c * (1.0 - p.u[2].a) + p.u[2].rgb;
  return vec4(clamp(c, 0.0, 1.0), 1.0);
}
