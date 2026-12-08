#version 460 core
// ─── The ground at a landing site ───────────────────────────────────────────
// What the ground is made of at each point is read from the same terrain data
// that shaped it: bare rock where it is steep, sediment where material was
// dropped, gravel where water ran. Everything finer than the height maps
// (ripples, grains, pebbles) is made here, faded out as it shrinks below a
// pixel.
in vec2  vSite;
in vec3  vRel;
in float vHeight;
layout (location = 0) out vec4 oColor;
layout (location = 1) out vec4 oDist;

#include "land_common.glsl"
#include "land_sample.glsl"
#include "land_light.glsl"

uniform vec3  uP0, uE, uNn;       // site frame in the planet's own space
uniform sampler2D uPlanetTex;     // the globe's colour map
uniform int   uHasPlanetTex;
uniform vec3  uPlanetColor;
uniform vec4  uGround;            // erosion, sediment, rocks, has air
uniform vec3  uColIce, uColLiquid;
uniform float uIce;               // how icy this latitude is, 0..1
uniform vec3  uSkyHorizon, uSkyZenith;
uniform float uLunar;
uniform float uDebug;

vec3 planetColour(vec2 xz) {
  if (uHasPlanetTex == 0) return uPlanetColor;
  vec3 d = normalize(uP0 + (uE * xz.x - uNn * xz.y) / uRadiusM);
  float u = atan(d.z, d.x) / 6.2831853;
  if (u < 0.0) u += 1.0;
  float v = acos(clamp(d.y, -1.0, 1.0)) / 3.14159265;
  return textureLod(uPlanetTex, vec2(u, v), 0.0).rgb;
}

// Pebbles: one stone per cell of a jittered grid, each a low dome. Returns the
// height in metres; id picks the stone's own shade.
float pebbles(vec2 p, float cell, float dens, out float id, out float edge) {
  vec2 q = p / cell;
  vec2 b = floor(q);
  float best = 0.0; id = 0.0; edge = 0.0;
  for (int j = -1; j <= 1; ++j)
  for (int i = -1; i <= 1; ++i) {
    vec2 c = b + vec2(i, j);
    float hsh = h12(c + 0.37);
    if (hsh > dens) continue;
    vec2  o  = c + 0.5 + (h22(c) - 0.5) * 0.7;
    float r  = 0.16 + 0.30 * h12(c + 4.1);
    vec2  dv = q - o;
    // squash each stone along its own axis so they are not all round
    float an = 6.2831853 * h12(c + 8.3);
    vec2  ax = vec2(cos(an), sin(an));
    dv = dv + ax * dot(dv, ax) * (0.2 + 0.9 * h12(c + 2.9));
    float d  = length(dv) / r;
    if (d < 1.0) {
      float hgt = sqrt(1.0 - d * d) * r * cell * (0.35 + 0.5 * h12(c + 6.6));
      if (hgt > best) { best = hgt; id = h12(c + 1.9); edge = d; }
    }
  }
  return best;
}

struct Micro { float h; float stone; float stoneId; float ripple; };

// Height of everything smaller than a height-map texel, at one point.
Micro micro(vec2 p, float fw, float sand, float gravel, float rock) {
  Micro m; m.h = 0.0; m.stone = 0.0; m.stoneId = 0.0; m.ripple = 0.0;
  // sand ripples, a few centimetres high, bent by a slow warp
  float kr = smoothstep(0.10, 0.03, fw) * sand;
  if (uGround.w < 0.5 && uGround.x < 0.3) kr = 0.0;      // ripples need wind
  if (kr > 0.01) {
    vec2  w  = p + 0.25 * vec2(gnoise(p * 0.6), gnoise(p * 0.6 + 7.1));
    float ph = dot(w, vec2(0.83, 0.55)) * 6.2831853 / 0.11;
    float r  = sin(ph + 2.2 * gnoise(p * 1.7));
    r = 0.5 + 0.5 * r; r = r * r * (3.0 - 2.0 * r);
    float patchy = smoothstep(-0.05, 0.25, gnoise(p * 0.21 + 3.3));
    m.ripple = r * patchy * kr;
    m.h += 0.012 * m.ripple;
  }
  // lumps and grain
  m.h += 0.016 * gnoise(p * 2.1 + 11.0) * smoothstep(0.5, 0.15, fw) * (0.4 + rock);
  m.h += 0.010 * gnoise(p * 9.0 + 3.0)  * smoothstep(0.12, 0.04, fw);
  m.h += 0.003 * gnoise(p * 41.0)       * smoothstep(0.03, 0.01, fw);
  // cracks in bare rock: thin dark lines where two noise fields cross zero
  if (rock > 0.05) {
    float c1 = abs(gnoise(p * 1.3 + 5.0) + 0.5 * gnoise(p * 3.1));
    m.h -= 0.05 * rock * smoothstep(0.05, 0.0, c1) * smoothstep(0.4, 0.1, fw);
    m.h += 0.04 * rock * gfbm(p * 4.0, 3) * smoothstep(0.25, 0.06, fw);
  }
  // stones, three sizes
  float id, ed, hs;
  float gd = clamp(gravel, 0.0, 1.0);
  if (fw < 0.02) { hs = pebbles(p + 9.1, 0.035, gd * 0.5 + 0.05, id, ed) * smoothstep(0.02, 0.007, fw);
                   if (hs > m.stone) { m.stone = hs; m.stoneId = id; } }
  m.h += m.stone;
  return m;
}

void main() {
  initSeed();
  float dist = length(vRel);
  vec2  xz   = vSite;
  float fw   = max(length(dFdx(xz)), length(dFdy(xz)));
  fw = clamp(fw, 1e-4, 1e5);

  int l; float fade, lod;
  levelFor(xz, fw, l, fade, lod);
  vec3 uv0 = levelUV(xz, l);
  vec4 A = textureLod(uLA, uv0, lod);
  vec4 N = textureLod(uLN, uv0, lod);
  float S = textureLod(uLS, uv0, lod).r;
  if (fade > 0.0) {
    vec3 uv1 = levelUV(xz, l + 1);
    float l1 = max(lod - 2.0, 0.0);
    A = mix(A, textureLod(uLA, uv1, l1), fade);
    N = mix(N, textureLod(uLN, uv1, l1), fade);
    S = mix(S, textureLod(uLS, uv1, l1).r, fade);
  }
  float sed = A.r, flow = smoothstep(0.30, 0.95, A.g), blocky = A.b, wet = A.a;
  vec2  slope = N.xy;
  float ao = N.z;
  float steep = length(slope);
  vec3  V = normalize(-vRel);

  // ── What is here ──
  float n1 = gfbm(xz * 0.07 + SO.xy, 3);                 // 14 m patches
  float n2 = gfbm(xz * 0.9 + SO.yz, 3);                  // 1 m patches
  float n3 = gnoise(xz * 0.011 + SO.zx);                 // 90 m provinces
  float sedAmt = clamp(sed * 1.4 + (uGround.y - 0.5) * 0.9 + 0.30 * n1 + 0.10 * n2, 0.0, 1.0);
  float rock = smoothstep(0.50, 0.95, steep + 0.30 * n1 + 0.15 * n2 - 0.35 * sedAmt);
  // flat pavement: bedrock swept clean, in provinces
  rock = max(rock, smoothstep(0.30, 0.55, n3 + 0.5 * n1 - sedAmt * 0.8 + (uGround.z - 0.5) * 0.5) * 0.85);
  float gravel = clamp(flow * 1.3 * uGround.x + (1.0 - sedAmt) * 0.55 + blocky * 0.6 + 0.35 * n2
                       + (uGround.z - 0.5) * 0.6, 0.0, 1.0) * (1.0 - 0.7 * rock);
  gravel *= smoothstep(0.35, 0.60, 0.5 + 0.9 * gnoise(xz * 0.35 + 2.0) + 0.5 * n1 + (gravel - 0.5));
  float sand = clamp(sedAmt * (1.0 - rock) * smoothstep(0.45, 0.15, steep), 0.0, 1.0);

  // ── Small-scale shape ──
  float e = max(fw * 0.75, 0.0015);
  Micro m0 = micro(xz, fw, sand, gravel, rock);
  Micro mx = micro(xz + vec2(e, 0.0), fw, sand, gravel, rock);
  Micro mz = micro(xz + vec2(0.0, e), fw, sand, gravel, rock);
  vec2  ds = vec2(mx.h - m0.h, mz.h - m0.h) / e;
  ds *= smoothstep(600.0, 60.0, dist);
  vec3  Nn = normalize(vec3(-(slope.x + ds.x), 1.0, -(slope.y + ds.y)));
  vec3  Ng = normalize(vec3(-slope.x, 1.0, -slope.y));

  // ── Colour ──
  vec3 base = planetColour(xz);
  {
    // A picture of a living planet is green where things grow. Nothing grows
    // here yet: what is under it is soil and stone.
    float lm = dot(base, vec3(0.3, 0.5, 0.2));
    float green = clamp((base.g - max(base.r, base.b)) * 8.0, 0.0, 1.0);
    base = mix(base, lm * vec3(1.22, 1.00, 0.76), green);
  }
  float lum = dot(base, vec3(0.3, 0.5, 0.2));
  vec3 dust   = base * (1.0 + 0.10 * n1);
  vec3 sandC  = mix(base, base * vec3(1.10, 1.02, 0.94), 0.6) * (1.03 + 0.08 * n2);
  vec3 rockC  = mix(base * 0.62, vec3(lum) * 0.55, 0.40);
  // strata: beds a few tens of centimetres thick, showing wherever rock is cut
  float bed = vHeight / 0.45 + 1.5 * gnoise(xz * 0.02) + 0.3 * gnoise(xz * 0.4);
  float bd  = h12(vec2(floor(bed), 3.0));
  rockC *= 0.78 + 0.40 * mix(bd, h12(vec2(floor(bed) + 1.0, 3.0)), smoothstep(0.80, 1.0, fract(bed)));
  rockC *= 0.9 + 0.2 * n2;
  vec3 albedo = mix(dust, sandC, sand);
  albedo = mix(albedo, rockC, rock);
  // stones: each its own shade, between the bedrock colour and a darker grey
  if (m0.stone > 0.0005) {
    vec3 st = mix(rockC * 1.05, vec3(lum) * 0.34, m0.stoneId * 0.8);
    st = mix(albedo, st, 0.65);
    st *= 0.85 + 0.3 * fract(m0.stoneId * 7.3);
    albedo = mix(albedo, st, smoothstep(0.0005, 0.003, m0.stone));
  } else {
    // unresolved gravel still darkens and speckles the ground
    float far = smoothstep(0.007, 0.06, fw);
    albedo = mix(albedo, albedo * 0.80, gravel * 0.6 * far);
    albedo *= 1.0 - 0.10 * gravel * (0.5 + gnoise(xz * 23.0)) * (1.0 - far);
  }
  albedo *= 1.0 - 0.12 * m0.ripple * (1.0 - smoothstep(0.02, 0.10, fw));
  // dark streaks down slopes where water ran
  albedo *= 1.0 - 0.18 * flow * uGround.x * smoothstep(0.1, 0.5, steep);

  // ice and frost
  float lunar = uLunar;
  float spec = 0.0, gloss = 24.0;
  if (uIce > 0.001) {
    float ic = smoothstep(0.45, 0.75, uIce + 0.35 * n1 + 0.25 * n3 - 0.4 * rock);
    albedo = mix(albedo, uColIce * (0.92 + 0.08 * n2), ic);
    spec = 0.05 * ic; gloss = 60.0;
  }

  // small hollows between stones and ripples catch less sky
  float cav = clamp(1.0 - 9.0 * max(max(mx.h, mz.h) - m0.h, 0.0) / max(e, 0.004) * 0.02, 0.6, 1.0);
  ao *= cav;

  float sunLit = S * rockShadow(vRel, Ng);
  // the sun cannot light a face turned away from it, however the detail tilts
  sunLit *= smoothstep(-0.05, 0.05, dot(Ng, uSunDir));
  vec3 col;
  if (wet > 0.5) {
    // open liquid: small waves, the sky mirrored, the sun's glitter path
    vec2 wp = xz * 0.35;
    vec2 wn = vec2(gnoise(wp + 1.3) + 0.5 * gnoise(wp * 2.7), gnoise(wp + 9.1) + 0.5 * gnoise(wp * 2.7 + 4.0));
    wn += 0.6 * vec2(gnoise(xz * 1.9 + 3.0), gnoise(xz * 1.9 + 8.0)) * smoothstep(120.0, 3.0, dist)
        + 0.4 * vec2(gnoise(xz * 7.0 + 1.0), gnoise(xz * 7.0 + 5.0)) * smoothstep(30.0, 2.0, dist);
    wn *= 0.10 * smoothstep(400.0, 4.0, dist) + 0.015;
    vec3 Nw = normalize(vec3(-wn.x, 1.0, -wn.y));
    float fres = 0.02 + 0.98 * pow(1.0 - max(dot(Nw, V), 0.0), 5.0);
    vec3 R = reflect(-V, Nw);
    vec3 sky = mix(uSkyHorizon, uSkyZenith, clamp(R.y * 1.6, 0.0, 1.0));
    vec3 body = uColLiquid * (uSkyAmb + uSunRad * max(uSunDir.y, 0.0) * 0.35) * 0.6;
    vec3 h = normalize(uSunDir + V);
    float g = pow(max(dot(Nw, h), 0.0), 900.0) * 220.0;
    col = mix(body, sky, fres) + uSunRad * g * fres * S;
  } else {
    col = shadeSurface(albedo, Nn, V, sunLit, ao, lunar, spec, gloss);
  }
  if (uDebug > 0.5) {
    if (uDebug < 1.5) col = vec3(sand, gravel, rock) * 0.2;
    else if (uDebug < 2.5) col = vec3(S * ao) * 0.2;
    else col = (Nn * 0.5 + 0.5) * 0.2;
  }
  oColor = vec4(col, 1.0);
  oDist  = vec4(dist, 0.0, 0.0, 1.0);
}
