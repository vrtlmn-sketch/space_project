// Craters left by impacts on a planet (collision.cpp, Impact; uploaded in
// RenderedObject::renderMesh). The shape is a bowl with a raised rim, a flat
// floor and a central peak once it is large, a blanket of thrown-out rock round
// it and rays further out; the floor is molten at first and glows by its heat.
uniform int  uCraterN;
uniform vec4 uCraterA[4];   // centre (world axes), angular radius so far
uniform vec4 uCraterB[4];   // depth / diameter, rim height / diameter, melt heat (K), ejecta heat (K)
uniform vec4 uCraterC[4];   // complex (0, 1), seed, Hot Matter gain, Hot Matter Range squeeze
uniform vec4 uCraterD[4];   // land the fireball burned: radius (rad), heat of its fires (K), how charred (0..1)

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
