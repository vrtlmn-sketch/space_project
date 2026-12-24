#version 460 core
// Small pieces thrown out by an impact (impact.cpp, kFrag): sparks of melt and
// clods of rock, each on its own Kepler orbit like the puffs (impactVert.glsl),
// drawn as a thin streak from where it was a moment ago to where it is now.
// One instance a piece, four corners.
layout(location = 0) in vec4 aP;   // periapsis direction, semi-major axis
layout(location = 1) in vec4 aQ;   // the direction 90 degrees on, semi-minor axis
layout(location = 2) in vec4 aK;   // eccentricity, mean motion, mean anomaly at launch, launch time
layout(location = 3) in vec4 aL;   // landing time, heat at launch (K), size, kind

uniform mat4  uProj;
uniform mat3  uViewRot;
uniform vec3  uCentre;
uniform float uRad;
uniform float uAge;
uniform float uTForm;
uniform float uMu, uRadM, uAtm;   // GM / R^3; metres a planet radius; how high the air reaches (planet radii)
uniform float uBlur;       // seconds of its path a streak shows
uniform vec2  uRes;
uniform float uHotGain;
uniform float uHotSqueeze;
uniform vec3  uAlbedo;
uniform int   uLightCount;
uniform vec3  uLightPositions[8];
uniform vec3  uLightColors[8];

out vec3  vEmit;
out vec3  vLit;
out float vA;
out vec2  vUV;     // along (0 tail .. 1 head), across (-1 .. 1)

void none() { gl_Position = vec4(2.0, 2.0, 2.0, 1.0); vEmit = vLit = vec3(0.0); vA = 0.0; vUV = vec2(0.0); }

float hs(float L) { return L > 1.0 ? pow(L, 1.0 - uHotSqueeze) : L; }
vec3 glowOf(float T) {
  if (T < 650.0) return vec3(0.0);
  float t = clamp(min(T * mix(0.47, 0.60, smoothstep(4200.0, 6200.0, T)), 3200.0), 1000.0, 6600.0) / 100.0;
  vec3 c = vec3(1.0, clamp(0.39008 * log(t) - 0.63184, 0.0, 1.0), t <= 19.0 ? 0.0 : clamp(0.54321 * log(t - 10.0) - 1.19625, 0.0, 1.0));
  c.g *= mix(0.34, 1.0, smoothstep(2800.0, 5900.0, T));
  return c / max(dot(c, vec3(0.2126, 0.7152, 0.0722)), 1e-3) * hs(min(4.8e6 * exp(-25924.0 / T), 2.0e4)) * uHotGain;
}

vec3 at(float t) {
  float e = aK.x, M = aK.z + aK.y * t;
  float E = M + e * sin(M);
  for (int i = 0; i < 8; ++i) E -= (E - e * sin(E) - M) / (1.0 - e * cos(E));
  return aP.w * (cos(E) - e) * aP.xyz + aQ.w * sin(E) * aQ.xyz;
}

void main() {
  float t = uAge - aK.w, life = aL.x - aK.w;
  if (t < 0.0 || uAge > aL.x) { none(); return; }
  vec3 r1 = at(t), r0 = at(max(t - uBlur, 0.0));
  vec3 W1 = uCentre + r1 * uRad;
  vec3 V1 = uViewRot * W1, V0 = uViewRot * (uCentre + r0 * uRad);
  if (V1.z > -1e-14 || V0.z > -1e-14) { none(); return; }
  vec4 c1 = uProj * vec4(V1, 1.0), c0 = uProj * vec4(V0, 1.0);
  vec2 s1 = c1.xy / c1.w * 0.5 * uRes, s0 = c0.xy / c0.w * 0.5 * uRes;   // pixels from the middle
  vec2 d = s1 - s0;
  float len = length(d);
  vec2 dir = len > 1e-3 ? d / len : vec2(1.0, 0.0), perp = vec2(-dir.y, dir.x);
  const float w = 0.6;                                      // half width, pixels: a piece is far under a pixel, its trail is what shows
  int id = gl_VertexID;
  bool head = id >= 2;
  float side = (id & 1) == 0 ? -1.0 : 1.0;
  vec2 s = (head ? s1 + dir * w : s0 - dir * w) + perp * side * w;
  vec4 cc = head ? c1 : c0;
  gl_Position = vec4(s / (0.5 * uRes) * cc.w, cc.z, cc.w);
  vUV = vec2(head ? 1.0 : 0.0, side);

  float a = 1.0 - smoothstep(0.92, 1.0, t / max(life, 1e-3));
  float T = 300.0 + (aL.y - 300.0) / (1.0 + t / (0.4 * uTForm));
  // Coming back down through the air at kilometres a second it glows again: a meteor.
  float rl = length(r1);
  if (uAtm > 0.0 && rl < 1.0 + uAtm && dot(r1, r1 - r0) < 0.0) {
    float v = sqrt(max(uMu * (2.0 / rl - 1.0 / aP.w), 0.0)) * uRadM;
    T = max(T, 300.0 + 2600.0 * smoothstep(2500.0, 9000.0, v) * (1.0 - (rl - 1.0) / uAtm));
  }
  vEmit = glowOf(T);
  vec3 lit = vec3(0.0);
  for (int i = 0; i < min(uLightCount, 8); ++i) {
    vec3 L = uLightPositions[i] - W1;
    vec3 Ld = L * inversesqrt(max(dot(L, L), 1e-30));
    vec3 oc = W1 - uCentre;
    float b = dot(oc, Ld), c = dot(oc, oc) - uRad * uRad;
    if (c > 0.0 && b < 0.0 && b * b > c) continue;
    lit += uLightColors[i] / max(dot(L, L), 1e-30);
  }
  vLit = uAlbedo * 0.5 * lit;
  // A streak shorter than a pixel is a dot: its light spread over what it covers.
  float cov = min(1.0, (len + 2.0 * w) / (2.0 * w + 1.0));
  vEmit *= a * cov;
  vA = a * cov * (aL.y > 400.0 ? 0.35 : 0.8);
}
