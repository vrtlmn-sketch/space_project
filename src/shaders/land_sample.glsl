// ─── Landing site: reading the level stack ──────────────────────────────────
// Level l is layer l of each array: uTexN texels a side, uSpacing0 * 4^l metres
// a texel, all centred on the landing point. A point is read from the finest
// level that covers it, cross-faded into the next one near that level's edge.
uniform sampler2DArray uLH;     // height, metres
uniform sampler2DArray uLA;     // sediment, water traffic, blockiness, wet
uniform sampler2DArray uLN;     // slope x, slope z, openness
uniform sampler2DArray uLS;     // sun shadow
uniform int   uLevels;
uniform float uSpacing0;
uniform float uTexN;
uniform float uRadiusM;

float levelSpacing(int l) { return uSpacing0 * exp2(2.0 * float(l)); }

// Which level, how far into the fade to the next, and both sets of coords.
void levelFor(vec2 xz, float footprint, out int l, out float fade, out float lod) {
  float d = max(abs(xz.x), abs(xz.y));
  l = 0;
  float ext = 0.5 * uTexN * uSpacing0;
  // Nothing finer than the footprint is worth reading: jump levels rather than
  // lean on deep mips, which would blur the fade band.
  while (l < uLevels - 1 && (d > ext * 0.94 || footprint > levelSpacing(l) * 6.0)) { ++l; ext *= 4.0; }
  fade = (l < uLevels - 1) ? smoothstep(0.80, 0.94, d / ext) : 0.0;
  lod  = max(log2(max(footprint, 1e-6) / levelSpacing(l)), 0.0);
}
vec3 levelUV(vec2 xz, int l) {
  return vec3(xz / (uTexN * levelSpacing(l)) + 0.5, float(l));
}
float siteHeight(vec2 xz, float footprint) {
  int l; float fade, lod;
  levelFor(xz, footprint, l, fade, lod);
  float h = textureLod(uLH, levelUV(xz, l), lod).r;
  if (fade > 0.0) h = mix(h, textureLod(uLH, levelUV(xz, l + 1), max(lod - 2.0, 0.0)).r, fade);
  return h;
}
// How far the ground has curved away below the tangent plane at this distance.
float curveDrop(float dist) {
  float r = min(dist, uRadiusM * 0.98);
  return uRadiusM - sqrt(uRadiusM * uRadiusM - r * r);
}
