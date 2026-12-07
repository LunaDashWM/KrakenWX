layout(location = 0) in vec2 uv;
layout(location = 1) in vec2 local;
layout(location = 0) out vec4 color;

void main() {
  color = p.color * roundedCoverage(local, p.shape.xy, p.radii);
}
