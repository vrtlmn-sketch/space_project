#version 460 core
in vec3  vEmit;
in vec3  vLit;
in float vA;
in vec2  vUV;
in float vDust;
out vec4 FragColor;
void main() {
  // brightest at the head, fading along the tail; soft across
  // (a clod's dust: soft across, thinning toward the tail, where it has spread)
  float k = vDust > 0.5 ? (1.0 - smoothstep(0.0, 1.0, abs(vUV.y))) * mix(0.25, 1.0, vUV.x)
                        : (1.0 - smoothstep(0.3, 1.0, abs(vUV.y))) * mix(0.15, 1.0, vUV.x * vUV.x);
  float a = vA * k;
  if (a < 1e-4) discard;
  FragColor = vec4(vEmit * (vDust > 0.5 ? k * smoothstep(0.85, 1.0, vUV.x) : k) + vLit * a, a);   // premultiplied: sparks shine, clods cover what is behind them
}
