#version 460 core
// Small pieces thrown out by an impact (impact.cpp, kFrag): sparks of melt and
// clods of rock, each on its own Kepler orbit like the puffs (impactVert.glsl),
// drawn as a strip along its own curved path behind it. A spark's tail is the
// glow it leaves as it cools; a clod of rock leaves dust that spreads behind
// it, so together they read as jets of dust thrown out of the crater.
// One instance a piece, a strip of kN segments.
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
uniform float uBlur;       // seconds of its path a spark's tail shows (a clod's dust: three times as long)
uniform vec2  uRes;
uniform float uPxPerRad;   // pixels a unit of view-space length at unit distance
uniform float uDust;       // how wide a clod's dust has spread after uBlur seconds (m)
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
out float vDust;   // 1 for a clod's dust

void none() { gl_Position = vec4(2.0, 2.0, 2.0, 1.0); vEmit = vLit = vec3(0.0); vA = 0.0; vUV = vec2(0.0); vDust = 0.0; }
const int kN = 10;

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
  bool clod = aL.y <= 400.0;
  float blur = clod ? 3.0 * uBlur : uBlur;
  int id = gl_VertexID, k = id / 2;
  float f = float(k) / float(kN), side = (id & 1) == 0 ? -1.0 : 1.0;
  float back = blur * (1.0 - f);                            // how long ago it was at this point of the strip
  float tk = max(t - back, 0.0), tn = max(t - max(back - blur / float(kN), 0.0), 0.0), tp = max(t - back - blur / float(kN), 0.0);
  vec3 r1 = at(t), rk = at(tk);
  vec3 W1 = uCentre + r1 * uRad;
  vec3 V1 = uViewRot * W1, Vk = uViewRot * (uCentre + rk * uRad), V0 = uViewRot * (uCentre + at(max(t - blur, 0.0)) * uRad);
  if (V1.z > -1e-14 || V0.z > -1e-14 || Vk.z > -1e-14) { none(); return; }
  vec4 ck = uProj * vec4(Vk, 1.0);
  vec4 cn = uProj * vec4(uViewRot * (uCentre + at(tn) * uRad), 1.0), cp = uProj * vec4(uViewRot * (uCentre + at(tp) * uRad), 1.0);
  vec2 sk = ck.xy / ck.w * 0.5 * uRes;
  vec2 d = cn.xy / cn.w * 0.5 * uRes - cp.xy / cp.w * 0.5 * uRes;
  float seg = length(d);
  vec2 dir = seg > 1e-4 ? d / seg : vec2(1.0, 0.0), perp = vec2(-dir.y, dir.x);
  vec4 c1 = uProj * vec4(V1, 1.0), c0 = uProj * vec4(V0, 1.0);
  float len = length(c1.xy / c1.w - c0.xy / c0.w) * 0.5 * uRes.y;
  // Half width, pixels: a piece is far under a pixel, its trail is what shows.
  // A clod's dust spreads behind it, wider the longer ago it passed.
  float w = 0.6, dpx = 0.0;
  if (clod) {
    float spread = uDust * sqrt(back / max(uBlur, 1e-3));
    dpx = min(spread / uRadM * uRad / -Vk.z * uPxPerRad, 40.0);
    w = max(w, dpx);
  }
  vec2 s = sk + perp * side * w + (k == kN ? dir * 0.6 : k == 0 ? -dir * 0.6 : vec2(0.0));
  gl_Position = vec4(s / (0.5 * uRes) * ck.w, ck.z, ck.w);
  vUV = vec2(f, side);
  vDust = clod ? 1.0 : 0.0;

  float a = 1.0 - smoothstep(0.92, 1.0, t / max(life, 1e-3));
  // A spark's tail is where it was: as hot as it was then.
  float T = 300.0 + (aL.y - 300.0) / (1.0 + tk / (0.4 * uTForm));
  // Coming back down through the air at kilometres a second it glows again: a meteor.
  float rl = length(rk);
  vec3 rkn = at(tn);
  if (uAtm > 0.0 && rl < 1.0 + uAtm && dot(rk, rkn - rk) < 0.0) {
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
  // A path shorter than a pixel is a dot: its light spread over what it covers.
  float cov = min(1.0, (len + 1.2) / 2.2);
  vEmit *= a * cov;
  // Dust thins as it spreads: as much of it over the width it has grown to.
  vA = a * cov * (clod ? 0.8 * min(1.0, 1.5 / (1.0 + dpx)) : 0.35);
}
