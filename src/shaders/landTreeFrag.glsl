#version 460 core
// Bark and leaves of a tree up close, and the photograph taken of it for its
// far stand-in. A sprig card is cut to a few leaves, a spray of needles, or
// one palm leaflet.
in vec3 vRel;
in vec3 vNormal;
in vec3 vCrown;
in vec4 vInfo;
in vec2 vBark;
in float vSeed;
in float vDist;
layout (location = 0) out vec4 oColor;
layout (location = 1) out vec4 oDist;

#include "land_light.glsl"
#include "land_snow.glsl"
#include "land_foliage.glsl"

uniform int   uDepthOnly;
uniform int   uBake;
uniform vec3  uBakeDir;       // toward the camera taking the photograph
uniform int   uLeafKind;
uniform vec3  uLeafCol, uBarkCol;
uniform float uUnder;         // how much of the sky the wood overhead hides
uniform vec2  uFade;          // where the far stand-in takes over: start, end (metres)

float th(vec2 p) { return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453); }
float th3(vec3 p) { p = fract(p * 0.1031); p += dot(p, p.zyx + 31.32); return fract((p.x + p.y) * p.z); }
float lumps(vec3 p) {
  vec3 i = floor(p), f = fract(p); f = f * f * (3.0 - 2.0 * f);
  return mix(mix(mix(th3(i), th3(i + vec3(1,0,0)), f.x), mix(th3(i + vec3(0,1,0)), th3(i + vec3(1,1,0)), f.x), f.y),
             mix(mix(th3(i + vec3(0,0,1)), th3(i + vec3(1,0,1)), f.x), mix(th3(i + vec3(0,1,1)), th3(i + vec3(1,1,1)), f.x), f.y), f.z);
}

float oneLeaf(vec2 p, vec2 c, float ang, float len, float wid) {
  vec2 d = p - c;
  float cs = cos(ang), sn = sin(ang);
  d = vec2(cs * d.x + sn * d.y, -sn * d.x + cs * d.y);
  float t = d.x / len;                                   // -1 at the stalk, 1 at the tip
  if (abs(t) > 1.0) return 0.0;
  float w = wid * sqrt(1.0 - t * t) * (1.0 - 0.35 * t);  // broad near the stalk, drawn to a point
  return abs(d.y) < w ? 1.0 : 0.0;
}

float leafMask(vec2 uv, float seed) {
  float u = uv.x, v = uv.y;
  if (uLeafKind == 0) {                                   // needles off a twig
    if (abs(v) > 0.95 * sqrt(max(1.0 - u * u, 0.0))) return 0.0;
    if (uBake == 1) return 1.0;      // a photograph cannot hold single needles: the spray is solid
    return (abs(v) < 0.10 || fract(u * 7.0 - abs(v) * 2.5 + seed) < 0.60) ? 1.0 : 0.0;
  }
  if (uLeafKind == 3) return abs(v) < 0.9 * (1.0 - u * u) * (0.75 + 0.25 * u) + 0.04 ? 1.0 : 0.0;   // one leaflet
  if (uLeafKind == 2) return oneLeaf(uv, vec2(0.0), 0.0, 0.95, 0.52);                               // one broad leaf
  float m = oneLeaf(uv, vec2(-0.45, 0.30), 0.9, 0.48, 0.34);                                        // a sprig of three
  m = max(m, oneLeaf(uv, vec2(0.0, -0.32), -0.8, 0.50, 0.34));
  m = max(m, oneLeaf(uv, vec2(0.50, 0.10), 0.2, 0.48, 0.34));
  return m;
}

void main() {
  bool leaf = vInfo.w > 0.5;
  if (leaf && leafMask(vInfo.xy, fract(vSeed)) < 0.5) discard;
  if (uDepthOnly == 1) { oColor = vec4(0.0); oDist = vec4(0.0); return; }
  if (uBake == 0 && ign(gl_FragCoord.xy) < smoothstep(uFade.x, uFade.y, vDist)) discard;

  vec3  n = normalize(vNormal);
  vec3  alb, N;
  float ao, crown = clamp(length(vCrown), 0.0, 1.0);
  vec3  toEye = uBake == 1 ? uBakeDir : normalize(-vRel);
  if (leaf) {
    if (dot(n, toEye) < 0.0) n = -n;
    // a crown is boughs with hollows between them, not a ball
    vec3  lp = vCrown * 2.6 + floor(vSeed) * 0.37;
    float lump = lumps(lp) * 0.65 + lumps(lp * 2.3 + 5.0) * 0.35;
    vec3  mass = normalize(vCrown + vec3(0.0, 0.30, 0.0) + (lump - 0.5) * 1.4 * vec3(sin(lump * 21.0), 0.4, cos(lump * 17.0)));
    N  = normalize(mix(mass, n, 0.38));
    ao = mix(0.45, 1.0, smoothstep(0.15, 0.9, crown)) * mix(0.70, 1.0, smoothstep(-0.7, 0.5, vCrown.y))
       * mix(0.50, 1.12, smoothstep(0.25, 0.7, lump));
    float tone = 0.78 + 0.44 * fract(vSeed * 0.37);
    // a leaf is paler along its middle and toward the stalk
    alb = uLeafCol * tone * (0.8 + 0.4 * vInfo.z) * (1.0 - 0.18 * abs(vInfo.y));
  } else {
    float f1 = th(vec2(floor(vBark.x * 22.0), 0.0));
    float f2 = sin(vBark.y * 7.0 + f1 * 6.3) * 0.5 + 0.5;
    alb = uBarkCol * (0.78 + 0.30 * f1 * f2) * (0.9 + 0.2 * sin(vBark.y * 0.9 + vSeed));
    ao  = mix(0.55, 1.0, smoothstep(0.0, 1.2, vBark.y)) * mix(1.0, 0.45, smoothstep(2.0, 7.0, vBark.y));
    N   = n;
  }
  if (uBake == 1) {
    oColor = vec4(alb, 1.0);
    oDist  = vec4(N * 0.5 + 0.5, clamp(ao * (leaf ? 1.0 : 0.6), 0.0, 1.0));
    return;
  }
  vec3 V = normalize(-vRel);
  if (leaf) alb = snowOnLeaves(alb, N, vRel);
  vec3 col = leaf ? foliageLight(alb, N, V, vRel, crown, ao, uUnder * smoothstep(0.3, -0.8, vCrown.y))
                  : shadeSurface(alb, N, V, rockShadow(vRel, N) * smoothstep(-0.02, 0.06, uSunDir.y), ao * (1.0 - 0.85 * uUnder), 0.0, 0.0, 1.0);
  oColor = vec4(col, 1.0);
  oDist  = vec4(length(vRel), 0.0, 0.0, 1.0);
}
