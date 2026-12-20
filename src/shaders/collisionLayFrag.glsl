#version 460 core
// The planets' pieces, added up by weight, become one surface: lit here and
// laid into the scene with its depth.
out vec4 FragColor;
uniform sampler2D uAlbedo, uNormal, uDepth;
uniform ivec2 uOrigin;
uniform vec4  uView;          // size, and the projection's two scales
#include "collision_light.glsl"

void main() {
  ivec2 px = ivec2(gl_FragCoord.xy) - uOrigin;
  vec2 uv = (vec2(px) + 0.5) / uView.xy;
  float z = texture(uDepth, uv).r;
  if (z <= 0.0) discard;
  vec4 a = texture(uAlbedo, uv);
  if (a.a <= 1e-5) discard;
  vec4 n = texture(uNormal, uv);
  gl_FragDepth = z;
  vec3 albedo = a.rgb / a.a;
  float T = n.a / a.a * 1000.0;
  vec3 N = normalize(n.xyz + 1e-6);
  vec3 V = -normalize(vec3(((vec2(px) + 0.5) / uView.xy * 2.0 - 1.0) / uView.zw, -1.0));
  float NdV = max(dot(N, V), 0.0), day = -1.0, level = 0.0;
  vec3  Lo = vec3(0.0);
  if (uLightCount == 0) {
    day = dot(N, normalize(uViewRot * vec3(0.0, 1.0, 1.0))); level = 1.0;
    Lo = albedo * max(day, 0.0);
  }
  for (int i = 0; i < min(uLightCount, 8); ++i) {
    float nl = dot(N, uViewRot * uLightDir[i]);
    day = max(day, nl);
    level += max(uLightCol[i].r, max(uLightCol[i].g, uLightCol[i].b));
    Lo += albedo * uLightCol[i] * (max(nl, 0.0) * 0.97);
  }
  vec3 c = (Lo + albedo * 0.015 * smoothstep(-0.10, 0.12, day) * level) * mix(0.5, 1.0, smoothstep(0.0, 0.35, NdV));
  c += glow(T);
  FragColor = vec4(uRealistic != 0 ? c : min(c, vec3(1.0)), 1.0);
}
