// Craters left by impacts on a planet (collision.cpp, Impact; uploaded in
// RenderedObject::renderMesh). The shape is a bowl with a raised rim, a flat
// floor and a central peak once it is large, a blanket of thrown-out rock round
// it and rays further out; the floor is molten at first and glows by its heat.
uniform int  uCraterN;
uniform vec4 uCraterA[4];   // centre (world axes), angular radius so far
uniform vec4 uCraterB[4];   // depth / diameter, rim height / diameter, melt heat (K), ejecta heat (K)
uniform vec4 uCraterC[4];   // complex (0, 1), seed, Hot Matter gain, Hot Matter Range squeeze
uniform vec4 uCraterD[4];   // land the fireball burned: radius (rad), heat of its fires (K), how charred (0..1)
// What a large one does to the whole planet (impact_global.glsl), zero for a small one:
uniform vec4 uCraterE[4];   // time since (sqrt(R/g) units), how hard the blow (collision_shock.glsl), shock speed (radii a unit), sea wave speed (rad a unit)
uniform vec4 uCraterF[4];   // the site in the planet's picture (u, v), boiled-off sea: radius (rad), how white (0..1)
uniform vec4 uCraterG[4];   // rain of thrown-out rock: J/m^2 scale, the crater's angle it is counted from, melt sheet (rad), circular speed (m/s)
uniform vec4 uCraterH[4];   // sea wave: its height (m) x angle (rad); fires the rain lit: how long they burn (time units)

#include "impact_global.glsl"

float crHash(vec3 p) { p = fract(p * 0.3183099 + 0.1); p *= 17.0; return fract(p.x * p.y * p.z * (p.x + p.y + p.z)); }
float crNoise(vec3 p) {
  vec3 i = floor(p), f = fract(p); f = f * f * (3.0 - 2.0 * f);
  return mix(mix(mix(crHash(i), crHash(i + vec3(1,0,0)), f.x), mix(crHash(i + vec3(0,1,0)), crHash(i + vec3(1,1,0)), f.x), f.y),
             mix(mix(crHash(i + vec3(0,0,1)), crHash(i + vec3(1,0,1)), f.x), mix(crHash(i + vec3(0,1,1)), crHash(i + vec3(1,1,1)), f.x), f.y), f.z);
}
// Height across the crater in diameters, s = distance from the middle in crater radii.
float crHeight(float s, vec4 B, float cx) {
  float d = B.x, rim = B.y;
  float h = s < 1.0 ? rim - (d + rim) * (1.0 - s * s) : rim * pow(s, -3.0);
  if (cx > 0.5 && s < 1.0) h = max(h, -0.65 * d) + 0.45 * d * exp(-s * s / 0.012);   // flat floor, central peak
  return h;
}
// Black-body light against sunlit white ground (= 1), as for hot rock in a collision.
float L0(float T) { return min(4.8e6 * exp(-25924.0 / T), 2.0e4); }
vec3 crGlow(float T, float gain, float squeeze) {
  if (T < 650.0) return vec3(0.0);
  float t = clamp(min(T * mix(0.47, 0.60, smoothstep(4200.0, 6200.0, T)), 3200.0), 1000.0, 6600.0) / 100.0;
  vec3 c = vec3(1.0, clamp(0.39008 * log(t) - 0.63184, 0.0, 1.0), t <= 19.0 ? 0.0 : clamp(0.54321 * log(t - 10.0) - 1.19625, 0.0, 1.0));
  c.g *= mix(0.34, 1.0, smoothstep(2800.0, 5900.0, T));
  return c / max(dot(c, vec3(0.2126, 0.7152, 0.0722)), 1e-3) * (L0(T) > 1.0 ? pow(L0(T), 1.0 - squeeze) : L0(T)) * gain;
}
// dir: where on the planet (unit, world axes). Changes the ground's colour and
// slope, and gives the light it sends out.
vec3 craterApply(vec3 dir, inout vec3 base, inout vec3 N) {
  vec3 emit = vec3(0.0);
  for (int i = 0; i < uCraterN && i < 4; ++i) {
    vec3 c = uCraterA[i].xyz; float a = uCraterA[i].w;
    vec4 B = uCraterB[i], C = uCraterC[i], D = uCraterD[i];
    float cp = dot(dir, c), ang = acos(clamp(cp, -1.0, 1.0));
    // Burned land: charred in patches (what grew there burned, bare rock and
    // sea did not), with fires in it, thinning out toward the edge. The sea is
    // told by its colour.
    if (D.x > 0.0 && ang < D.x * 1.15) {
      float u = ang / D.x;
      vec3 qs = dir * (60.0 / D.x) + C.y;
      float m = crNoise(qs) * 0.6 + crNoise(qs * 3.7) * 0.4;
      float land = 1.0 - smoothstep(0.02, 0.10, base.b - max(base.r, base.g));
      float burn = land * D.z * smoothstep(1.15, 0.7 + 0.25 * m, u) * smoothstep(0.25, 0.55, m + 0.35 * (1.0 - u));
      base = mix(base, vec3(0.035, 0.03, 0.027) * (0.7 + 0.6 * m), 0.85 * burn);
      float fire = smoothstep(0.62, 0.8, crNoise(qs * 9.0 + 3.1)) * burn;
      emit += crGlow(D.y * (0.85 + 0.25 * m), C.z, C.w) * fire;
    }
    vec4 E = uCraterE[i];
    if (E.y > 0.0 && E.x > 0.0) {
      vec4 F = uCraterF[i], G = uCraterG[i], H = uCraterH[i];
      float since = E.x;
      float sea = smoothstep(0.02, 0.10, base.b - max(base.r, base.g)), land = 1.0 - sea;
      vec3 qn = dir * 9.0 + C.y;
      float n = crNoise(qn) * 0.5 + crNoise(qn * 2.33 + 5.0) * 0.3 + crNoise(qn * 5.9 + 9.0) * 0.2;
      // The shock through the planet, as a planet collision has it: from the
      // site by the straight distance, weakening as it spreads. Waves meet again
      // at the far side and are strong there for a moment.
      float Dch = 2.0 * sin(0.5 * ang), psi = 3.14159265 - ang;
      vec3 sk = vec3(since - Dch / E.z, igShock(E.y, Dch) * (1.0 + 20.0 * exp(-psi * psi / 0.01)), since * E.z - Dch);
      sk.y = min(sk.y, 1.0);
      if (sk.x > 0.0) {
        float hurt = smoothstep(0.10, 0.62, sk.y) * smoothstep(0.0, 0.10, sk.x);
        vec3 rubble = vec3(0.235, 0.175, 0.140) * (1.15 - 0.55 * n);
        base = mix(base, rubble, hurt * (1.0 - sea * exp(-1.6 * hurt * sk.x)) * smoothstep(0.0, 0.5, n + 0.25 * hurt));
        // Dust over the land and spray over the sea just behind the front; a
        // weaker shaking still throws dust up off dry land.
        float veil = exp(-sk.x * 2.2) * smoothstep(0.0, 0.05, sk.x) * smoothstep(0.10, 0.60, sk.y) * smoothstep(0.10, 0.75, n + 0.45 * exp(-sk.x * 6.0));
        float shake = exp(-sk.x * 3.0) * smoothstep(0.0, 0.03, sk.x) * smoothstep(0.004, 0.04, sk.y) * smoothstep(0.2, 0.7, n) * land;
        base = mix(base, mix(vec3(0.50, 0.42, 0.34), vec3(0.78, 0.80, 0.82), sea), max(0.8 * veil, 0.4 * shake));
        float near = smoothstep(0.62, 1.0, sk.y) * exp(-sk.x / 8.0);
        if (near > 0.0) emit += crGlow(900.0 + 2600.0 * smoothstep(0.35, 0.75, n), C.z, C.w) * near;
        // The front lifts the ground as a wall, lit on one side.
        float x = sk.z / 0.13, xe = (sk.z - 0.02) / 0.13;
        float lift = x > 0.0 ? sk.y * x * exp(1.0 - x) : 0.0, lifte = xe > 0.0 ? sk.y * xe * exp(1.0 - xe) : 0.0;
        vec3 t = dir * cp - c; t /= max(length(t), 1e-9);
        N = normalize(N - t * (lifte - lift) / 0.02 * 0.10);
      }
      // The sea: a wave runs out at the speed of deep water, from a sea site
      // only, as high as the crater was deep and falling off with distance.
      // Breaking, it is a band of white water; behind it the sea is churned.
      float siteSea = uHasTexture != 0 ? smoothstep(0.02, 0.10, dot(textureLod(uTexture, F.xy, 5.0).rgb, vec3(-0.5, -0.5, 1.0))) : 0.0;
      if (sea * siteSea > 0.0 && H.x > 0.0) {
        float hw = H.x / max(ang, a), ringA = E.w * since;
        float x = (ang - ringA) / max(1.5 * a, 0.003);
        float crest = exp(-x * x) * smoothstep(5.0, 150.0, hw) * smoothstep(0.3, 0.8, n + 0.3);
        float churn = step(ang, ringA) * smoothstep(5.0, 400.0, hw) * exp(-(ringA - ang) / max(6.0 * a, 0.02));
        base = mix(base, vec3(0.62, 0.66, 0.70), sea * siteSea * max(0.75 * crest, 0.25 * churn));
      }
      // Sea boiled off near the site: steam over it, white, thinning at its edge.
      if (F.z > 0.0 && ang < F.z * 1.3) {
        float steam = smoothstep(1.3, 0.75, ang / F.z + 0.35 * (n - 0.5)) * F.w;
        base = mix(base, vec3(0.80, 0.81, 0.83) * (0.9 + 0.2 * n), sea * steam);
      }
      // A melt sheet larger than the crater: molten in patches out to where it
      // reaches, under a crust that breaks up.
      if (G.z > a) {
        float m = crNoise(dir * (6.0 / G.z) + C.y) * 0.6 + crNoise(dir * (17.0 / G.z) + C.y) * 0.4;
        float molten = smoothstep(1.0, 0.7, ang / G.z + 0.25 * (m - 0.5)) * smoothstep(0.35, 0.6, m + 0.2 * (1.0 - ang / G.z));
        base = mix(base, vec3(0.06, 0.05, 0.045), smoothstep(1.05, 0.8, ang / G.z));
        emit += crGlow(B.z * (0.75 + 0.35 * m), C.z, C.w) * molten;
      }
      // Where the rain of hot rock comes down thick enough, what grows burns.
      if (G.x > 0.0 && ang > a) {
        float Q = G.x * igRainDens(ang, G.y) * igRainDone(ang, since) * igRainHot(ang, G.w);
        float lit = land * smoothstep(1.5e7, 6e7, Q) * smoothstep(0.25, 0.55, n);
        if (lit > 0.0) {
          float la = since - igTArr(ang);
          base = mix(base, vec3(0.035, 0.03, 0.027) * (0.7 + 0.6 * n), 0.8 * lit * smoothstep(0.0, 0.5, la));
          float fire = smoothstep(0.62, 0.8, crNoise(dir * 140.0 + 3.1)) * lit * exp(-max(la, 0.0) / max(H.y, 1.0));
          emit += crGlow(1150.0 * (0.85 + 0.25 * n), C.z, C.w) * fire;
        }
      }
    }
    if (a <= 0.0) continue;
    float s = ang / a;
    if (s > 8.0) continue;
    vec3 t = dir * cp - c; t = t / max(length(t), 1e-9);              // along the ground, away from the middle
    // Slope: rise over run, the run being a crater radius per unit of s, a diameter per unit of height.
    float slope = (crHeight(s + 0.03, B, C.x) - crHeight(max(s - 0.03, 0.0), B, C.x)) / (s > 0.03 ? 0.06 : s + 0.03) * 2.0;
    N = normalize(N - t * slope);
    vec3 q = dir * (5.0 / a) + C.y;
    float n = crNoise(q), n2 = crNoise(q * 3.1);
    // Floor: melt and broken rock. Rim and blanket: fresh rock thrown out. Rays further.
    float fl = 1.0 - smoothstep(0.82, 1.0, s);
    float bl = smoothstep(0.85, 1.0, s) * (1.0 - smoothstep(1.0, 2.6 + 0.8 * n, s));
    vec3  e1 = normalize(cross(c, abs(c.y) < 0.9 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0))), e2 = cross(c, e1);
    float az = atan(dot(dir, e2), dot(dir, e1));
    float ray = smoothstep(0.62, 0.92, crNoise(vec3(cos(az) * 7.0, sin(az) * 7.0, C.y))) * step(1.0, s) * (1.0 - smoothstep(1.4, 7.0, s));
    base = mix(base, vec3(0.10, 0.095, 0.088) * (0.8 + 0.4 * n2), 0.88 * fl);
    base = mix(base, vec3(0.33, 0.31, 0.28) * (0.75 + 0.5 * n2), 0.78 * bl);
    base = mix(base, vec3(0.46, 0.44, 0.41), 0.4 * ray);
    // Heat: the melt sheet in cracks and pools, the blanket near the rim.
    emit += crGlow(B.z * (0.72 + 0.4 * n * n2), C.z, C.w) * fl;
    emit += crGlow(B.w * (1.0 - 0.6 * smoothstep(1.0, 2.2, s)) * (0.8 + 0.3 * n2), C.z, C.w) * bl;
  }
  return emit;
}
