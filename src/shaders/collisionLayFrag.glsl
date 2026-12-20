#version 460 core
// The planets' pieces, added up by weight, become one surface: lit here and
// laid into the scene with its depth.
out vec4 FragColor;
uniform sampler2D uAlbedo, uNormal, uPlace, uDepth;
uniform ivec2 uOrigin;
uniform vec4  uView;          // size, and the projection's two scales
uniform vec3  uBack;          // from depth to distance: the projection's two, and planet radii per AU
uniform float uPix;
uniform float uSpacing;
uniform vec3  uFlash;         // where they touch, view space, planet radii
uniform vec3  uMid[2];
uniform vec2  uRadius;
uniform vec2  uShare;         // the part of the pictures that was drawn in
uniform sampler2D uTex0, uTex1;
uniform vec2  uHasTex;
uniform int   uStage;         // 1: only the mist, laid over everything
uniform sampler2D uMist;
uniform vec2  uMistShare;
#include "collision_light.glsl"
#include "collision_shock.glsl"

float h31(vec3 p) { p = fract(p * 0.1031); p += dot(p, p.zyx + 31.32); return fract((p.x + p.y) * p.z); }
float noise(vec3 x) {
  vec3 i = floor(x), f = fract(x); f = f * f * (3.0 - 2.0 * f);
  return mix(mix(mix(h31(i), h31(i + vec3(1,0,0)), f.x), mix(h31(i + vec3(0,1,0)), h31(i + vec3(1,1,0)), f.x), f.y),
             mix(mix(h31(i + vec3(0,0,1)), h31(i + vec3(1,0,1)), f.x), mix(h31(i + vec3(0,1,1)), h31(i + vec3(1,1,1)), f.x), f.y), f.z);
}
void main() {
  ivec2 px = ivec2(gl_FragCoord.xy) - uOrigin;
  if (uStage == 1) {
    FragColor = texture(uMist, min((vec2(px) + 0.5) / uView.xy * uMistShare, uMistShare - 0.6 / vec2(textureSize(uMist, 0))));
    gl_FragDepth = 1.0;
    return;
  }
  vec2 uv = (vec2(px) + 0.5) / uView.xy * uShare, lim = uShare - 0.6 / vec2(textureSize(uAlbedo, 0));
  float z = texture(uDepth, min(uv, lim)).r, cover = 1.0;
  {                                                    // its outline, smooth although the picture is small
    vec4 g = textureGather(uDepth, min(uv, lim));
    vec4 on = step(1e-30, g);
    if (on != vec4(1.0)) {
      vec2 f = fract(min(uv, lim) * vec2(textureSize(uDepth, 0)) - 0.5);
      cover = smoothstep(0.2, 0.8, mix(mix(on.w, on.z, f.x), mix(on.x, on.y, f.x), f.y));
      if (cover > 0.0) z = max(max(g.x, g.y), max(g.z, g.w));
      else z = 0.0;
    }
  }
  if (cover < 1.0) {
    // A gap with matter on both sides of it is closed with what is round it.
    float r = min(1.5 * uSpacing / (uPix * max(-uMid[0].z, 0.3)), 0.12 * uView.y), best = 0.0;
    int pairs = 0; vec2 was = uv;
    for (int i = 0; i < 4; ++i) {
      float th = (float(i) + 0.5) * 0.7853982;
      vec2 o = vec2(cos(th), sin(th)) * r / uView.xy * uShare;
      vec2 u0 = clamp(uv + o, vec2(0.0), lim), u1 = clamp(uv - o, vec2(0.0), lim);
      float z0 = texture(uDepth, u0).r, z1 = texture(uDepth, u1).r;
      if (z0 > 0.0 && z1 > 0.0) ++pairs;
      for (int k = 2; k > 0; --k) {                    // the nearest there is
        vec2 a0 = clamp(uv + o * float(k) * 0.33, vec2(0.0), lim), a1 = clamp(uv - o * float(k) * 0.33, vec2(0.0), lim);
        if (texture(uDepth, a0).r > 0.0) { z0 = texture(uDepth, a0).r; u0 = a0; }
        if (texture(uDepth, a1).r > 0.0) { z1 = texture(uDepth, a1).r; u1 = a1; }
      }
      if (z0 > 0.0 && (best == 0.0 || z0 < best)) { best = z0; uv = u0; }
      if (z1 > 0.0 && (best == 0.0 || z1 < best)) { best = z1; uv = u1; }
    }
    if (pairs >= 3) { cover = 1.0; if (z <= 0.0) z = best; else uv = was; }
    else if (z <= 0.0) discard;
    else uv = was;
  }
  vec4 a = texture(uAlbedo, min(uv, lim));
  if (a.a <= 1e-5) discard;
  vec4 pl = texture(uPlace, min(uv, lim)) / a.a;
  float away = uBack.y / (z + uBack.x) * uBack.z * uPix;      // a pixel there, planet radii
  uv = min(uv, lim);
  vec4 n = texture(uNormal, uv);
  // Torn matter runs together: its colour, facing and heat are taken from
  // round about, so no single piece can be made out from close by.
  float other = smoothstep(1.15, 2.85, pl.x), all = 1.0;                  // how much of it is the second planet
  float melt = 1.0 - smoothstep(0.75, 0.995, abs(pl.a)), wide = min(0.85 * uSpacing / away, 0.10 * uView.y);
  float torn = melt;
  if (melt < 0.99 && wide > 2.0 && uSince > 0.0) {     // also whole ground that has torn matter beside it, or the line between stays
    float by = 0.0;
    for (int i = 0; i < 6; ++i) {
      float th = float(i) * 1.0471976 + 0.4;
      vec2  u = clamp(uv + vec2(cos(th), sin(th)) * ((i & 1) == 0 ? 0.45 : 0.9) * wide / uView.xy * uShare, vec2(0.0), lim);
      vec4  p1 = texture(uPlace, u);
      float w1 = texture(uAlbedo, u).a;
      if (w1 > 1e-5) by += 1.0 - smoothstep(0.75, 0.995, abs(p1.a) / w1);
    }
    melt = max(melt, min(by / 2.5, 1.0));
  }
  if (melt > 0.01 && wide > 2.0) {
    vec4  a0 = a, n0 = n; float other0 = other, jump = 0.0, empty = 0.0;
    float spin = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715)))) * 2.3999632;      // or the edge of a thing is seen again at every tap
    a = n = vec4(0.0); other = all = 0.0;
    for (int i = 0; i < 8; ++i) {
      float r = sqrt((float(i) + 0.5) / 8.0), th = float(i) * 2.3999632 + spin;
      vec2  u = clamp(uv + vec2(cos(th), sin(th)) * r * wide * melt / uView.xy * uShare, vec2(0.0), lim);
      float z1 = texture(uDepth, u).r;
      if (z1 <= 0.0) { empty += 1.0; continue; }
      // not from what lies well in front or behind
      float apart = abs(uBack.y / (z1 + uBack.x) - uBack.y / (z + uBack.x)) * uBack.z / uSpacing;
      float k = (1.0 - 0.6 * r * r) / (1.0 + 0.02 * apart * apart);
      jump += smoothstep(0.8, 3.0, apart);
      a += texture(uAlbedo, u) * k; n += texture(uNormal, u) * k;
      vec4 p1 = texture(uPlace, u);
      other += smoothstep(1.15, 2.85, p1.x / max(texture(uAlbedo, u).a, 1e-5)) * k; all += k;
    }
    // What is here counts most, or its folds are wiped out; not at the edge of
    // something in front, which is to melt into what is behind.
    float own = mix(3.0, 0.3, smoothstep(0.0, 3.0, jump)), hold = mix(3.0, 1.0, smoothstep(0.0, 3.0, jump));
    n.a = n.a + n0.a * own * hold; n.a *= (all + own) / (all + own * hold);      // heat less so: what glows between the dark is to be seen
    a += a0 * own; n.xyz += n0.xyz * own; other += other0 * own; all += own;
    // Against the sky it thins out into its own dust.
    cover *= 1.0 - 0.92 * torn * smoothstep(0.3, 4.3, empty);
  }
  gl_FragDepth = z;
  vec3 albedo = a.rgb / a.a, broken = albedo;
  float T = n.a / a.a * 1000.0;
  vec3 N = normalize(n.xyz + 1e-6);
  vec3 V = -normalize(vec3(((vec2(px) + 0.5) / uView.xy * 2.0 - 1.0) / uView.zw, -1.0));
  float dist = uBack.y / (z + uBack.x) * uBack.z;             // along the view, planet radii
  vec3  P = -V * (dist / V.z);

  // ── The ground the shock has been through ─────────────────────────────────
  bool  second = pl.a < 0.0;
  vec3  at = pl.xyz - vec3(second ? 4.0 : 0.0, 0.0, 0.0);
  int   body = second ? 1 : 0;
  other /= all;
  float mixed = 4.0 * other * (1.0 - other);      // both planets in one pixel
  float solid = smoothstep(0.40, 0.98, abs(pl.a)) * smoothstep(0.90, 0.97, length(at)) * (1.0 - smoothstep(1.04, 1.12, length(at))) * (1.0 - mixed);
  float hotHere = 0.0, rough = 0.0;
  float pixHere = uPix * dist / (body == 0 ? uRadius.x : uRadius.y);
  if (solid > 0.01 && (body == 0 ? uHasTex.x : uHasTex.y) > 0.0) {       // unbroken ground: its picture, as sharp as the view
    vec3 sk = shockAt(at, body), dir = normalize(at);
    float bare = sk.x > 0.0 ? 0.92 * smoothstep(0.05, 0.40, sk.y) * smoothstep(0.0, 0.15, sk.x) * smoothstep(0.05, 0.9, sk.x) : 0.0;
    vec2 tu = vec2(atan(dir.z, dir.x) / 6.2831853, acos(clamp(dir.y, -1.0, 1.0)) / 3.14159265);
    if (tu.x < 0.0) tu.x += 1.0;
    float lod = max(log2(max(float(body == 0 ? textureSize(uTex0, 0).y : textureSize(uTex1, 0).y) * pixHere / 3.14159265, 1e-4)), 0.0);
    vec3 skin = body == 0 ? textureLod(uTex0, tu, lod).rgb : textureLod(uTex1, tu, lod).rgb;
    float lum = dot(skin, vec3(0.299, 0.587, 0.114));
    skin *= mix(1.0, 0.32, smoothstep(0.02, 0.14, skin.b - max(skin.r, skin.g)) * (1.0 - smoothstep(0.32, 0.60, lum)));
    albedo = mix(albedo, skin, solid * (1.0 - bare));
  }
  if (uSince > 0.0 && solid > 0.01) {
    vec3  s = shockAt(at, body);
    float Rb = body == 0 ? uRadius.x : uRadius.y, px = uPix * dist / Rb;
    if (s.x > 0.0) {
      float n = noise(at * 9.0) * 0.5 + noise(at * 21.0 + 5.0) * 0.3 + noise(at * 53.0 + 9.0) * 0.2;
      float hurt = smoothstep(0.10, 0.62, s.y) * smoothstep(0.0, 0.10, s.x);
      float blue = albedo.b - max(albedo.r, albedo.g);
      float sea = smoothstep(0.10, 0.40, blue / max(albedo.b, 1e-3));
      float land = 1.0 - sea * exp(-1.6 * hurt * s.x);           // where the sea has been thrown off
      vec3  rubble = mix(broken, vec3(0.235, 0.175, 0.140), 0.85 * hurt) * vec3(0.86, 0.90, 0.95) * (1.15 - 0.55 * n);      // of the same colour as what has been torn, or the two never meet
      albedo = mix(albedo, rubble, solid * hurt * land * smoothstep(0.0, 0.5, n + 0.25 * hurt));
      rough = solid * hurt * land;
      // Dust over the land and spray over the sea, thickest just behind the front.
      float veil = exp(-s.x * 2.2) * smoothstep(0.0, 0.05, s.x) * smoothstep(0.10, 0.60, s.y);
      veil *= smoothstep(0.10, 0.75, n + 0.45 * exp(-s.x * 6.0));
      albedo = mix(albedo, mix(vec3(0.50, 0.42, 0.34), vec3(0.78, 0.80, 0.82), sea), solid * veil * 0.80);
      // What lies under it shines through where it was struck hardest.
      float near = smoothstep(0.62, 1.0, s.y) * exp(-s.x / 8.0);
      hotHere = solid * near * (900.0 + 2600.0 * smoothstep(0.35, 0.75, n));
      // The front is a wall of ground: lit on one side, dark on the other.
      float e = 0.02;
      float slope = (shockLift(s + vec3(0.0, 0.0, -e)) - shockLift(s)) / e;
      vec3  run = P - uMid[body]; run = normalize(run - normalize(uFlash - uMid[body]) * dot(run, normalize(uFlash - uMid[body])) + 1e-6);
      run = normalize(run - N * dot(run, N) + 1e-6);
      N = normalize(N - run * slope * 0.10 * solid);
    }
  }
  T = max(T, hotHere);
  // Broken ground is grainy down to the pixel, fixed in the ground. Torn matter
  // is not: it stretches, and anything drawn on it would smear into threads.
  if (rough > 0.02) {
    float l = log2(0.28 / max(pixHere, 1e-7)), l0 = floor(l), m = smoothstep(0.0, 1.0, l - l0), f = exp2(l0);
    float fine = mix(noise(at * f + l0 * 7.3), noise(at * f * 2.0 + (l0 + 1.0) * 7.3), m);
    float soft = mix(noise(at * f * 0.25 + l0 * 3.1), noise(at * f * 0.5 + (l0 + 1.0) * 3.1), m);
    albedo *= mix(1.0, 0.60 + 0.45 * soft + 0.35 * fine, rough);
  }
  float fresh = uSince > 0.0 ? exp(-uSince / 1.3) : 0.0;
  mixed *= mixed;
  T = mix(T, max(T, 5900.0), mixed * clamp(fresh * 1.6, 0.0, 1.0));            // the line they meet along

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
    float f = max(dot(N, L) / sqrt(d2 + 1e-4) * 0.8 + 0.2, 0.0) / (0.25 + d2 * 3.0);
    c += albedo * vec3(1.0, 0.62, 0.28) * f * 0.55 * fresh * smoothstep(0.0, 0.06, uSince);
  }
  // Liquid: thin at its edge, where it is seen through to the heat behind.
  float rim = pow(1.0 - NdV, 4.0) * torn * smoothstep(1250.0, 2800.0, T);
  c += glow(T) + vec3(1.0, 0.70, 0.42) * 0.55 * rim;
  FragColor = vec4((uRealistic != 0 ? c : min(c, vec3(1.0))) * cover, cover);
}
