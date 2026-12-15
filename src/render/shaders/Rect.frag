VARYING_IN(0) vec2 uv;
VARYING_IN(1) vec2 local;
FRAGMENT_OUTPUT

void main() {
  fragColor = p.color * roundedCoverage(local, p.shape.xy, p.radii);
}
