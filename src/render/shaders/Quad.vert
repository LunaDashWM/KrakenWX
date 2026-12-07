layout(location = 0) out vec2 uv;
layout(location = 1) out vec2 local;

void main() {
  vec2 corner = UNIT_CORNER;
  mat3 transform = mat3(p.column0.xyz, p.column1.xyz, p.column2.xyz);
  vec3 position = transform * vec3(corner, 1.0);
  uv = p.source.xy + corner * p.source.zw;
  local = corner * p.shape.xy;
  gl_Position = vec4(position.xy, 0.0, position.z);
}
