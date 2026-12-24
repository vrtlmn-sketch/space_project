#version 460 core
// Rock and vapour thrown out by an impact (impact.cpp). Each piece is on its own
// Kepler orbit round the planet's middle, so where it is is worked out from the
// time alone: lengths in planet radii, time in seconds from contact.
layout(location = 0) in vec4 aP;   // periapsis direction, semi-major axis
layout(location = 1) in vec4 aQ;   // the direction 90 degrees on, semi-minor axis
layout(location = 2) in vec4 aK;   // eccentricity, mean motion, mean anomaly at launch, launch time
layout(location = 3) in vec4 aL;   // landing time, heat at launch (K), size (planet radii), 1 = vapour

uniform mat4  uProj;
uniform mat3  uViewRot;
uniform vec3  uCentre;     // the planet's middle, camera-relative (AU)
uniform float uRad;        // AU a planet radius
uniform float uAge;        // seconds since contact
uniform float uPxPerRad;   // pixels a radian of view
uniform float uTForm;      // seconds the crater takes to open
uniform float uMu;         // GM / R^3, per s^2
uniform float uRadM;       // metres a planet radius
uniform float uAtm;        // how high the air reaches, in planet radii (0 = none)
uniform float uHotGain;
uniform float uHotSqueeze;   // Hot Matter Range (collision_light.glsl)
uniform vec3  uAlbedo;
uniform vec3  uSite;       // where it struck (unit, the frame the orbits are in)
uniform int   uLightCount;
uniform vec3  uLightPositions[8];
uniform vec3  uLightColors[8];

out vec3  vLit;
out vec3  vEmit;
out float vA;
out vec3  vSun;    // toward the strongest light, in view axes (z toward the camera)
out float vSeed;
out vec3  vRel;    // the planet's middle from the puff's, in view axes, in puff radii
out float vRr;     // the planet's radius in puff radii
out vec3  vCV;     // the puff's middle, view axes (AU)
out float vSw;     // its drawn radius (AU)
out float vPx;     // and in pixels
out float vHeat;   // 0 cool .. 1 white hot: how much of it shows fire through the folds
out float vEvo;    // how far its billows have turned over

void none() { gl_Position = vec4(2.0, 2.0, 2.0, 1.0); gl_PointSize = 0.0; vLit = vEmit = vSun = vRel = vCV = vec3(0.0); vA = vSeed = vRr = vSw = vPx = vHeat = vEvo = 0.0; }

float hs(float L) { return L > 1.0 ? pow(L, 1.0 - uHotSqueeze) : L; }
vec3 glowOf(float T) {
  if (T < 650.0) return vec3(0.0);
  float t = clamp(min(T * mix(0.47, 0.60, smoothstep(4200.0, 6200.0, T)), 3200.0), 1000.0, 6600.0) / 100.0;
  vec3 c = vec3(1.0, clamp(0.39008 * log(t) - 0.63184, 0.0, 1.0), t <= 19.0 ? 0.0 : clamp(0.54321 * log(t - 10.0) - 1.19625, 0.0, 1.0));
  c.g *= mix(0.34, 1.0, smoothstep(2800.0, 5900.0, T));
  return c / max(dot(c, vec3(0.2126, 0.7152, 0.0722)), 1e-3) * hs(min(4.8e6 * exp(-25924.0 / T), 2.0e4)) * uHotGain;
}

void main() {
  vec3 r, qc, alb;
  float s, a, T, qs, evo, seed;
  {
    float t = uAge - aK.w, life = aL.x - aK.w;
    if (t < 0.0 || uAge > aL.x) { none(); return; }
    float e = aK.x, M = aK.z + aK.y * t;
    float E = M + e * sin(M);
    for (int i = 0; i < 8; ++i) E -= (E - e * sin(E) - M) / (1.0 - e * cos(E));
    r = aP.w * (cos(E) - e) * aP.xyz + aQ.w * sin(E) * aQ.xyz;
    float rl = length(r);
    bool vap = aL.w > 0.5;
    // Vapour spreads and thins as it rises; rock spreads a little as the curtain opens.
    float grow = vap ? min(pow(1.0 + 1.5 * t / uTForm, 0.7), 6.0) : min(sqrt(1.0 + t / uTForm), 3.0);
    s = aL.z * grow;
    a = vap ? 0.35 / (grow * grow) : 0.6;
    a *= 1.0 - smoothstep(0.92, 1.0, t / max(life, 1e-3));           // into the ground, or gone at the end
    a *= smoothstep(0.0, 0.04 * uTForm, t);                            // out of the ground
    // Its heat: it cools as it flies, and coming back down through the air at
    // kilometres a second it is heated again.
    T = 300.0 + (aL.y - 300.0) / (1.0 + t / (uTForm * (vap ? 0.3 : 0.6)));
    if (uAtm > 0.0 && rl < 1.0 + uAtm && sin(E) < 0.0) {
      float v = sqrt(max(uMu * (2.0 / rl - 1.0 / aP.w), 0.0)) * uRadM;
      T = max(T, 300.0 + 2600.0 * smoothstep(2500.0, 9000.0, v) * (1.0 - (rl - 1.0) / uAtm));
    }
    alb = vap ? mix(uAlbedo, vec3(0.30, 0.29, 0.28), 0.75) : uAlbedo;  // condensed rock vapour is dark grey
    qc = uSite; qs = length(r - uSite);
    evo = 0.03 * t / uTForm;
    seed = fract(aK.z * 7.31 + aL.y * 0.0137);
  }

  vec3 W = uCentre + r * uRad;
  vec3 V = uViewRot * W;
  if (V.z > -1e-14) { none(); return; }
  float px = s * uRad / -V.z * uPxPerRad;
  if (px < 1.5) { a *= (px / 1.5) * (px / 1.5); px = 1.5; }
  // Larger than a sprite can be drawn (next to the camera): what it covers is
  // spread thinner over the size it has, not a solid disc of the largest size,
  // and everything below is measured on the drawn size.
  float sw = s * uRad;
  if (px > 400.0) { a *= (400.0 / px) * (400.0 / px); sw *= 400.0 / px; px = 400.0; }
  gl_PointSize = 2.0 * px;
  // A sprite is flat: tested against the ground at one depth it is cut along a
  // straight line. The fragment shader gives each pixel the depth of the round
  // puff's front there, and fades out what of it is under the ground.
  float Vl = length(V);
  gl_Position = uProj * vec4(V * (1.0 - min(sw / Vl, 0.9)), 1.0);
  vRel = (uViewRot * uCentre - V) / sw;
  vRr  = uRad / sw;
  vCV = V; vSw = sw; vPx = px;
  vEmit = glowOf(T);
  vHeat = clamp((T - 900.0) / 3500.0, 0.0, 1.0);
  vEvo = evo;

  // Sunlight, unless the planet is in the way. The cloud is a body of its own:
  // what lies on its far side from the light is in its shadow, by how far
  // through it the light has to come.
  vec3 lit = vec3(0.0), sunW = vec3(0.0);
  float best = -1.0;
  vec3 q = r - qc;
  float ql = max(qs, length(q)) + s;
  for (int i = 0; i < min(uLightCount, 8); ++i) {
    vec3 L = uLightPositions[i] - W;
    float d2 = max(dot(L, L), pow(4.0 * s * uRad, 2.0));
    vec3 Ld = L * inversesqrt(max(dot(L, L), 1e-30));
    float k = dot(uLightColors[i], vec3(0.2126, 0.7152, 0.0722)) / d2;
    if (k > best) { best = k; sunW = Ld; }
    vec3 oc = W - uCentre;
    float b = dot(oc, Ld), c = dot(oc, oc) - uRad * uRad;
    if (c > 0.0 && b < 0.0 && b * b > c) continue;
    float through = smoothstep(-0.85, 0.55, dot(q, Ld) / ql);
    lit += uLightColors[i] / d2 * mix(0.08, 1.0, through);
  }
  vLit = alb * lit * 0.6;
  vSun = uViewRot * sunW;
  vSeed = seed;
  vA = a;
}
