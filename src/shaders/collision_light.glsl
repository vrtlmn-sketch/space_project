// How a planet coming apart is lit: shared by its surface and the dust round it.
uniform mat3  uViewRot;
uniform int   uLightCount;
uniform vec3  uLightDir[8];
uniform vec3  uLightCol[8];
uniform int   uRealistic;

vec3 blackbody(float T) {
  float t = clamp(T, 1000.0, 6600.0) / 100.0;
  return vec3(1.0, clamp(0.39008 * log(t) - 0.63184, 0.0, 1.0), t <= 19.0 ? 0.0 : clamp(0.54321 * log(t - 10.0) - 1.19625, 0.0, 1.0));
}
vec3 glow(float T) {                                  // red, then orange, then yellow, then white
  float b = smoothstep(1100.0, 5200.0, T);
  vec3  c = blackbody(min(T * mix(0.47, 0.60, smoothstep(4200.0, 6200.0, T)), 3200.0));
  c.g *= mix(0.34, 1.0, smoothstep(2800.0, 5900.0, T));
  return c * (0.40 * b * b + 0.45 * smoothstep(5200.0, 9000.0, T) + 2.6 * smoothstep(5600.0, 7800.0, T));
}
