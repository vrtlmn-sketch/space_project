// How a planet coming apart is lit: shared by its surface and the dust round it.
uniform mat3  uViewRot;
uniform int   uLightCount;
uniform vec3  uLightDir[8];
uniform vec3  uLightCol[8];
uniform int   uRealistic;
uniform float uHotGain;      // Hot Matter, from its true brightness (1)
uniform vec3  uGlowAt[9];     // the hot matter's light as lamps, view space
uniform vec3  uGlowCol[9];    // each one's light at a distance of 1, against the Sun at 1 AU
uniform float uGlowS2[9];     // how far each one spreads, squared
// Lit by the glowing matter: each lamp as wide as its patch of it, so ground
// beside a burning edge takes nearly the edge's own light and it falls off fast.
vec3 glowOn(vec3 P, vec3 N) {
  vec3 s = vec3(0.0);
  for (int i = 0; i < 9; ++i) {
    vec3 L = uGlowAt[i] - P; float d2 = dot(L, L);
    float c = dot(N, L) * inversesqrt(d2 + 1e-9);
    float wrap = uGlowS2[i] / (d2 + uGlowS2[i]);
    s += uGlowCol[i] * mix(max(c, 0.0), 0.5 + 0.5 * c, wrap) / (d2 + uGlowS2[i]);
  }
  return s;
}
// The same light on haze, which has no side: from every direction alike.
vec3 glowAll(vec3 P) {
  vec3 s = vec3(0.0);
  for (int i = 0; i < 9; ++i) { vec3 L = uGlowAt[i] - P; s += uGlowCol[i] / (dot(L, L) + uGlowS2[i]); }
  return s;
}

vec3 blackbody(float T) {
  float t = clamp(T, 1000.0, 6600.0) / 100.0;
  return vec3(1.0, clamp(0.39008 * log(t) - 0.63184, 0.0, 1.0), t <= 19.0 ? 0.0 : clamp(0.54321 * log(t - 10.0) - 1.19625, 0.0, 1.0));
}
// Molten rock gives off light by its heat as a black body does: its visible
// light against sunlit white ground (= 1) is 4.8e6 exp(-25924 / T). That is 11
// at 2000 K, 850 at 3000 K and 60 000 at the heat of the Sun's surface: the
// exposure is what makes it look like anything. Held under what a 16-bit float
// can add up.
uniform float uHotSqueeze;   // Hot Matter Range: 0 = true; what is over sunlit white goes to the power (1 - this)
float hotSqueeze(float L) { return L > 1.0 ? pow(L, 1.0 - uHotSqueeze) : L; }
float glowLight(float T) { return T < 650.0 ? 0.0 : hotSqueeze(min(4.8e6 * exp(-25924.0 / T), 2.0e4)); }
vec3 glow(float T) {                                  // red, then orange, then yellow, then white
  vec3  c = blackbody(min(T * mix(0.47, 0.60, smoothstep(4200.0, 6200.0, T)), 3200.0));
  c.g *= mix(0.34, 1.0, smoothstep(2800.0, 5900.0, T));
  return c / max(dot(c, vec3(0.2126, 0.7152, 0.0722)), 1e-3) * glowLight(T) * uHotGain;
}
