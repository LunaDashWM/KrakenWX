void main() {
  fragColor = effect() * (p.shape.z * roundedCoverage(local, p.shape.xy, p.radii));
}
