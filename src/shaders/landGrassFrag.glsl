#version 460 core
// A blade of grass: dark at the root where its neighbours shade it, lighter
// toward the tip, lit mostly as part of the sward (a normal leaning up) rather
// than as its own flat face, and glowing a little when the sun is behind it.
in vec3 vRel;
in vec3 vNormal;
in vec4 vInfo;
in float vShade;
in float vFar;
layout (location = 0) out vec4 oColor;
layout (location = 1) out vec4 oDist;

#include "land_light.glsl"

uniform vec3 uGrassCol, uGrassDry;

void main() {
  vec3  V = normalize(-vRel);
  vec3  n = normalize(vNormal);
  if (dot(n, V) < 0.0) n = -n;
  vec3  N = normalize(mix(n, vec3(0.0, 1.0, 0.0), mix(0.62, 1.0, vFar)));
  float t = vInfo.x;
  vec3  alb = mix(uGrassCol, uGrassDry, vInfo.z) * (0.72 + 0.56 * vInfo.y);
  alb *= mix(0.50, 1.12, t);
  alb = mix(alb, mix(uGrassCol, uGrassDry, vInfo.z) * 0.72, vFar);     // the painted sward past the reach
  float tt = mix(t, 1.0, vFar);
  float sunLit = vInfo.w * rockShadow(vRel, vec3(0.0, 1.0, 0.0)) * mix(0.55, 1.0, tt);
  vec3  col = shadeSurface(alb, N, V, sunLit, mix(0.55, 1.0, tt) * vShade, 0.0, 0.035 * t * (1.0 - vFar), 14.0);
  float back = max(dot(-V, uSunDir), 0.0);
  col += alb * vec3(1.15, 1.25, 0.55) * uSunRad * 0.30 * back * back * sunLit * t * (1.0 - vFar) * smoothstep(0.0, 0.1, uSunDir.y);
  oColor = vec4(col, 1.0);
  oDist  = vec4(length(vRel), 0.0, 0.0, 1.0);
}
