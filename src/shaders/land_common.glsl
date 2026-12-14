// ─── Landing site: shared noise and the planet's own height function ────────
// The first half is the SAME terrain the globe is baked from
// (surfaceBakeFrag.glsl): a landing site continues that function to finer
// scales, so the hills underfoot are the ones seen from orbit. Change the two
// together.
uniform float uSeed;
uniform vec4  uTerrain;   // continents, continent scale, mountains, mountain scale
uniform vec4  uDetail;    // roughness, relief, bands, band count
uniform vec4  uCrater;    // density, size, depth, storms
uniform vec4  uLiquid;    // enabled, sea level, depth darkening, ice

uniform vec3 uSiteSeed;   // this landing place's own offset
vec3 SP;                  // the planet's offset into the noise: the globe's own terrain
vec3 SO;                  // the landing place's: everything finer than the globe

float hash13(vec3 p) {
  p = fract(p * 0.1031);
  p += dot(p, p.zyx + 31.32);
  return fract((p.x + p.y) * p.z);
}
vec3 hash33(vec3 p) {
  p = fract(p * vec3(0.1031, 0.1030, 0.0973));
  p += dot(p, p.yxz + 33.33);
  return fract((p.xxy + p.yxx) * p.zyx);
}
float vnoise(vec3 p) {
  vec3 i = floor(p), f = fract(p);
  f = f * f * (3.0 - 2.0 * f);
  float a = hash13(i),                 b = hash13(i + vec3(1, 0, 0));
  float c = hash13(i + vec3(0, 1, 0)), d = hash13(i + vec3(1, 1, 0));
  float e = hash13(i + vec3(0, 0, 1)), g = hash13(i + vec3(1, 0, 1));
  float h = hash13(i + vec3(0, 1, 1)), k = hash13(i + vec3(1, 1, 1));
  return mix(mix(mix(a, b, f.x), mix(c, d, f.x), f.y),
             mix(mix(e, g, f.x), mix(h, k, f.x), f.y), f.z);
}
float fbm(vec3 p, int oct) {
  float s = 0.0, a = 0.5, n = 0.0;
  for (int i = 0; i < oct; ++i) { s += a * vnoise(p); n += a; p = p * 2.03 + 11.7; a *= 0.5; }
  return s / n;
}
float ridged(vec3 p, int oct) {
  float s = 0.0, a = 0.5, n = 0.0, w = 1.0;
  for (int i = 0; i < oct; ++i) {
    float r = 1.0 - abs(2.0 * vnoise(p) - 1.0);
    r *= r;
    s += a * r * w; n += a;
    w = clamp(r * 1.6, 0.0, 1.0);
    p = p * 2.07 + 5.3; a *= 0.5;
  }
  return s / n;
}
float craterLayer(vec3 d, float freq, float density, float sizeK) {
  vec3  p    = d * freq + SP * 1.9;
  vec3  base = floor(p - 0.5);
  float acc  = 0.0;
  for (int i = 0; i < 2; ++i)
  for (int j = 0; j < 2; ++j)
  for (int k = 0; k < 2; ++k) {
    vec3 c = base + vec3(i, j, k);
    if (hash13(c + 7.7) > density) continue;
    vec3  fp   = c + 0.5 + (hash33(c) - 0.5) * 0.6;
    float rad  = min(sizeK * (0.16 + 0.30 * hash13(c + 3.1)), 0.42);
    float dist = length(p - fp) / rad;
    if (dist < 1.6) {
      float bowl = (dist < 1.0) ? (dist * dist - 1.0) : 0.0;
      float rim  = 0.35 * exp(-pow((dist - 1.0) / 0.18, 2.0));
      acc += (bowl * 0.8 + rim) * rad;
    }
  }
  return acc / freq;
}
float planetCraters(vec3 d) {
  float dens = uCrater.x, sz = uCrater.y;
  if (dens <= 0.0) return 0.0;
  float c = 0.0;
  c += craterLayer(d, 2.2,  dens * 0.55, 0.9 * sz + 0.35) * 6.0;
  c += craterLayer(d, 5.0,  dens,        0.8 * sz + 0.30) * 6.0;
  c += craterLayer(d, 11.0, dens,        0.7 * sz + 0.30) * 6.0;
  c += craterLayer(d, 24.0, dens,        0.7 * sz + 0.30) * 6.0;
  return c;
}
float seaHeight() { return mix(0.5 - 0.42 * uTerrain.x, 0.5 + 0.42 * uTerrain.x, uLiquid.y); }
// `k` scales what stands on the continents (ranges, roughness): 1 = the globe's own.
float planetTerrainK(vec3 d, float k) {
  vec3  p = d * uTerrain.y + SP;
  vec3  w = vec3(fbm(p + 1.7, 3), fbm(p + 9.2, 3), fbm(p + 5.1, 3)) - 0.5;
  float c = fbm(p + w * 0.9, 5);
  float h = 0.5 + (c - 0.5) * 2.0 * uTerrain.x;
  float land = (uLiquid.x > 0.5) ? smoothstep(seaHeight() - 0.02, seaHeight() + 0.10, h) : 1.0;
  float m = ridged(d * uTerrain.w + SP * 1.3, 5);
  h += k * uTerrain.z * 0.35 * m * m * land;
  h += k * uDetail.x * 0.06 * (fbm(d * 28.0 + SP, 4) - 0.5);
  h += planetCraters(d) * uCrater.z;
  return h;
}
float planetTerrain(vec3 d) { return planetTerrainK(d, 1.0); }
void initSeed() {
  SP = vec3(fract(uSeed * 0.1031), fract(uSeed * 0.11369), fract(uSeed * 0.13787)) * 97.0 + 3.0;
  SO = SP + uSiteSeed;
}

// ─── 2D noise for everything below what the globe resolves ──────────────────
float h12(vec2 p) {
  vec3 p3 = fract(vec3(p.xyx) * 0.1031);
  p3 += dot(p3, p3.yzx + 33.33);
  return fract((p3.x + p3.y) * p3.z);
}
vec2 h22(vec2 p) {
  vec3 p3 = fract(vec3(p.xyx) * vec3(0.1031, 0.1030, 0.0973));
  p3 += dot(p3, p3.yzx + 33.33);
  return fract((p3.xx + p3.yz) * p3.zy);
}
vec2 gdir(vec2 i) { float a = 6.2831853 * h12(i); return vec2(cos(a), sin(a)); }
// Gradient noise, about -0.7..0.7.
float gnoise(vec2 p) {
  vec2 i = floor(p), f = fract(p);
  vec2 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
  float a = dot(gdir(i),               f);
  float b = dot(gdir(i + vec2(1, 0)),  f - vec2(1, 0));
  float c = dot(gdir(i + vec2(0, 1)),  f - vec2(0, 1));
  float d = dot(gdir(i + vec2(1, 1)),  f - vec2(1, 1));
  return mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
}
// The same, on a lattice that repeats every `per` cells (hashed at `o` past
// the wrap): what lets a level's detail be the same ground from any site.
float gnoiseW(vec2 p, float per, vec2 o) {
  vec2 i = floor(p), f = p - i;
  vec2 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
  vec2 i0 = mod(i, per) + o, i1 = mod(i + 1.0, per) + o;
  float a = dot(gdir(i0),                f);
  float b = dot(gdir(vec2(i1.x, i0.y)),  f - vec2(1, 0));
  float c = dot(gdir(vec2(i0.x, i1.y)),  f - vec2(0, 1));
  float d = dot(gdir(i1),                f - vec2(1, 1));
  return mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
}
float gfbm(vec2 p, int oct) {
  float s = 0.0, a = 0.5;
  mat2 r = mat2(0.8, 0.6, -0.6, 0.8);
  for (int i = 0; i < oct; ++i) { s += a * gnoise(p); p = r * p * 2.02 + 17.3; a *= 0.5; }
  return s;
}
