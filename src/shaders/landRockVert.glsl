#version 460 core
// A rock: one of a few generated meshes, placed per instance.
layout (location = 0) in vec3 aPos;
layout (location = 1) in vec3 aNormal;
layout (location = 2) in vec4 iPos;      // site position of the rock's centre, w = seed
layout (location = 3) in vec4 iQuat;
layout (location = 4) in vec4 iScale;    // half sizes, w = ground height under it

uniform vec3  uCamSite;
uniform mat3  uView;
uniform mat4  uProj;
uniform float uRadiusM;
uniform int   uDepthOnly;
uniform mat4  uShadowMat;

out vec3  vRel;
out vec3  vNormal;
out vec3  vObj;       // position in the rock's own space, metres
out vec2  vSite;
out float vSeed;
out float vAbove;     // metres above the ground under the rock
out float vSize;

vec3 qrot(vec4 q, vec3 v) { return v + 2.0 * cross(q.xyz, cross(q.xyz, v) + q.w * v); }

void main() {
  vec3 lp  = aPos * iScale.xyz;
  vec3 wp  = qrot(iQuat, lp) + iPos.xyz;
  vec2 dxz = wp.xz - uCamSite.xz;
  float r  = min(length(dxz), uRadiusM * 0.98);
  float drop = uRadiusM - sqrt(uRadiusM * uRadiusM - r * r);
  vec3 rel = vec3(dxz.x, wp.y - uCamSite.y - drop, dxz.y);
  vRel = rel;
  vNormal = qrot(iQuat, normalize(aNormal / iScale.xyz));
  vObj = lp; vSite = wp.xz; vSeed = iPos.w; vAbove = wp.y - iScale.w;
  vSize = max(iScale.x, max(iScale.y, iScale.z));
  if (uDepthOnly == 1) gl_Position = uShadowMat * vec4(rel, 1.0);
  else                 gl_Position = uProj * vec4(uView * rel, 1.0);
}
