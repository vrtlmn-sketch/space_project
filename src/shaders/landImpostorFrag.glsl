#version 460 core
// The photograph of a tree, lit afresh: it holds the tree's colour, which way
// each bit of it faces and how deep in the crown it sits, so the sun can move
// and the picture still answers.
in vec3 vRel;
in vec2 vUV;
flat in vec4 vSel;
flat in vec3 vR, vU, vF;
flat in vec2 vTint;
flat in vec2 vFar;            // which kind (-1 = uLayer), how much of it is there
layout (location = 0) out vec4 oColor;
layout (location = 1) out vec4 oDist;

#include "land_light.glsl"
#include "land_snow.glsl"
#include "land_foliage.glsl"

uniform int   uDepthOnly;
uniform sampler2DArray uImpCol, uImpNrm;
uniform int   uLayer;
uniform vec2  uFade;          // where this takes over from the real tree: start, end (metres)
uniform float uUnder;
uniform float uTile;          // pixels across one photograph

vec3 turn(vec3 p, float a) { float c = cos(a), s = sin(a); return vec3(c * p.x + s * p.z, p.y, -s * p.x + c * p.z); }

void main() {
  float d = ign(gl_FragCoord.xy);
  if (uDepthOnly == 0 && d >= smoothstep(uFade.x, uFade.y, vTint.y)) discard;
  if (uDepthOnly == 0 && ign(gl_FragCoord.yx + 73.0) >= vFar.y) discard;
  float layer = vFar.x < -0.5 ? float(uLayer) : vFar.x;
  // between two neighbouring photographs, a grain of each
  float i0 = floor(vSel.x);
  float idx = mod(i0 + (ign(gl_FragCoord.yx + 17.0) < vSel.x - i0 ? 1.0 : 0.0), 12.0);
  if (ign(gl_FragCoord.xy + 41.0) < vSel.z) idx = vSel.y;
  vec2  tile = vec2(mod(idx, 8.0), floor(idx / 8.0));
  vec2  uvt  = (tile + clamp(vUV, 0.006, 0.994)) / vec2(8.0, 2.0);
  float lod  = clamp(log2(max(length(dFdx(vUV)), length(dFdy(vUV))) * uTile), 0.0, 4.0);
  vec4  a    = textureLod(uImpCol, vec3(uvt, layer), lod);
  if (a.a * (1.0 + 0.25 * lod) < 0.42) discard;
  if (uDepthOnly == 1) { oColor = vec4(0.0); oDist = vec4(0.0); return; }

  vec4  nn = textureLod(uImpNrm, vec3(uvt, layer), lod);
  vec3  n  = turn(normalize(nn.xyz * 2.0 - 1.0), vSel.w);
  vec2  s  = vUV * 2.0 - 1.0;
  vec3  ball = normalize(vR * s.x + vU * s.y + vF * sqrt(max(1.0 - dot(s, s), 0.0)) + vec3(0.0, 0.25, 0.0));
  vec3  N  = normalize(mix(n, ball, 0.30));
  vec3  V  = normalize(-vRel);
  vec3  alb = snowOnLeaves(a.rgb * (0.8 + 0.4 * vTint.x), N, vRel);
  vec3  col = foliageLight(alb, N, V, vRel, clamp(length(s) * 1.15, 0.0, 1.0), nn.a, uUnder * smoothstep(0.1, -0.6, s.y));
  oColor = vec4(col, 1.0);
  oDist  = vec4(length(vRel), 0.0, 0.0, 1.0);
}
