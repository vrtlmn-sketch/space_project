#version 460 core
// ─── The stored cloud noise: one slice of a block that repeats in every direction ───
// Rising air comes up as heads, each swelling out until it meets its
// neighbours: rounded on top, creased in between. That shape is "how far is it
// to the nearest of a scatter of points", not smooth noise, and it costs too
// much to work out at every step of every cloud ray. So it is worked out once,
// here, and looked up (landCompositeFrag.glsl, cloudGlobe).
in vec2 vUV;
layout (location = 0) out vec4 FragColor;
uniform float uSlice;
uniform int   uOne;       // 1. A loop the compiler cannot count is not unrolled: nine copies of 27 cells took it a minute.

float ch(vec3 p) { p = fract(p * 0.3183099 + 0.1); p *= 17.0; return fract(p.x * p.y * p.z * (p.x + p.y + p.z)); }
float chP(vec3 c, float per) { return ch(mod(c, per)); }
float cnP(vec3 x, float per) {
  vec3 i = floor(x), f = fract(x);
  f = f * f * (3.0 - 2.0 * f);
  return mix(mix(mix(chP(i, per), chP(i + vec3(1,0,0), per), f.x), mix(chP(i + vec3(0,1,0), per), chP(i + vec3(1,1,0), per), f.x), f.y),
             mix(mix(chP(i + vec3(0,0,1), per), chP(i + vec3(1,0,1), per), f.x), mix(chP(i + vec3(0,1,1), per), chP(i + vec3(1,1,1), per), f.x), f.y), f.z);
}
// One point to a cell: 1 at a point, 0 a cell away from any.
float headsP(vec3 x, float per) {
  vec3 i = floor(x), f = fract(x);
  float dm = 1.0;
  for (int z = -uOne; z <= uOne; ++z) for (int y = -uOne; y <= uOne; ++y) for (int k = -uOne; k <= uOne; ++k) {
    vec3 g = vec3(k, y, z);
    vec3 c = mod(i + g, per);
    vec3 r = g + vec3(ch(c), ch(c + vec3(31.7, 11.3, 5.9)), ch(c + vec3(7.1, 53.9, 23.3))) - f;
    dm = min(dm, dot(r, r));
  }
  return 1.0 - sqrt(dm);
}
void main() {
  vec3  p  = vec3(vUV, uSlice);
  float sm = (0.5 * cnP(p * 4.0, 4.0) + 0.25 * cnP(p * 8.0, 8.0) + 0.125 * cnP(p * 16.0, 16.0) + 0.0625 * cnP(p * 32.0, 32.0)) / 0.9375;
  // the heads, at five sizes
  float h[5];
  float fr = 4.0;
  for (int o = 0; o < 4 + uOne; ++o) {
    float q = (o == 0) ? 4.0 : (o == 1) ? 8.0 : (o == 2) ? 16.0 : (o == 3) ? 6.0 : 12.0;
    h[o] = headsP(p * q, q);
  }
  float h24 = headsP(p * 24.0, 24.0);
  float h4  = 0.625 * h[0] + 0.25 * h[1] + 0.125 * h[2];
  // r: the body of a cloud, smooth lumps carrying heads. g, b, a: heads alone, finer each time.
  FragColor = vec4(0.45 * sm + 0.55 * h4, 0.625 * h[3] + 0.25 * h[4] + 0.125 * h24, 0.7 * h[4] + 0.3 * h24, h24);
}
