PARAMS EncodeParams {
  vec4 column0;
  vec4 column1;
  vec4 column2;
  // Transfer, scale.
  vec4 options;
} p;

BINDING(0) uniform sampler2D image;

VARYING_IN(0) vec2 uv;
FRAGMENT_OUTPUT

void main() {
  vec4 c = texture(image, uv);
  vec3 rgb = c.a > 0.0 ? c.rgb / c.a : vec3(0.0);
  rgb = max(mat3(p.column0.xyz, p.column1.xyz, p.column2.xyz) * rgb, 0.0) *
        p.options.y;
  int transfer = int(p.options.x);
  if (transfer == TRANSFER_SRGB)
    rgb = linearToSrgb(rgb);
  else if (transfer == TRANSFER_PQ)
    rgb = linearToPq(rgb);
  fragColor = vec4(rgb * c.a, c.a);
}
