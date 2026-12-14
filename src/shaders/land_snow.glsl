// ─── Landing site: where snow lies and where trees stop ─────────────────────
// One rule for the ground, the grass and the trees. Snow lies above a height
// that the place's cold sets, lower in hollows and on gentle ground, and
// leaves steep rock bare.
uniform vec4 uSnow;           // 1 = snow can lie here, snow line and tree line (metres, as the ground's heights are measured), which way along z the pole lies
// A site point in the region's frame: what is laid out by this stays where it is when the site is built again further on.
#ifndef LAND_GXZ
#define LAND_GXZ
uniform vec4  uGJ;                // site metres -> the region's frame (rows of a 2 x 2)
uniform vec2  uGOf;               // the site centre in that frame
vec2 gxz(vec2 xz) { return vec2(dot(uGJ.xy, xz), dot(uGJ.zw, xz)) + uGOf; }
#endif

float snHash(vec2 p) {
  vec3 q = fract(vec3(p.xyx) * 0.1031);
  q += dot(q, q.yzx + 33.33);
  return fract((q.x + q.y) * q.z);
}
float snNoise(vec2 p) {
  vec2 i = floor(p), f = fract(p);
  f = f * f * (3.0 - 2.0 * f);
  return mix(mix(snHash(i), snHash(i + vec2(1, 0)), f.x), mix(snHash(i + vec2(0, 1)), snHash(i + vec2(1, 1)), f.x), f.y);
}
// How deep the snow lies, from the bare ground's own shape: the height sets
// the broad line, the slope says where it can stick, and a hollow collects
// what slid off the faces around it. `conc` is positive in a chute or bowl
// and negative on a rib. Noise only frays the edges. Under 0 there is none.
float snowDepth(vec2 xz, float alt, vec2 slope, float conc) {
  if (uSnow.x < 0.5) return -1.0;
  float steep = length(slope);
  float shade = steep > 1e-4 ? -slope.y * uSnow.w / steep * min(steep / 0.35, 1.0) : 0.0;
  float hollow = clamp(conc / 0.10, -1.0, 1.6);
  vec2  gp   = gxz(xz);       // (land_grass.glsl) the edge of the snow stays where it is when the site is built again
  float fray = 0.5 * snNoise(gp / 260.0) + 0.3 * snNoise(gp / 60.0) + 0.2 * snNoise(xz / 13.0) - 0.5;
  float e = (alt - uSnow.y) / 420.0;
  // a hollow keeps snow a few hundred metres below the line, no lower
  float d = e + 0.30 * shade + 0.85 * hollow * smoothstep(-1.1, -0.1, e) + 0.45 * fray;
  // a face sheds it; a chute holds it steeper than an open face does
  return d - 2.4 * smoothstep(0.62, 1.15, steep - 0.22 * max(hollow, 0.0));
}
float snowCover(vec2 xz, float alt, vec2 slope, float conc) {
  return smoothstep(-0.07, 0.07, snowDepth(xz, alt, slope, conc));
}
float treeLine(vec2 xz, float alt) {
  if (uSnow.x < 0.5) return 1.0;
  return 1.0 - smoothstep(-160.0, 60.0, alt - uSnow.z + 200.0 * (snNoise(gxz(xz) / 600.0) - 0.5));
}
// Grass gives out some way above the last trees: higher up is rock and scree.
float alpine(float alt) {
  if (uSnow.x < 0.5) return 1.0;
  return 1.0 - smoothstep(uSnow.z - 250.0, uSnow.z + 250.0, alt);
}
