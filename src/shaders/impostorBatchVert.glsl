#version 460 core
// The far dots of one pass in one draw (Renderer::FlushImpostorBatch): what
// impostorVert.glsl takes as uniforms, one dot at a time, comes per point.
layout(location = 0) in vec3  aNdc;
layout(location = 1) in float aPointPx;
layout(location = 2) in vec3  aColor;

flat out vec3 vColor;

void main() {
  gl_Position  = vec4(aNdc, 1.0);
  gl_PointSize = aPointPx;
  vColor       = aColor;
}
