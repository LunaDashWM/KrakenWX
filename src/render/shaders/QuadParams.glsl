PARAMS QuadParams {
  // Unit square to normalized device coordinates, by columns.
  vec4 column0;
  vec4 column1;
  vec4 column2;
  // Texture coordinates: origin xy, extent zw.
  vec4 source;
  // Quad width and height, opacity, decode transfer.
  vec4 shape;
  vec4 radii;
  vec4 color;
} p;
