#version 460 core
// A rectangle over where the volume can be on screen (uRect: x0 y0 x1 y1 in
// NDC); fireballFrag marches each pixel's ray.
uniform vec4 uRect;
void main() {
  vec2 p = vec2(gl_VertexID & 1, gl_VertexID >> 1);
  gl_Position = vec4(mix(uRect.xy, uRect.zw, p), 0.0, 1.0);
}
