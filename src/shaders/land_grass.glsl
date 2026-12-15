// ─── Landing site: where grass grows ────────────────────────────────────────
// One rule, read by the ground (which is coloured as grass cover) and by the
// blades (which stand where the cover is). A planet has plants or it does not
// (uPlants.x); a picture of the planet says where it is green, and otherwise
// the climate at the landing point does. Within that, grass comes in
// provinces and patches and keeps off steep ground and out of the water.
uniform vec3  uP0, uE, uNn;       // site frame in the planet's own space
uniform sampler2D uPlanetTex;     // the globe's colour map
uniform sampler2D uPlanetRead;    // the planet's reading: colour without painted shadows, a = sea or relief
uniform int       uHasRead;
uniform int   uHasPlanetTex;
uniform vec3  uPlanetColor;
uniform vec4  uPlants;            // amount (0 = none), 1 = the picture says where, climate here, blade height in metres
uniform float uGrassSeed;
uniform sampler2D uForest;        // how wooded the ground is, repeating
uniform vec4  uForestP;           // 1 = there is forest, 1 / the map's width in metres, how far out trees are drawn, canopy height
uniform vec3  uCanopyCol;

// A site point in the region's frame: what is laid out by this stays where it is when the site is built again further on.
#ifndef LAND_GXZ
#define LAND_GXZ
uniform vec4  uGJ;                // site metres -> the region's frame (rows of a 2 x 2)
uniform vec2  uGOf;               // the site centre in that frame
vec2 gxz(vec2 xz) { return vec2(dot(uGJ.xy, xz), dot(uGJ.zw, xz)) + uGOf; }
#endif

float forestAt(vec2 xz) {
  if (uForestP.x < 0.5) return 0.0;
  return textureLod(uForest, gxz(xz) * uForestP.y, 0.0).r;
}

// The picture where a pixel covers footM metres of ground: for ground far
// enough off that it is the picture and nothing finer. a = its liquid mask,
// where the picture was made here and has one.
vec4 planetTexel(vec2 xz, float footM) {
  if (uHasPlanetTex == 0) return vec4(uPlanetColor, 0.0);
  vec3 d = normalize(uP0 + (uE * xz.x - uNn * xz.y) / uRadiusM);
  float u = atan(d.z, d.x) / 6.2831853;
  if (u < 0.0) u += 1.0;
  float v = acos(clamp(d.y, -1.0, 1.0)) / 3.14159265;
  float texM = 6.2831853 * uRadiusM / float(textureSize(uPlanetTex, 0).x);
  return textureLod(uPlanetTex, vec2(u, v), max(log2(footM / texM), 0.0));
}
vec3 planetColour(vec2 xz) {
  if (uHasPlanetTex == 0) return uPlanetColor;
  vec3 d = normalize(uP0 + (uE * xz.x - uNn * xz.y) / uRadiusM);
  float u = atan(d.z, d.x) / 6.2831853;
  if (u < 0.0) u += 1.0;
  float v = acos(clamp(d.y, -1.0, 1.0)) / 3.14159265;
  if (uHasRead == 1) return textureLod(uPlanetRead, vec2(u, v), 0.0).rgb;
  return textureLod(uPlanetTex, vec2(u, v), 0.0).rgb;
}
// The sea as the planet's reading has it (worlds with air), 0..1.
float planetSea(vec2 xz) {
  vec3 d = normalize(uP0 + (uE * xz.x - uNn * xz.y) / uRadiusM);
  float u = atan(d.z, d.x) / 6.2831853;
  if (u < 0.0) u += 1.0;
  float v = acos(clamp(d.y, -1.0, 1.0)) / 3.14159265;
  return textureLod(uPlanetRead, vec2(u, v), 0.0).a;
}

float ggHash(vec2 p) {
  vec3 q = fract(vec3(p.xyx) * 0.1031 + uGrassSeed * 0.0137);
  q += dot(q, q.yzx + 33.33);
  return fract((q.x + q.y) * q.z);
}
vec2 ggHash2(vec2 p) { return vec2(ggHash(p), ggHash(p + 41.7)); }
float ggNoise(vec2 p) {            // 0..1
  vec2 i = floor(p), f = fract(p);
  f = f * f * (3.0 - 2.0 * f);
  return mix(mix(ggHash(i), ggHash(i + vec2(1, 0)), f.x), mix(ggHash(i + vec2(0, 1)), ggHash(i + vec2(1, 1)), f.x), f.y);
}

// How much of the ground at a point is under grass, 0..1. `fw` is the width of
// what is being shaded, metres: patches smaller than that are left out.
float grassCover(vec2 xz, vec3 pc, float steep, float wet, float fw) {
  if (uPlants.x <= 0.001 || wet > 0.5) return 0.0;
  float where = uPlants.z;
  if (uPlants.y > 0.5) {
    // Green in the picture against red, as a share of the green: tan desert is
    // well below zero, forest and farmland above it. Snow and bare grey rock
    // are as blue as they are green, and are not plants.
    float gr = max(pc.g, 1e-3);
    where *= smoothstep(-0.10, 0.03, (pc.g - pc.r) / gr) * smoothstep(0.98, 0.88, pc.b / gr);
  }
  vec2  gp    = gxz(xz);
  float prov  = ggNoise(gp * 0.0011 + 3.1) + 0.5 * ggNoise(gp * 0.0043 + 8.7);        // kilometre provinces
  float clump = ggNoise(gp * 0.031 + 1.9) + 0.5 * ggNoise(xz * 0.11 + 5.3);           // patches of tens of metres
  float fine  = ggNoise(xz * 0.9 + 7.7) * (1.0 - smoothstep(0.3, 1.2, fw));
  // The place decides whether there is grass; the Plants amount and the noise
  // only decide how solid it is. Where the place says yes, the noise alone
  // never takes it all away.
  float f = where * (0.45 + 1.1 * uPlants.x) - 0.75 + 0.22 * prov + 0.28 * clump + 0.20 * fine;
  return smoothstep(0.0, 0.30, f) * (1.0 - smoothstep(0.62, 0.95, steep)) * (1.0 - 0.6 * forestAt(xz));
}
// 0 = lush, 1 = dry and yellow.
float grassDry(vec2 xz) {
  // Several sizes, pushed about by a wider noise: one size alone gave dry
  // patches all as large as each other and evenly spaced.
  vec2  g = gxz(xz);
  g += 70.0 * (vec2(ggNoise(g * 0.0052 + 4.0), ggNoise(g * 0.0052 + 17.0)) - 0.5);
  float n = 0.45 * ggNoise(g * 0.0023 + 31.0) + 0.30 * ggNoise(g * 0.0068 + 21.0) + 0.25 * ggNoise(g * 0.017 + 12.0);
  return clamp(1.0 - uPlants.z * 0.75 + 1.7 * (n - 0.5) + 0.5 * (ggNoise(xz * 0.23 + 2.0) - 0.5), 0.0, 1.0);
}

// Where blades give way to the ground painted as grass: one rule for both.
float grassFarFade(float d, float far) { return smoothstep(0.40, 1.0, d / far); }
