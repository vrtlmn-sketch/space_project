#version 460 core
// The curtain of rock thrown out of a crater (impact.cpp, throwOut), drawn as
// ONE sheet. It is sampled on a grid: ring i by where in the crater it left
// from, azimuth j round it. Every grid point is on its own Kepler orbit round
// the planet's middle (lengths in planet radii, time in seconds from contact),
// so where it is comes from the time alone. A point still in the ground sits
// where it will leave from, and one that has come down sits where it landed;
// neither is drawn. The sheet's optical depth goes as the area a patch of it
// started with over the area it covers now: drawn out, it thins and tears.
struct Ej { vec4 P; vec4 Q; vec4 K; vec4 L; };   // as the puffs had them: orbit, launch and landing times, heat
layout(std430, binding = 23) readonly buffer Curtain { Ej g[]; };

uniform int   uNX, uNP;      // rings, azimuths (the grid has one more column, the first again)
uniform mat4  uProj;
uniform mat3  uViewRot;
uniform vec3  uCentre;       // the planet's middle, camera-relative (AU)
uniform float uRad;          // AU a planet radius
uniform float uAge, uTForm, uMu, uRadM, uAtm, uHotGain, uHotSqueeze, uTau0;
uniform int   uLightCount;
uniform vec3  uLightPositions[8];
uniform vec3  uLightColors[8];

out vec3  vN;      // the sheet's normal, view axes
out vec3  vV;      // where, view axes
out float vTau;    // its optical depth straight through
out vec3  vEmit;
out vec3  vSunC;   // the strongest light here, unless the planet is in the way
out vec3  vSunD;   // toward it, view axes
out vec2  vUV;     // across, round
out float vA;
out vec3  vFrom;   // where on the ground it left from (world axes at contact)

float hs(float L) { return L > 1.0 ? pow(L, 1.0 - uHotSqueeze) : L; }
vec3 glowOf(float T) {
  if (T < 650.0) return vec3(0.0);
  float t = clamp(min(T * mix(0.47, 0.60, smoothstep(4200.0, 6200.0, T)), 3200.0), 1000.0, 6600.0) / 100.0;
  vec3 c = vec3(1.0, clamp(0.39008 * log(t) - 0.63184, 0.0, 1.0), t <= 19.0 ? 0.0 : clamp(0.54321 * log(t - 10.0) - 1.19625, 0.0, 1.0));
  c.g *= mix(0.34, 1.0, smoothstep(2800.0, 5900.0, T));
  return c / max(dot(c, vec3(0.2126, 0.7152, 0.0722)), 1e-3) * hs(min(4.8e6 * exp(-25924.0 / T), 2.0e4)) * uHotGain;
}

// Where grid point k is at age t; st: 1 in flight, 0 in the ground either side.
vec3 at(int k, float t, out float st, out float tt) {
  Ej e = g[k];
  float tl = e.K.w, tland = e.L.x;
  st = smoothstep(tl - 0.03 * uTForm, tl, t) * (1.0 - smoothstep(tland - 0.06 * max(tland - tl, 1e-3), tland, t));
  if (tland <= tl) st = 0.0;
  tt = clamp(t, tl, tland) - tl;
  float ecc = e.K.x, M = e.K.z + e.K.y * tt;
  float E = M + ecc * sin(M);
  for (int i = 0; i < 8; ++i) E -= (E - ecc * sin(E) - M) / (1.0 - ecc * cos(E));
  return e.P.w * (cos(E) - ecc) * e.P.xyz + e.Q.w * sin(E) * e.Q.xyz;
}

void main() {
  int cols = uNP + 1;
  int i = gl_VertexID / cols, j = gl_VertexID - i * cols;
  int jj = j % uNP;
  int iN = i < uNX - 1 ? i + 1 : i - 1;  float si = i < uNX - 1 ? 1.0 : -1.0;
  int jN = (jj + 1) % uNP;
  int k = i * uNP + jj;
  float st, tt, s1, s2, d;
  vec3 r  = at(k, uAge, st, tt);
  vec3 rI = at(iN * uNP + jj, uAge, s1, d);
  vec3 rJ = at(i * uNP + jN, uAge, s2, d);
  vec3 c  = cross((rI - r) * si, rJ - r);
  // the same patch as it left the ground
  float tl0 = g[k].K.w;
  vec3 q  = at(k, tl0, s1, d), qI = at(iN * uNP + jj, g[iN * uNP + jj].K.w, s1, d), qJ = at(i * uNP + jN, g[i * uNP + jN].K.w, s1, d);
  float A0 = length(cross(qI - q, qJ - q)), A = length(c);
  vFrom = q;
  vTau = uTau0 * min(A0 / max(A, 1e-12), 1.0);
  vec3 W = uCentre + r * uRad;
  vec3 V = uViewRot * W;
  gl_Position = uProj * vec4(V, 1.0);
  vV = V;
  vN = uViewRot * (A > 0.0 ? c / A : normalize(r));
  vUV = vec2(float(i) / float(uNX - 1), float(j) / float(uNP));
  vA = st;

  // Heat: it cools as it flies, and coming back down through the air at
  // kilometres a second it is heated again.
  float T = 300.0 + (g[k].L.y - 300.0) / (1.0 + tt / (0.6 * uTForm));
  float rl = length(r);
  Ej e = g[k];
  if (uAtm > 0.0 && rl < 1.0 + uAtm && dot(r, r - at(k, uAge - 0.01 * uTForm, s1, d)) < 0.0) {
    float v = sqrt(max(uMu * (2.0 / rl - 1.0 / e.P.w), 0.0)) * uRadM;
    T = max(T, 300.0 + 2600.0 * smoothstep(2500.0, 9000.0, v) * (1.0 - (rl - 1.0) / uAtm));
  }
  vEmit = glowOf(T);

  vec3 sunW = vec3(0.0, 1.0, 0.0), sun = vec3(0.0);
  float best = -1.0;
  for (int n = 0; n < min(uLightCount, 8); ++n) {
    vec3 L = uLightPositions[n] - W;
    float d2 = max(dot(L, L), 1e-30);
    vec3 Ld = L * inversesqrt(d2);
    float kk = dot(uLightColors[n], vec3(0.2126, 0.7152, 0.0722)) / d2;
    if (kk <= best) continue;
    best = kk; sunW = Ld;
    vec3 oc = W - uCentre;
    float b = dot(oc, Ld), cc = dot(oc, oc) - uRad * uRad;
    sun = (cc > 0.0 && b < 0.0 && b * b > cc) ? vec3(0.0) : uLightColors[n] / d2;
  }
  vSunC = sun;
  vSunD = uViewRot * sunW;
}
