#version 460 core
in vec3  vEmit;
in vec3  vLit;
in float vA;
in vec2  vUV;
out vec4 FragColor;
void main() {
  // brightest at the head, fading along the tail; soft across
  float k = (1.0 - smoothstep(0.3, 1.0, abs(vUV.y))) * mix(0.15, 1.0, vUV.x * vUV.x);
  float a = vA * k;
  if (a < 1e-4) discard;
  FragColor = vec4(vEmit * k + vLit * a, a);   // premultiplied: sparks shine, clods cover what is behind them
}
