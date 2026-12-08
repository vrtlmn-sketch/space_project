#version 460 core
in vec3  vRel;
in vec3  vNormal;
in vec3  vObj;
in vec2  vSite;
in float vSeed;
in float vAbove;
in float vSize;
layout (location = 0) out vec4 oColor;
layout (location = 1) out vec4 oDist;

#include "land_common.glsl"
#include "land_sample.glsl"
#include "land_light.glsl"
#include "land_snow.glsl"
uniform vec3 uCamSite;

uniform int   uDepthOnly;
uniform vec3  uRockColor, uDustColor;
uniform vec4  uGround;
uniform float uLunar;

float n3(vec3 p) { return vnoise(p) * 2.0 - 1.0; }
float rockDetail(vec3 p) {
  return 0.55 * n3(p * 3.0) + 0.28 * n3(p * 7.3 + 4.0) + 0.14 * n3(p * 17.0 + 9.0) + 0.07 * n3(p * 41.0);
}

void main() {
  if (uDepthOnly == 1) return;
  float dist = length(vRel);
  vec3  V = normalize(-vRel);
  // Facets from the mesh itself, softened a little by the smooth normal: a
  // broken rock has flat faces and worn edges.
  vec3 fx = dFdx(vRel), fy = dFdy(vRel);
  vec3 Nf = normalize(cross(fx, fy));
  if (dot(Nf, V) < 0.0) Nf = -Nf;
  vec3 Ns = normalize(vNormal);
  vec3 N  = normalize(mix(Nf, Ns, 0.35));

  // surface grain, in the rock's own space so it does not swim
  float fw = max(length(dFdx(vObj)), length(dFdy(vObj)));
  vec3  q  = vObj / max(vSize, 0.02) * 2.2 + vSeed * 31.0;
  float k  = smoothstep(0.5, 0.02, fw / max(vSize, 0.02));
  float e  = 0.02;
  float d0 = rockDetail(q);
  vec3  g  = vec3(rockDetail(q + vec3(e, 0, 0)) - d0, rockDetail(q + vec3(0, e, 0)) - d0,
                  rockDetail(q + vec3(0, 0, e)) - d0) / e;
  g -= N * dot(g, N);
  N = normalize(N - g * 0.10 * k);

  float s1 = fract(vSeed * 3.71), s2 = fract(vSeed * 9.13);
  float lum = dot(uRockColor, vec3(0.3, 0.5, 0.2));
  vec3 alb = mix(uRockColor, vec3(lum) * 0.62, s1 * 0.85);     // some red, some dark grey
  alb *= 0.72 + 0.5 * s2;
  alb *= 0.86 + 0.20 * d0 * k;
  // pits and cracks are darker
  alb *= 1.0 - 0.25 * k * smoothstep(0.25, 0.6, -d0);
  // dust settles on whatever faces up, and banks against the foot
  float dusty = smoothstep(0.45, 0.92, N.y + 0.25 * d0) * (0.35 + 0.9 * uGround.y);
  dusty = max(dusty, smoothstep(0.10, 0.0, vAbove) * 0.8);
  alb = mix(alb, uDustColor, clamp(dusty, 0.0, 0.92));

  // the ground's own shadow at the rock's foot, then other rocks
  float fwS = max(length(dFdx(vSite)), length(dFdy(vSite)));
  int l; float fade, lod;
  levelFor(vSite, fwS, l, fade, lod);
  float S = textureLod(uLS, levelUV(vSite, l), lod).r;
  float sunLit = S * rockShadow(vRel, Nf);
  sunLit *= smoothstep(-0.02, 0.06, dot(Nf, uSunDir));
  // close to the ground a rock sees less sky
  float ao = mix(0.45, 1.0, smoothstep(0.0, max(vSize, 0.05) * 0.9, vAbove));
  ao *= 0.80 + 0.20 * smoothstep(-0.5, 0.3, d0);
  // a boulder in snow country wears a cap of it
  {
    float sn = snowCover(vSite, vRel.y + uCamSite.y, vec2(0.0), 0.0) * smoothstep(0.35, 0.75, N.y);
    alb = mix(alb, vec3(0.83, 0.86, 0.91), sn);
  }
  vec3 col = shadeSurface(alb, N, V, sunLit, ao, uLunar * 0.6, 0.0, 16.0);
  oColor = vec4(col, 1.0);
  oDist  = vec4(dist, 0.0, 0.0, 1.0);
}
