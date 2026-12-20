#version 460 core
// The planets' pieces, added up by weight, become one surface: lit here and
// laid into the scene with its depth.
out vec4 FragColor;
uniform sampler2D uAlbedo, uNormal, uPlace, uDepth;
uniform ivec2 uOrigin;
uniform vec4  uView;          // size, and the projection's two scales
uniform vec3  uBack;          // from depth to distance: the projection's two, and planet radii per AU
uniform float uPix;
uniform vec3  uFlash;         // where they touch, view space, planet radii
uniform vec3  uMid[2];
uniform vec2  uRadius;
#include "collision_light.glsl"
#include "collision_shock.glsl"

float h31(vec3 p) { p = fract(p * 0.1031); p += dot(p, p.zyx + 31.32); return fract((p.x + p.y) * p.z); }
float noise(vec3 x) {
  vec3 i = floor(x), f = fract(x); f = f * f * (3.0 - 2.0 * f);
  return mix(mix(mix(h31(i), h31(i + vec3(1,0,0)), f.x), mix(h31(i + vec3(0,1,0)), h31(i + vec3(1,1,0)), f.x), f.y),
             mix(mix(h31(i + vec3(0,0,1)), h31(i + vec3(1,0,1)), f.x), mix(h31(i + vec3(0,1,1)), h31(i + vec3(1,1,1)), f.x), f.y), f.z);
}
// How far to the nearest break between blocks, in blocks; and the block's own number.
vec2 blocks(vec3 x) {
  vec3 c = floor(x - 0.5);
  float a = 9.0, b = 9.0, id = 0.0;
  for (int k = 0; k < 8; ++k) {
    vec3 o = c + vec3(k & 1, (k >> 1) & 1, k >> 2);
    float h = h31(o);
    vec3 d = o + 0.5 + (vec3(h, fract(h * 57.31), fract(h * 913.7)) - 0.5) * 0.75 - x;
    float l = dot(d, d);
    if (l < a) { b = a; a = l; id = h; } else if (l < b) b = l;
  }
  return vec2(sqrt(b) - sqrt(a), id);
}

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
  float dist = -uBack.y / (z + uBack.x) * uBack.z;             // along the view, planet radii
  vec3  P = -V * (dist / V.z);

  // ── The ground the shock has been through ─────────────────────────────────
  vec4  pl = texture(uPlace, uv) / a.a;
  bool  second = pl.a < 0.0;
  vec3  at = pl.xyz - vec3(second ? 4.0 : 0.0, 0.0, 0.0);
  int   body = second ? 1 : 0;
  float mixed = smoothstep(1.15, 1.6, pl.x) * (1.0 - smoothstep(2.4, 2.85, pl.x));      // both planets in one pixel
  float solid = smoothstep(0.80, 0.99, abs(pl.a)) * smoothstep(0.90, 0.97, length(at)) * (1.0 - smoothstep(1.04, 1.12, length(at))) * (1.0 - mixed);
  float hotHere = 0.0;
  if (uSince > 0.0 && solid > 0.01) {
    vec3  s = shockAt(at, body);
    float Rb = body == 0 ? uRadius.x : uRadius.y, px = uPix * dist / Rb;
    if (s.x > 0.0) {
      float n = noise(at * 9.0) * 0.5 + noise(at * 21.0 + 5.0) * 0.3 + noise(at * 53.0 + 9.0) * 0.2;
      float hurt = smoothstep(0.10, 0.62, s.y) * smoothstep(0.0, 0.10, s.x);
      float blue = albedo.b - max(albedo.r, albedo.g);
      float sea = smoothstep(0.10, 0.40, blue / max(albedo.b, 1e-3));
      // Shattered: blocks of two sizes, fine and dark between, each turned a little.
      float k1 = 1.0 - smoothstep(0.25, 0.9, px * 26.0), k2 = 1.0 - smoothstep(0.25, 0.9, px * 70.0);
      vec3  wob = at + 0.018 * (vec3(noise(at * 17.0), noise(at * 17.0 + 31.0), noise(at * 17.0 + 67.0)) - 0.5);
      float gap = 0.0, tone = 0.5;
      if (hurt > 0.02 && k1 > 0.0) {
        vec2 b1 = blocks(wob * 26.0);
        gap = (1.0 - smoothstep(0.0, 0.05 + 0.10 * hurt + px * 26.0, b1.x)) * k1; tone = b1.y;
        if (k2 > 0.0) { vec2 b2 = blocks(wob * 70.0 + 13.0); gap = max(gap, 0.7 * (1.0 - smoothstep(0.0, 0.05 + 0.12 * hurt + px * 70.0, b2.x)) * k2); tone = mix(tone, b2.y, 0.4 * k2); }
      }
      float land = 1.0 - sea * exp(-1.6 * hurt * s.x);           // where the sea has been thrown off
      vec3  rubble = mix(vec3(0.155, 0.125, 0.105), vec3(0.085, 0.078, 0.075), n) * (0.75 + 0.5 * tone);
      albedo = mix(albedo, rubble, solid * hurt * land * smoothstep(0.0, 0.5, n + 0.25 * hurt));
      albedo *= 1.0 - 0.75 * gap * solid * hurt * land;
      // Dust over the land and spray over the sea, thickest just behind the front.
      float veil = exp(-s.x * 2.2) * smoothstep(0.0, 0.05, s.x) * smoothstep(0.10, 0.60, s.y);
      veil *= smoothstep(0.10, 0.75, n + 0.45 * exp(-s.x * 6.0));
      albedo = mix(albedo, mix(vec3(0.50, 0.42, 0.34), vec3(0.78, 0.80, 0.82), sea), solid * veil * 0.80);
      // What lies under it shines through where it was struck hardest.
      float near = smoothstep(0.62, 1.0, s.y) * exp(-s.x / 5.0);
      hotHere = solid * near * (900.0 + 2600.0 * smoothstep(0.35, 0.75, n) + 1500.0 * gap);
      // The front is a wall of ground: lit on one side, dark on the other.
      float e = 0.02;
      float slope = (shockLift(s + vec3(0.0, 0.0, -e)) - shockLift(s)) / e;
      vec3  run = P - uMid[body]; run = normalize(run - normalize(uFlash - uMid[body]) * dot(run, normalize(uFlash - uMid[body])) + 1e-6);
      run = normalize(run - N * dot(run, N) + 1e-6);
      N = normalize(N - run * slope * 0.10 * solid);
    }
  }
  T = max(T, hotHere);
  float fresh = uSince > 0.0 ? exp(-uSince / 1.3) : 0.0;
  T = mix(T, max(T, 6600.0), mixed * clamp(fresh * 1.6, 0.0, 1.0));            // the line they meet along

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
  // The glare of the contact on everything round it.
  if (fresh > 0.01) {
    vec3  L = uFlash - P;
    float d2 = dot(L, L);
    float f = max(dot(N, L) / sqrt(d2 + 1e-4) * 0.8 + 0.2, 0.0) / (0.04 + d2 * 3.0);
    c += albedo * vec3(1.0, 0.62, 0.28) * f * 0.55 * fresh * smoothstep(0.0, 0.06, uSince);
  }
  c += glow(T);
  FragColor = vec4(uRealistic != 0 ? c : min(c, vec3(1.0)), 1.0);
}
