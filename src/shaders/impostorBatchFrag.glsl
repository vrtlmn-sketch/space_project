#version 460 core
out vec4 FragColor;

flat in vec3 vColor;
uniform int  uDepthOnly;

void main() {
  vec2  d  = gl_PointCoord * 2.0 - 1.0;
  float r2 = dot(d, d);
  if (!(r2 <= (uDepthOnly != 0 ? 0.25 : 1.0))) discard;   // negated so a NaN discards
  FragColor = vec4(vColor * exp(-r2 * 3.0), 1.0);
}
