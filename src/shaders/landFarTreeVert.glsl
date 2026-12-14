#version 460 core
// ─── Far trees ─────────────────────────────────────────────────────────────
// Past the trees that are placed one by one, a tree is made here from nothing
// but its cell on a grid that follows the camera, as a blade of grass is: where
// it stands, what kind it is and how large all come from a hash of the cell and
// from the same maps the placed ones are chosen by. It is drawn as the same
// photograph. Several rings: each twice as far with cells twice as wide, and
// within a ring fewer the further off, so the number falls with distance.
#include "land_sample.glsl"
#include "land_grass.glsl"
#include "land_snow.glsl"

uniform vec3  uCamSite;
uniform mat3  uView;
uniform mat4  uProj;
uniform float uCell;          // metres per cell in this ring
uniform int   uBlocksX;
uniform int   uSide;
uniform vec4  uBand;          // comes in between x and y, goes out between z and w: metres from the eye, level
uniform vec4  uFarP;          // this ring's salt, the distance thinning starts from, the distance growth starts from, its power
uniform vec2  uClimate;       // warmth here, warmth lost per metre of height
uniform vec2  uImpK[20];      // each kind's photographed ball: centre height, radius

out vec3 vRel;
out vec2 vUV;
flat out vec4 vSel;
flat out vec3 vR, vU, vF;
flat out vec2 vTint;
flat out vec2 vFar;           // which kind, how much of it is there

vec3 turn(vec3 p, float a) { float c = cos(a), s = sin(a); return vec3(c * p.x + s * p.z, p.y, -s * p.x + c * p.z); }

void main() {
  gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
  vRel = vec3(0.0); vUV = vec2(0.0); vSel = vec4(0.0);
  vR = vec3(1.0, 0.0, 0.0); vU = vec3(0.0, 1.0, 0.0); vF = vec3(0.0, 0.0, 1.0);
  vTint = vec2(0.0); vFar = vec2(0.0);
  int   gid  = gl_BaseInstance + gl_InstanceID;
  int   blk  = gid >> 10, wi = gid & 1023;
  ivec2 ic   = ivec2((blk % uBlocksX) * 32 + (wi & 31), (blk / uBlocksX) * 32 + (wi >> 5));
  if (ic.x >= uSide || ic.y >= uSide) return;
  vec2  cell = floor(uCamSite.xz / uCell) + vec2(ic - uSide / 2);
  vec2  sc   = cell + uFarP.x;
  vec2  xz   = (cell + 0.1 + 0.8 * ggHash2(sc + 17.3)) * uCell;
  vec2  dxz  = xz - uCamSite.xz;
  float d    = length(dxz);
  if (d <= uBand.x || d >= uBand.w) return;
  float keep = smoothstep(uBand.x, uBand.y, d) * (1.0 - smoothstep(uBand.z, uBand.w, d));
  float p    = min(uFarP.y / d, 1.0);
  keep *= clamp((p * p * 1.1 - ggHash(sc + 3.7)) / 0.1, 0.0, 1.0);
  if (keep <= 0.004) return;

  // woods where the map says, and now and then a tree standing alone
  float dens = forestAt(xz);
  if (ggHash(sc + 9.1) > max(dens * 0.92, 0.006)) return;
  int l; float fade, lod;
  levelFor(xz, uCell, l, fade, lod);
  vec3  uv = levelUV(xz, l);
  if (textureLod(uLA, uv, 0.0).a > 0.5) return;                       // water
  float st = length(textureLod(uLN, uv, 0.0).xy);
  if (st > 0.85) return;                                              // too steep
  float h  = siteHeight(xz, uCell);
  if (uSnow.x > 0.5 && h > uSnow.z + 200.0 * (ggHash(sc + 12.83) - 0.5)) return;

  float warm = uClimate.x - uClimate.y * h + (ggHash(sc + 4.13) - 0.5) * 0.16;
  int   species = warm < 0.30 ? 0 : warm < 0.58 ? 1 : warm < 0.82 ? 2 : 3;
  int   kind = species * 4 + min(int(ggHash(sc + 5.29) * 4.0), 3);
  float u7 = ggHash(sc + 7.41);
  float size = 0.55 + 0.75 * u7 * u7 + (u7 > 0.94 ? 0.35 : 0.0);
  if (ggHash(sc + 10.63) < 0.18) size *= 0.45;
  size *= dens > 0.05 ? 0.55 + 0.65 * dens * dens : 1.0;
  // one stands for more of them the further off it is
  size *= pow(max(d / uFarP.z, 1.0), uFarP.w);
  float ang  = 6.2831853 * ggHash(sc + 8.57);
  float wide = 0.80 + 0.45 * ggHash(sc + 11.71);

  // The far ground is raised to the tops of the crowns (landTerrainVert): it
  // stands on that, a little sunk, so the ground reads as the wood between.
  float shell = smoothstep(uForestP.z * 0.82, uForestP.z, d);
  float fo    = dens * treeLine(xz, h) * (1.0 - smoothstep(0.55, 0.9, st));
  float foot  = h - 0.15 + 0.6 * uForestP.w * fo * shell * (0.65 + 0.7 * ggNoise(xz * 0.09) * ggNoise(xz * 0.031 + 4.0) * 2.0);

  vec2  imp    = uImpK[kind];
  vec2  corner = vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1)) * 2.0 - 1.0;
  vec3  c  = vec3(xz.x, foot + imp.x * size, xz.y);
  vec3  to = normalize(uCamSite - c);
  float hl = max(length(to.xz), 1e-4);
  float el = atan(to.y, hl);
  float ec = clamp(el, 0.0, 1.05);
  vec2  hd = to.xz / hl;
  vec3  f  = vec3(hd.x * cos(ec), sin(ec), hd.y * cos(ec));
  vec3  r  = normalize(vec3(f.z, 0.0, -f.x));
  vec3  u  = cross(f, r);
  vec3  wp = c + (r * corner.x * wide + u * corner.y) * imp.y * size;

  vec3  lo = turn(vec3(hd.x, 0.0, hd.y), -ang);
  float la = fract(atan(lo.z, lo.x) / 6.2831853);
  vSel = vec4(la * 12.0, 12.0 + mod(floor(la * 4.0 + 0.5), 4.0), smoothstep(0.42, 0.78, el), ang);
  vR = r; vU = u; vF = f;
  vTint = vec2(ggHash(sc + 19.37), d);
  vFar  = vec2(float(kind), keep);
  vUV = corner * 0.5 + 0.5;

  vec2  q = wp.xz - uCamSite.xz;
  vRel = vec3(q.x, wp.y - uCamSite.y - curveDrop(length(q)), q.y);
  gl_Position = uProj * vec4(uView * vRel, 1.0);
}
