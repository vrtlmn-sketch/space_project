#version 460 core
in vec3  vLit;
in vec3  vEmit;
in float vA;
out vec4 FragColor;
void main() {
  vec2 p = gl_PointCoord * 2.0 - 1.0;
  float r2 = dot(p, p);
  if (r2 > 1.0) discard;
  float k = exp(-3.0 * r2) * (1.0 - r2);
  // Premultiplied: the glow only adds, the dust covers what is behind it and is lit.
  FragColor = vec4(vEmit * k + vLit * vA * k, vA * k);
}
