#version 460 core
// ─── Grass blades ───────────────────────────────────────────────────────────
// No mesh and no stored instances: each instance is one cell of a grid that
// follows the camera, and holds one blade, placed, sized and bent from a hash
// of the cell. A blade is a strip of seven vertices. Several rings are drawn,
// each further out with larger cells and wider blades, so the number of blades
// falls with distance while the ground they cover does not.
#include "land_sample.glsl"
#include "land_grass.glsl"
#include "land_snow.glsl"

uniform vec3  uCamSite;
uniform mat3  uView;
uniform mat4  uProj;
uniform float uCell;          // metres per cell in this ring
uniform int   uBlocksX;       // blocks along one side
uniform int   uSide;          // cells along one side of the ring's grid
uniform vec2  uBand;          // this ring's near and far edge, metres
uniform float uWidth;         // blade width at the root, metres
uniform float uGrassFar;      // where the last ring ends
uniform float uTime;

out vec3 vRel;
out vec3 vNormal;
out float vShade;             // how much sky the trees overhead leave
out vec4 vInfo;               // height along the blade, its own shade, dryness, the ground's shadow
out float vFar;               // how far into the fade at the end of the reach

void main() {
  gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
  vRel = vec3(0.0); vNormal = vec3(0.0, 1.0, 0.0); vInfo = vec4(0.0); vFar = 0.0;
  // drawn in blocks of 32 x 32 cells, and only the blocks in view
  int   gid  = gl_BaseInstance + gl_InstanceID;
  int   blk  = gid >> 10, wi = gid & 1023;
  ivec2 ic   = ivec2((blk % uBlocksX) * 32 + (wi & 31), (blk / uBlocksX) * 32 + (wi >> 5));
  if (ic.x >= uSide || ic.y >= uSide) return;
  ivec2 ij   = ic - uSide / 2;
  vec2  cell = floor(uCamSite.xz / uCell) + vec2(ij);
  vec2  xz   = (cell + ggHash2(cell + 17.3)) * uCell;
  vec2  dxz  = xz - uCamSite.xz;
  float d    = length(dxz);
  float r1   = ggHash(cell + 3.7), r2 = ggHash(cell + 9.1);
  // ragged ring edges: a clean one shows as a line where the blades change size
  float rag = 0.85 + 0.30 * r1;
  if (d < uBand.x * rag || d >= uBand.y * rag) return;
  if ((uView * vec3(dxz.x, -1.5, dxz.y)).z > 1.0) return;              // behind you

  int l; float fade, lod;
  levelFor(xz, uCell, l, fade, lod);
  vec3  uv = levelUV(xz, l);
  vec4  A  = textureLod(uLA, uv, 0.0);
  vec4  N  = textureLod(uLN, uv, 0.0);
  float h  = siteHeight(xz, uCell);
  float cover = grassCover(xz, planetColour(xz), length(N.xy), A.a, 0.0) * (1.0 - snowCover(xz, h, N.xy, N.a)) * alpine(h);
  if (cover < 0.05 + 0.9 * r2) return;                                // thin cover is fewer blades
  float S  = textureLod(uLS, uv, 0.0).r;

  // Toward the end of the reach blades drop out one by one and take on the
  // colour the ground is painted with past it, over a wide band of distance:
  // a short fade is a few pixels from eye height and reads as a line.
  float farF = grassFarFade(d, uGrassFar);
  if (ggHash(cell + 12.9) < farF * farF * (3.0 - 2.0 * farF)) return;
  float tall = uPlants.w * (0.45 + 0.9 * r1) * mix(0.55, 1.0, cover) * (0.65 + 0.7 * ggNoise(xz * 0.21 + 4.0));
  tall *= 1.0 - 0.5 * farF;

  int   vi   = gl_VertexID;
  float t    = (vi == 6) ? 1.0 : float(vi / 2) / 3.0;
  float side = (vi == 6) ? 0.0 : float(vi % 2) * 2.0 - 1.0;
  float an   = 6.2831853 * ggHash(cell + 5.5);
  vec2  face = vec2(cos(an), sin(an));
  // turned partly to face you: a blade seen edge-on is nothing at all
  vec2  toCam = dxz / max(d, 1e-4);
  vec2  perp  = vec2(-toCam.y, toCam.x);
  vec2  wdir  = normalize(mix(face, perp * (dot(face, perp) < 0.0 ? -1.0 : 1.0), 0.6));

  vec2  wind = vec2(0.83, 0.55);
  float gust = sin(dot(xz, wind) * 0.55 - uTime * 1.9 + 6.0 * ggNoise(xz * 0.05 + wind * uTime * 0.12));
  vec2  lean = (ggHash2(cell + 1.3) - 0.5) * 0.75
             + wind * (0.16 + 0.20 * gust)
             + 0.05 * vec2(sin(uTime * 3.7 + r1 * 40.0), cos(uTime * 3.1 + r2 * 40.0));
  float w = uWidth * (0.7 + 0.6 * r2) * (1.0 - 0.8 * t);

  vec3 p = vec3(xz.x, h, xz.y);
  p.y  += tall * t * (1.0 - 0.30 * min(dot(lean, lean), 1.0) * t);
  p.xz += lean * tall * t * t;
  p.xz += wdir * side * w * 0.5;

  vec2 q   = p.xz - uCamSite.xz;
  vec3 rel = vec3(q.x, p.y - uCamSite.y - curveDrop(length(q)), q.y);
  vRel = rel;
  vNormal = normalize(vec3(-wdir.y, 0.0, wdir.x) + vec3(lean.x, 0.0, lean.y) * (-0.6 * t));
  vShade = 1.0 - 0.6 * forestAt(xz);
  vInfo = vec4(t, r1, clamp(grassDry(xz) + 0.25 * (r2 - 0.5), 0.0, 1.0), S);
  vFar = farF;
  gl_Position = uProj * vec4(uView * rel, 1.0);
}
