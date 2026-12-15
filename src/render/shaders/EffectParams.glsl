// The parameters of an effect: QuadParams' members, then the effect's own.
// The GLES renderer compiles effects' vertex stage against this block too, as
// OpenGL ES 2.0 needs both stages to declare `p` alike.
PARAMS EffectParams {
  vec4 column0;
  vec4 column1;
  vec4 column2;
  // Texture coordinates of `image`: origin xy, extent zw.
  vec4 source;
  // Quad width and height, opacity, decode transfer of `image`.
  vec4 shape;
  vec4 radii;
  vec4 color;
  // The effect's own parameters.
  vec4 u[8];
} p;
