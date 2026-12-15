#version 460 core
// One ring of the ground mesh: a square grid centred near the camera, each
// ring twice as coarse as the one inside it. Heights come from the site's
// level stack (land_sample.glsl).
layout (location = 0) in vec2 aGrid;       // cell coordinates, -N/2 .. N/2

#include "land_sample.glsl"
#include "land_grass.glsl"
#include "land_snow.glsl"

uniform float uRingStep;      // metres per cell
uniform vec2  uRingCentre;    // site coords, snapped to this ring's grid
uniform vec4  uInner;         // the finer ring's centre (xy) and half extent (z); w = 1 if there is one
uniform vec3  uCamSite;       // camera in site coords: x east, y up, z south
uniform mat3  uView;          // local -> view
uniform mat4  uProj;

out vec2  vSite;
out vec3  vRel;               // camera-relative, local axes
out float vHeight;

void main() {
  vec2 xz = uRingCentre + aGrid * uRingStep;
  // read finer than the ring: its vertices sit still on their grid, and a crest
  // averaged over a cell loses its edge
  float h = siteHeight(xz, uRingStep * 0.5);
  // Past the last real tree the ground is raised to the tops of the crowns:
  // far hills then carry the lumpy outline of a forest and none of its trees.
  if (uForestP.x > 0.5) {
    float dd = length(xz - uCamSite.xz);
    float shell = smoothstep(uForestP.z * 0.82, uForestP.z * 1.0, dd);
    if (shell > 0.0) {
      int fl; float ff, flod;
      levelFor(xz, uRingStep, fl, ff, flod);
      vec3 fuv = levelUV(xz, fl);
      float wet = textureLod(uLA, fuv, 0.0).a;
      float st  = length(textureLod(uLN, fuv, 0.0).xy);
      float fo  = forestAt(xz) * treeLine(xz, h) * (wet > 0.5 ? 0.0 : 1.0) * (1.0 - smoothstep(0.55, 0.9, st));
      h += uForestP.w * fo * shell * (0.65 + 0.7 * ggNoise(gxz(xz) * 0.09) * ggNoise(gxz(xz) * 0.031 + 4.0) * 2.0);
    }
  }
  // Past the edge of what was built the ground is flat, at the planet's own
  // level: the levels only repeat out there (the fragment shader gives it the
  // planet's picture).
  {
    float edgeT = uLC[uLevels - 1].z;
    vec2  eq = abs(xz - uLC[uLevels - 1].xy);
    h *= 1.0 - smoothstep(0.78 * edgeT, 0.97 * edgeT, max(eq.x, eq.y));
  }
  // Under the finer ring this one only has to fill what the finer ring's
  // coarser edge might leave open, so it sits a touch lower there.
  if (uInner.w > 0.5) {
    vec2 q = abs(xz - uInner.xy);
    if (max(q.x, q.y) < uInner.z - uRingStep * 0.5) h -= uRingStep * 0.35 + 0.02;
  }
  // The site's map is flat: a point that far along it is that far round the
  // sphere, so it is drawn in toward the eye as the ground curves away. Next to
  // the eye this is nothing (2 m at 50 km); at 2000 km it is a hundred.
  vec2 dxz = xz - uCamSite.xz;
  dxz *= inversesqrt(1.0 + dot(dxz, dxz) / (uRadiusM * uRadiusM));
  vec3 rel = vec3(dxz.x, h - uCamSite.y - curveDrop(length(dxz)), dxz.y);
  vSite = xz; vRel = rel; vHeight = h;
  gl_Position = uProj * vec4(uView * rel, 1.0);
}
