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
uniform sampler2D uFar;       // half the size: is there matter, and how far off times that
uniform vec2  uMistShare;
uniform sampler2D uBlank0, uBlank1;   // what has fallen back (collision.cpp fallout): two recorded frames
uniform float uBlankOn, uBlankMix;
uniform vec3  uRock[2];               // each planet's rock
uniform vec4  uCloudP[4];             // each planet's clouds: (P0, P1) of the first, then the second
uniform vec3  uPlanetCol[2];
#include "collision_light.glsl"
#include "collision_shock.glsl"
#include "clouds_common.glsl"

float h31(vec3 p) { p = fract(p * 0.1031); p += dot(p, p.zyx + 31.32); return fract((p.x + p.y) * p.z); }
float noise(vec3 x) {
  vec3 i = floor(x), f = fract(x); f = f * f * (3.0 - 2.0 * f);
  return mix(mix(mix(h31(i), h31(i + vec3(1,0,0)), f.x), mix(h31(i + vec3(0,1,0)), h31(i + vec3(1,1,0)), f.x), f.y),
             mix(mix(h31(i + vec3(0,0,1)), h31(i + vec3(1,0,1)), f.x), mix(h31(i + vec3(0,1,1)), h31(i + vec3(1,1,1)), f.x), f.y), f.z);
}
void main() {
  if (uStage == 2) {
    vec4 g = textureGather(uDepth, gl_FragCoord.xy * 2.0 / vec2(textureSize(uDepth, 0))), on = step(1e-30, g);
    FragColor = vec4(dot(on, vec4(0.25)), dot(on * min(uBack.y / (g + uBack.x) * uBack.z, 400.0), vec4(0.25)), 0.0, 1.0);
    gl_FragDepth = 1.0;
    return;
  }
  ivec2 px = ivec2(gl_FragCoord.xy) - uOrigin;
  if (uStage == 1) {
    FragColor = texture(uMist, min((vec2(px) + 0.5) / uView.xy * uMistShare, uMistShare - 0.6 / vec2(textureSize(uMist, 0))));
    gl_FragDepth = 1.0;
    return;
  }
  vec2 uv = (vec2(px) + 0.5) / uView.xy * uShare, lim = uShare - 0.6 / vec2(textureSize(uAlbedo, 0));
  float z = textureLod(uDepth, min(uv, lim), 0.0).r, cover = 1.0;
  {                                                    // its outline, smooth although the picture is small
    vec4 g = textureGather(uDepth, min(uv, lim));
    vec4 on = step(1e-30, g);
    if (on != vec4(1.0)) {
      // Smooth by a curve over 4 x 4 texels, or the small picture shows as steps.
      vec2 ts = vec2(textureSize(uDepth, 0)), q = min(uv, lim) * ts - 0.5, i0 = floor(q), f = q - i0;
      vec4 wx = vec4(pow(1.0 - f.x, 3.0), 3.0*f.x*f.x*f.x - 6.0*f.x*f.x + 4.0, -3.0*f.x*f.x*f.x + 3.0*f.x*f.x + 3.0*f.x + 1.0, f.x*f.x*f.x) / 6.0;
      vec4 wy = vec4(pow(1.0 - f.y, 3.0), 3.0*f.y*f.y*f.y - 6.0*f.y*f.y + 4.0, -3.0*f.y*f.y*f.y + 3.0*f.y*f.y + 3.0*f.y + 1.0, f.y*f.y*f.y) / 6.0;
      vec4 g0 = step(1e-30, textureGather(uDepth, (i0 + vec2(0.0, 0.0)) / ts)), g1 = step(1e-30, textureGather(uDepth, (i0 + vec2(2.0, 0.0)) / ts));
      vec4 g2 = step(1e-30, textureGather(uDepth, (i0 + vec2(0.0, 2.0)) / ts)), g3 = step(1e-30, textureGather(uDepth, (i0 + vec2(2.0, 2.0)) / ts));
      // a gather is (0,1) (1,1) (1,0) (0,0) of the 2 x 2 at its lower left
      float sm = wy.x * dot(wx, vec4(g0.w, g0.z, g1.w, g1.z)) + wy.y * dot(wx, vec4(g0.x, g0.y, g1.x, g1.y))
               + wy.z * dot(wx, vec4(g2.w, g2.z, g3.w, g3.z)) + wy.w * dot(wx, vec4(g2.x, g2.y, g3.x, g3.y));
      cover = smoothstep(0.25, 0.75, sm);
      if (cover > 0.0) z = max(max(g.x, g.y), max(g.z, g.w));
      else z = 0.0;
    }
  }
  if (cover < 1.0) {
    // A gap with matter on both sides of it is closed with what is round it.
    float r = min(1.5 * uSpacing / (uPix * max(-uMid[0].z, 0.3)), 0.30 * uView.y), best = 0.0;
    int pairs = 0; vec2 was = uv;
    for (int i = 0; i < 4; ++i) {
      float th = (float(i) + 0.5) * 0.7853982;
      vec2 o = vec2(cos(th), sin(th)) * r / uView.xy * uShare;
      vec2 u0 = clamp(uv + o, vec2(0.0), lim), u1 = clamp(uv - o, vec2(0.0), lim);
      float z0 = textureLod(uDepth, u0, 0.0).r, z1 = textureLod(uDepth, u1, 0.0).r;
      if (z0 > 0.0 && z1 > 0.0) ++pairs;
      for (int k = 2; k > 0; --k) {                    // the nearest there is
        vec2 a0 = clamp(uv + o * float(k) * 0.33, vec2(0.0), lim), a1 = clamp(uv - o * float(k) * 0.33, vec2(0.0), lim);
        if (textureLod(uDepth, a0, 0.0).r > 0.0) { z0 = textureLod(uDepth, a0, 0.0).r; u0 = a0; }
        if (textureLod(uDepth, a1, 0.0).r > 0.0) { z1 = textureLod(uDepth, a1, 0.0).r; u1 = a1; }
      }
      if (z0 > 0.0 && (best == 0.0 || z0 < best)) { best = z0; uv = u0; }
      if (z1 > 0.0 && (best == 0.0 || z1 < best)) { best = z1; uv = u1; }
    }
    if (pairs >= 3) { cover = 1.0; if (z <= 0.0) z = best; else uv = was; }
    else if (z <= 0.0) discard;
    else uv = was;
  }
  vec4 a = textureLod(uAlbedo, min(uv, lim), 0.0);
  if (a.a <= 1e-5) discard;
  vec4 pl = textureLod(uPlace, min(uv, lim), 0.0) / a.a;
  float away = uBack.y / (z + uBack.x) * uBack.z * uPix;      // a pixel there, planet radii
  uv = min(uv, lim);
  vec4 n = textureLod(uNormal, uv, 0.0);
  {
    // Where a near piece lies over matter further back, its edge is taken from
    // a curve over 4 x 4 texels too: enlarged texel by texel it shows as steps.
    vec4 g = textureGather(uDepth, uv);
    float lo = min(min(g.x, g.y), min(g.z, g.w)), hi = max(max(g.x, g.y), max(g.z, g.w));
    if (lo <= 0.0 || hi > 1.02 * lo) {
      vec2 ts = vec2(textureSize(uAlbedo, 0)), q = uv * ts - 0.5, i0 = floor(q), f = q - i0;
      vec4 wx = vec4(pow(1.0 - f.x, 3.0), 3.0*f.x*f.x*f.x - 6.0*f.x*f.x + 4.0, -3.0*f.x*f.x*f.x + 3.0*f.x*f.x + 3.0*f.x + 1.0, f.x*f.x*f.x) / 6.0;
      vec4 wy = vec4(pow(1.0 - f.y, 3.0), 3.0*f.y*f.y*f.y - 6.0*f.y*f.y + 4.0, -3.0*f.y*f.y*f.y + 3.0*f.y*f.y + 3.0*f.y + 1.0, f.y*f.y*f.y) / 6.0;
      vec2 g0 = vec2(wx.x + wx.y, wy.x + wy.y), g1 = vec2(wx.z + wx.w, wy.z + wy.w);
      vec2 p0 = (i0 + vec2(wx.y, wy.y) / g0 - 0.5) / ts, p1 = (i0 + vec2(wx.w, wy.w) / g1 + 1.5) / ts;
      p0 = min(p0, lim); p1 = min(p1, lim);
      vec4 ab = g0.y * (g0.x * textureLod(uAlbedo, p0, 0.0) + g1.x * textureLod(uAlbedo, vec2(p1.x, p0.y), 0.0))
              + g1.y * (g0.x * textureLod(uAlbedo, vec2(p0.x, p1.y), 0.0) + g1.x * textureLod(uAlbedo, p1, 0.0));
      vec4 nb = g0.y * (g0.x * textureLod(uNormal, p0, 0.0) + g1.x * textureLod(uNormal, vec2(p1.x, p0.y), 0.0))
              + g1.y * (g0.x * textureLod(uNormal, vec2(p0.x, p1.y), 0.0) + g1.x * textureLod(uNormal, p1, 0.0));
      if (ab.a > 1e-5) { a = ab; n = nb; }
    }
  }
  // Torn matter runs together: its colour, facing and heat are taken from
  // round about, so no single piece can be made out from close by.
  float other = smoothstep(1.15, 2.85, pl.x), all = 1.0;                  // how much of it is the second planet
  float melt = 1.0 - smoothstep(0.75, 0.995, abs(pl.a)), wide = min(0.85 * uSpacing / away, 0.26 * uView.y);
  bool  second = pl.a < 0.0;
  int   body = second ? 1 : 0;
  vec3  at = pl.xyz - vec3(second ? 4.0 : 0.0, 0.0, 0.0);
  float torn = melt, ragged = melt, texel = uShare.y * float(textureSize(uAlbedo, 0).y) / uView.y;
  if (uSince > 0.0) { vec3 s0 = shockAt(at, body); ragged = max(ragged, smoothstep(0.015, 0.12, s0.y) * smoothstep(0.0, 0.4, s0.x)); }
  if (melt < 0.99 && wide > 2.0 && uSince > 0.0) {     // also whole ground that has torn matter beside it, or the line between stays
    float by = 0.0, lod = log2(max(wide * texel * 0.7, 1.0));
    vec2  lim1 = uShare - 0.5 * exp2(lod) / vec2(textureSize(uAlbedo, 0));
    for (int i = 0; i < 4; ++i) {
      float th = float(i) * 1.5707963 + 0.4;
      vec2  u = clamp(uv + vec2(cos(th), sin(th)) * 0.6 * wide / uView.xy * uShare, uShare - lim1, lim1);
      by += 1.0 - smoothstep(0.75, 0.995, abs(textureLod(uPlace, u, lod).a) / max(textureLod(uAlbedo, u, lod).a, 1e-5));
    }
    melt = max(melt, min(by / 2.0, 1.0));
  }
  // Against the sky broken ground thins out into its own dust: what stands out
  // from the rest first, so no piece is seen for what it is.
  if (ragged > 0.01) {
    float far = min(1.15 * uSpacing / away, 0.26 * uView.y), full = 0.0, lod = log2(max(far * texel * 0.5, 1.0));
    if (far > 1.5) {
      vec2 lim1 = uShare - 0.5 * exp2(lod) / vec2(textureSize(uFar, 0));
      for (int i = 0; i < 6; ++i) {
        float th = float(i) * 1.0471976 + 0.2;
        full += textureLod(uFar, clamp(uv + vec2(cos(th), sin(th)) * 0.6 * far / uView.xy * uShare, uShare - lim1, lim1), lod).r;
      }
      full = 1.0 - full / 6.0;
      if (full > 0.02) full += 0.24 * (noise(at * 11.0) * 0.6 + noise(at * 27.0 + 3.0) * 0.4 - 0.5);
      cover *= 1.0 - ragged * smoothstep(0.04, 0.62, full);
      if (cover < 0.004) discard;
    }
  }
  if (melt > 0.01 && wide > 2.0) {
    vec4  a0 = a, n0 = n; float other0 = other, jump = 0.0;
    float here = uBack.y / (z + uBack.x) * uBack.z;
    float lod = log2(max(wide * melt * texel * 0.55, 1.0));
    vec2  lim1 = uShare - 0.5 * exp2(lod) / vec2(textureSize(uAlbedo, 0));
    a = n = vec4(0.0); other = all = 0.0;
    for (int i = 0; i < 8; ++i) {
      float r = sqrt((float(i) + 0.5) / 8.0), th = float(i) * 2.3999632;
      vec2  u = clamp(uv + vec2(cos(th), sin(th)) * r * wide * melt / uView.xy * uShare, uShare - lim1, lim1);
      vec2  f1 = textureLod(uFar, u, max(lod - 1.0, 0.0)).rg;
      // not from what lies well in front or behind
      float apart = f1.x > 0.02 ? abs(f1.y / f1.x - here) / uSpacing : 0.0;
      float k = (1.0 - 0.6 * r * r) / (1.0 + 0.02 * apart * apart);
      jump += smoothstep(0.8, 3.0, apart);
      vec4 a1 = textureLod(uAlbedo, u, lod);
      a += a1 * k; n += textureLod(uNormal, u, lod) * k;
      other += smoothstep(1.15, 2.85, textureLod(uPlace, u, lod).x / max(a1.a, 1e-5)) * k; all += k;
    }
    // What is here counts most, or its folds are wiped out; not at the edge of
    // something in front, which is to melt into what is behind.
    float own = mix(3.0, 0.3, smoothstep(0.0, 3.0, jump)), hold = mix(3.0, 1.0, smoothstep(0.0, 3.0, jump));
    n.a = n.a + n0.a * own * hold; n.a *= (all + own) / (all + own * hold);      // heat less so: what glows between the dark is to be seen
    a += a0 * own; n.xyz += n0.xyz * own; other += other0 * own; all += own;
  }
  gl_FragDepth = z;
  vec3 albedo = a.rgb / a.a, broken = albedo;
  float T = n.a / a.a * 1000.0;
  vec3 N = normalize(n.xyz + 1e-6);
  vec3 V = -normalize(vec3(((vec2(px) + 0.5) / uView.xy * 2.0 - 1.0) / uView.zw, -1.0));
  float dist = uBack.y / (z + uBack.x) * uBack.z;             // along the view, planet radii
  vec3  P = -V * (dist / V.z);

  // ── The ground the shock has been through ─────────────────────────────────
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
  // ── What has come back down ───────────────────────────────────────────────
  // Thrown-out matter falls back over the whole planet as a thin coat of its
  // rock (the other planet's where it came from there). Thin against the
  // planet: it follows the ground and lets its light and dark show through,
  // and adds no glow of its own (the matter's own heat is drawn already).
  // Sea under it boils off where the ground is hot.
  if (uBlankOn > 0.0 && solid > 0.01) {
    vec3 dir = normalize(at);
    vec2 bu = vec2(atan(dir.z, dir.x) / 6.2831853, acos(clamp(dir.y, -1.0, 1.0)) / 3.14159265);
    bu.y = (clamp(bu.y, 0.5 / 64.0, 1.0 - 0.5 / 64.0) + float(body)) * 0.5;
    vec4 bk = mix(texture(uBlank0, bu), texture(uBlank1, bu), uBlankMix);
    if (bk.r > 0.0) {
      float thick = pow(10.0, bk.r * 9.0 - 3.0);
      float cov = 0.85 * (1.0 - exp(-thick / 0.05));
      vec3  rock = mix(uRock[body], uRock[1 - body], bk.b);
      float lum = dot(albedo, vec3(0.299, 0.587, 0.114)), rl = max(dot(rock, vec3(0.299, 0.587, 0.114)), 1e-3);
      vec3  coat = rock * clamp(0.45 + 0.9 * lum / rl, 0.3, 1.6);      // its rock, lit and shaded as the ground under it is
      float blue = albedo.b - max(albedo.r, albedo.g);
      float sea = smoothstep(0.10, 0.40, blue / max(albedo.b, 1e-3));
      float steam = sea * cov * smoothstep(380.0, 900.0, max(T, hotHere)) * 0.5;
      albedo = mix(albedo, coat, solid * cov);
      albedo = mix(albedo, vec3(0.80, 0.81, 0.83), solid * steam);
    }
  }
  T = max(T, hotHere);
  // ── Its clouds ─────────────────────────────────────────────────────────────
  // The deck the planet was drawn with, over ground that is still whole. The
  // shock clears it as it clears the air (atmosphereFrag): where the front
  // has come by, with a ragged edge. Lit below exactly as defaultFrag lights it.
  vec4  cP0 = uCloudP[body * 2], cP1 = uCloudP[body * 2 + 1];
  vec3  cDir = normalize(at);
  float cloudCov = 0.0;
  if (uRealistic != 0 && cP0.x > 0.001 && solid > 0.01) {
    cloudCov = cloudField(cDir, cP0, cP1) * solid;
    if (uSince > 0.0 && cloudCov > 0.002) {
      vec3 s = shockAt(at, body);
      float n = noise(at * 7.0) * 0.6 + noise(at * 19.0 + 4.0) * 0.4;
      cloudCov *= 1.0 - smoothstep(-0.02, 0.04, s.x + 0.05 * (n - 0.5)) * smoothstep(0.10, 0.30, s.y + 0.04 * (n - 0.5));      // only where it is still strong
    }
    T *= 1.0 - 0.7 * cloudCov;                         // heat under it is seen through it, dimmed
  }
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
  vec3 c = (Lo + albedo * glowOn(P, N) + albedo * 0.015 * smoothstep(-0.10, 0.12, day) * level) * mix(0.5, 1.0, smoothstep(0.0, 0.35, NdV));
  if (cloudCov > 0.002) {
    // As defaultFrag: the sphere's own normal for the terminator, the deck's
    // pseudo-normal for its light, its self-shadow and the sunset band, and
    // the ground under it shaded.
    vec3  geoN = normalize(P - uMid[body]);
    float cd = cloudCov / max(solid, 1e-3);
    vec3  base = mix(uPlanetCol[body] * cloudBandTone(cDir, cP0), vec3(1.0), cP1.z);
    vec3  Ncw = normalize(geoN + (cloudPseudoNormal(cDir, cd, cP0, cP1) - cDir));
    float dayMax = -1.0;
    vec3  cLo = vec3(0.0);
    if (uLightCount == 0) {
      vec3 L = normalize(uViewRot * vec3(0.0, 1.0, 1.0));
      dayMax = dot(geoN, L); cLo = base * max(dot(Ncw, L), 0.0);
    }
    for (int i = 0; i < min(uLightCount, 8); ++i) {
      vec3 L = uViewRot * uLightDir[i];
      dayMax = max(dayMax, dot(geoN, L));
      cLo += base * uLightCol[i] * max(dot(Ncw, L), 0.0);
    }
    float gDay = smoothstep(-0.10, 0.12, dayMax);
    float band = exp(-pow(dayMax * 6.0, 2.0)) * gDay;
    float selfSh = cloudField(normalize(cDir * 0.985 + vec3(0.0, 0.12, 0.0)), cP0, cP1);
    cLo *= mix(1.0, 0.55, clamp(selfSh - cd, 0.0, 1.0) * 2.0);
    cLo *= mix(vec3(1.0), vec3(1.0, 0.55, 0.28), band * 0.7);
    float dayC = smoothstep(-0.10 - cP1.y * 3.0, 0.12, dayMax);
    float limb = mix(0.5, 1.0, smoothstep(0.0, 0.35, max(dot(geoN, V), 1e-3)));
    c *= mix(1.0, 0.55, cloudCov * 0.8 * gDay);
    c = mix(c, cLo * dayC * limb, cloudCov);
  }
  // The glare of the contact on everything round it.
  if (fresh > 0.01) {
    vec3  L = uFlash - P;
    float d2 = dot(L, L);
    float f = max(dot(N, L) / sqrt(d2 + 1e-4) * 0.8 + 0.2, 0.0) / (0.25 + d2 * 3.0);
    c += albedo * vec3(1.0, 0.62, 0.28) * f * 0.55 * fresh * smoothstep(0.0, 0.06, uSince) * glowLight(5900.0) * 0.04 * uHotGain;      // a patch at the heat of the Sun, seen from close by
  }
  // Liquid: thin at its edge, where it is seen through to the heat behind.
  float rim = pow(1.0 - NdV, 4.0) * torn * smoothstep(1250.0, 2800.0, T);
  c += glow(T) + vec3(1.0, 0.70, 0.42) * 0.3 * rim * glowLight(T) * uHotGain;
  FragColor = vec4((uRealistic != 0 ? c : min(c, vec3(1.0))) * cover, cover);
}
