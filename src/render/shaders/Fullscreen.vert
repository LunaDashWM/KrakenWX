VARYING_OUT(0) vec2 uv;

void main() {
  uv = UNIT_CORNER;
  gl_Position = vec4(uv * 2.0 - 1.0, 0.0, 1.0);
}
