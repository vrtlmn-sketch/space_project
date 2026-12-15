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
uniform float uTorus;      // 1 = ground that follows the camera: its levels repeat plainly, not mirrored
#include "land_sample.glsl"
#include "land_light.glsl"
#include "land_grass.glsl"
#include "land_snow.glsl"

uniform vec4  uGround;            // erosion, sediment, rocks, has air
uniform vec3  uColIce, uColLiquid;
uniform float uIce;               // how icy this latitude is, 0..1
uniform vec3  uSkyHorizon, uSkyZenith;
uniform float uLunar;
uniform float uDebug;
uniform vec3  uGrassCol, uGrassDry;
uniform float uGrassFar;          // how far out blades are drawn; past it the ground itself is the grass
uniform float uFast;              // 1 = the quicker ways below (Quality & Speed -> Ground View)
uniform int   uFarSea;            // past the built ground, where the sea is: 0 not known, 1 where the planet's picture is blue, 2 its liquid mask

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
  if (fw >= 0.5) return m;            // every shape below has faded out by this width
  // sand ripples, a few centimetres high, bent by a slow warp
  float kr = smoothstep(0.10, 0.03, fw) * sand;
  if (uGround.w < 0.5) kr = 0.0;      // ripples need wind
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
  if (fw < 0.12) m.h += 0.010 * gnoise(p * 9.0 + 3.0)  * smoothstep(0.12, 0.04, fw);
  if (fw < 0.03) m.h += 0.003 * gnoise(p * 41.0)       * smoothstep(0.03, 0.01, fw);
  // cracks in bare rock: thin dark lines where two noise fields cross zero
  if (rock > 0.05 && fw < 0.4) {
    float c1 = abs(gnoise(p * 1.3 + 5.0) + 0.5 * gnoise(p * 3.1));
    m.h -= 0.05 * rock * smoothstep(0.05, 0.0, c1) * smoothstep(0.4, 0.1, fw);
    if (fw < 0.25) m.h += 0.04 * rock * gfbm(p * 4.0, 3) * smoothstep(0.25, 0.06, fw);
  }
  // stones, three sizes
  float id, ed, hs;
  float gd = clamp(gravel, 0.0, 1.0);
  if (fw < 0.02) { hs = pebbles(p + 9.1, 0.035, gd * 0.5 + 0.05, id, ed) * smoothstep(0.02, 0.007, fw);
                   if (hs > m.stone) { m.stone = hs; m.stoneId = id; } }
  m.h += m.stone;
  return m;
}

// The shape of bare mountain rock too fine for the height maps, in metres:
// beds tilted across the face with the hard ones standing proud, and long
// fractures cut into it. Read in three dimensions, so a cliff is not smeared.
float rockRelief(vec3 p, float fw, out float bedId) {
  float warp = vnoise(p / 85.0) + 0.4 * vnoise(p / 27.0);
  float big  = (p.y + 0.50 * p.x + 0.28 * p.z) / 42.0 + 0.9 * warp;
  float fb   = fract(big);
  bedId = mix(h12(vec2(floor(big), 7.0)), h12(vec2(floor(big) + 1.0, 7.0)), smoothstep(0.55, 1.0, fb));
  float r = 5.0 * (bedId - 0.5) * smoothstep(28.0, 8.0, fw);
  float bed = (p.y + 0.50 * p.x + 0.28 * p.z) / 7.0 + 3.0 * warp;
  float f   = fract(bed);
  if (fw < 5.0) r += 1.3 * (0.25 + 0.75 * h12(vec2(floor(bed), 5.0))) * smoothstep(0.0, 0.18, f) * (1.0 - smoothstep(0.70, 1.0, f)) * smoothstep(5.0, 1.2, fw);
  // joints: sets of near-parallel cracks, steep and straight, some missing
  for (int k = 0; k < 4; ++k) {
    vec3  n  = k == 0 ? vec3(0.86, 0.22, 0.46) : k == 1 ? vec3(-0.41, 0.30, 0.86) : k == 2 ? vec3(0.62, -0.25, -0.74) : vec3(0.30, 0.18, 0.94);
    float sp = k < 2 ? 31.0 : 8.5;
    if (fw >= (k < 2 ? 9.0 : 2.4)) continue;          // too fine to show from here
    // each crack runs a way and stops; the sets come and go across a face
    float s  = dot(p, n) / sp * (0.8 + 0.4 * vnoise(p / 140.0 + float(k))) + 1.3 * warp + float(k) * 3.7;
    float id = h12(vec2(floor(s), 11.0 + float(k)));
    if (id < 0.45) continue;
    float run = smoothstep(0.42, 0.58, vnoise(p / (sp * 2.2) + vec3(floor(s) * 7.3, float(k) * 5.0, 0.0)));
    if (run < 0.01) continue;
    float w  = (0.035 + 0.05 * id) * (k < 2 ? 1.0 : 1.3);
    float g  = smoothstep(w, 0.0, abs(fract(s) - 0.5)) * run;
    r -= (k < 2 ? 2.2 : 0.7) * g * (k < 2 ? smoothstep(9.0, 2.5, fw) : smoothstep(2.4, 0.6, fw));
  }
  if (fw < 0.9) r += 0.5 * (vnoise(p / 2.3) - 0.5) * smoothstep(0.9, 0.2, fw);
  return r;
}

// The slope of a height worked out at this pixel, from how it differs at the
// pixels beside and below it: metres per metre along site x and z.
vec2 screenSlope(float h, vec2 xz) {
  vec2  ax = dFdx(xz), ay = dFdy(xz);
  float hx = dFdx(h),  hy = dFdy(h);
  float det = ax.x * ay.y - ax.y * ay.x;
  if (abs(det) < 1e-12) return vec2(0.0);
  return vec2(hx * ay.y - hy * ax.y, hy * ax.x - hx * ay.x) / det;
}

uniform float uReliefFar;
uniform float uZoomK;      // under 1 = zoomed in: far ground counts as that much nearer

void main() {
  initSeed();
  float dist = length(vRel);
  vec2  xz   = vSite;
  float fw   = max(length(dFdx(xz)), length(dFdy(xz)));
  // Far off and seen at a low angle a pixel is long and thin on the ground.
  // Read at its long side, everything out there is smeared across its short
  // one; from 20 km off it is read at no more than six times its short side.
  {
    float fn = min(length(dFdx(xz)), length(dFdy(xz)));
    fw = mix(fw, min(fw, 6.0 * fn), smoothstep(20000.0, 60000.0, dist));
  }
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
  if (uTorus < 0.5) {
    // Past the widest level the ground is that level mirrored (the textures
    // repeat so): a mirrored slope leans the other way.
    vec2 tile = floor(xz / (uTexN * levelSpacing(uLevels - 1)) + 0.5);
    slope *= 1.0 - 2.0 * mod(abs(tile), 2.0);
  }
  // Past the edge of what was built, and from far enough off anywhere, the
  // ground is the planet's own picture: its colours and its seas, the same
  // ones the globe shows from space. Out there it is flat too: the levels
  // only repeat, and what they hold belongs somewhere else.
  float edgeT = uLC[uLevels - 1].z;
  vec2  eq    = abs(xz - uLC[uLevels - 1].xy);
  float outK  = smoothstep(0.78 * edgeT, 0.97 * edgeT, max(eq.x, eq.y));
  float picK  = max(outK, smoothstep(25000.0, 120000.0, dist * uZoomK));
  vec4  pic   = vec4(0.0);
  if (picK > 0.0) {
    pic = planetTexel(xz, fw);
    if (outK > 0.0) {
      float sea = 0.0;
      if (uFarSea == 1 && uHasRead == 1) sea = smoothstep(0.42, 0.58, planetSea(xz));
      else if (uFarSea == 1) {
        float blue = (pic.b - max(pic.r, pic.g)) / max(pic.b, 0.02);
        sea = smoothstep(0.21, 0.29, blue) * smoothstep(0.56, 0.44, dot(pic.rgb, vec3(0.299, 0.587, 0.114)));
      } else if (uFarSea == 2) sea = pic.a;
      wet = mix(wet, sea, outK);
      slope *= 1.0 - outK;
      S = mix(S, 1.0, outK);
      N.z = mix(N.z, 1.0, outK);
    }
  }
  float ao = N.z;
  float steep = length(slope);
  vec3  V = normalize(-vRel);

  // Ground that is all the planet's picture (far off, or past what was
  // built): none of what is worked out below for near ground shows in it.
  if (picK >= 1.0 && uDebug < 0.5) {
    vec2 sf = slope * mix(1.0, uReliefFar, smoothstep(20000.0, 150000.0, dist * uZoomK));
    sf *= inversesqrt(1.0 + dot(sf, sf) / 2.25);
    sf = mix(slope, sf, smoothstep(20000.0, 30000.0, dist * uZoomK));
    vec3  Nf = normalize(vec3(-sf.x, 1.0, -sf.y));
    float sunF = S * rockShadow(vRel, Nf) * smoothstep(-0.05, 0.05, dot(Nf, uSunDir));
    vec3  cf = (wet > 0.5)
      ? mix(uColLiquid, vec3(dot(uColLiquid, vec3(0.3, 0.5, 0.2))) * vec3(0.85, 1.10, 1.05), 0.45) * (uSkyAmb * 0.62 + uSunRad * max(uSunDir.y, 0.0) * 0.16 * S)
      : shadeSurface(pic.rgb, Nf, V, sunF, ao * rockSky(vRel), uLunar, 0.0, 24.0);
    oColor = vec4(cf, wet > 0.5 ? 2.0 : 1.0);
    oDist  = vec4(dist, 0.0, 0.0, 1.0);
    return;
  }
  // ── What is here ──
  float n1 = gfbm(xz * 0.07 + SO.xy, 3);                 // 14 m patches
  float n2 = gfbm(xz * 0.9 + SO.yz, 3);                  // 1 m patches
  float n3 = gnoise(gxz(xz) * 0.011 + SO.zx);            // 90 m provinces
  float sedAmt = clamp(sed * 1.4 + (uGround.y - 0.5) * 0.9 + 0.30 * n1 + 0.10 * n2, 0.0, 1.0);
  // Where nothing grows there is no soil to hide the rock: a desert's hills are stone.
  vec3  base = planetColour(xz);
  float veg  = grassCover(xz, base, 0.0, 0.0, fw);       // what grows here, before slope and water have their say
  float bare = 0.0;
  if (uGround.w > 0.5) {
    bare = (1.0 - veg) * smoothstep(60.0, 420.0, vHeight + 80.0 * n3);
  }
  // above the last trees the ground is rock and scree, not soil
  float high = (uSnow.x > 0.5) ? smoothstep(uSnow.z - 150.0, uSnow.z + 450.0, vHeight + 120.0 * n3) : 0.0;
  // below the tree line soil and plants hold on slopes that would be bare higher up
  float rock = smoothstep(0.45, 0.85, steep * mix(0.68, 1.0, max(max(high, bare), 1.0 - uGround.w)) + 0.30 * n1 + 0.15 * n2 - 0.35 * sedAmt + 0.40 * high + 0.30 * bare);
  // outcrops: where the mountain's own rock stands out of the slope
  rock = max(rock, smoothstep(0.40, 0.75, blocky + 0.15 * n2) * (uGround.w > 0.5 ? 0.95 : 0.80));
  float crag = rock;
  // flat pavement: bedrock swept clean, in provinces
  rock = max(rock, smoothstep(0.30, 0.55, n3 + 0.5 * n1 - sedAmt * 0.8 + (uGround.z - 0.5) * 0.5) * 0.85);
  float gravel = clamp(flow * 1.3 * uGround.x + (1.0 - sedAmt) * 0.55 + blocky * 0.6 + 0.35 * n2
                       + (uGround.z - 0.5) * 0.6, 0.0, 1.0) * (1.0 - 0.7 * rock);
  gravel *= smoothstep(0.35, 0.60, 0.5 + 0.9 * gnoise(xz * 0.35 + 2.0) + 0.5 * n1 + (gravel - 0.5));
  float sand = clamp(sedAmt * (1.0 - rock) * smoothstep(0.45, 0.15, steep), 0.0, 1.0);

  // ── Small-scale shape ──
  float e = max(fw * 0.75, 0.0015);
  Micro m0 = micro(xz, fw, sand, gravel, rock);
  // The small shapes' slope took three readings of them, here and a step off
  // each way. The pixels beside this one have each made their own reading
  // already: the slope is taken from those, and one reading does.
  vec2  ds = screenSlope(m0.h, xz);
  float rise;                      // how far the ground climbs to the next reading, the steeper way
  if (uFast > 0.5) rise = max(max(ds.x, ds.y), 0.0) * e;
  else {
    Micro mx = micro(xz + vec2(e, 0.0), fw, sand, gravel, rock);
    Micro mz = micro(xz + vec2(0.0, e), fw, sand, gravel, rock);
    ds = vec2(mx.h - m0.h, mz.h - m0.h) / e;
    rise = max(max(mx.h, mz.h) - m0.h, 0.0);
  }
  ds *= smoothstep(600.0, 60.0, dist);
  // mountain rock: its beds and fractures tilt the light
  float mtn = max(max(high, smoothstep(0.30, 0.70, blocky)), smoothstep(0.50, 0.80, steep * mix(0.68, 1.0, max(max(high, bare), 1.0 - uGround.w))));
  mtn = max(mtn, 0.8 * bare * smoothstep(0.25, 0.55, steep));
  float bedId = 0.5, relief = 0.0, reliefRaw = 0.0, reliefK = 0.0;
  vec2  dRelief = vec2(0.0);
  if (mtn * rock > 0.01 && fw < 28.0 && steep > 0.22) {
    float er = max(fw * 0.8, 0.25), b1;
    vec3  P  = vec3(xz.x, vHeight, xz.y);
    relief = rockRelief(P, fw, bedId);
    reliefRaw = relief;
    // beds and joints show where rock is cut, not on its flat top
    float cut = smoothstep(0.22, 0.55, steep);
    reliefK = 0.75 * mtn * rock * cut;
    if (uFast < 0.5) {
      float rx = rockRelief(P + vec3(er, slope.x * er, 0.0), fw, b1);
      float rz = rockRelief(P + vec3(0.0, slope.y * er, er), fw, b1);
      dRelief = vec2(rx - relief, rz - relief) / er;
    }
    bedId = mix(0.5, bedId, cut); relief *= cut;
  }
  // (the same one reading for the rock's own relief; where it is not read its weight is nothing)
  {
    vec2 sr = screenSlope(reliefRaw, xz);
    if (uFast > 0.5) dRelief = sr;
  }
  ds += reliefK * dRelief;
  // From far off relief is lit steeper than it is, as the globe's relief map
  // is: true slopes at a kilometre a texel are a few percent and read as flat.
  vec2  sl = slope * mix(1.0, uReliefFar, smoothstep(20000.0, 150000.0, dist * uZoomK));
  sl *= inversesqrt(1.0 + dot(sl, sl) / 2.25);
  sl = mix(slope, sl, smoothstep(20000.0, 30000.0, dist * uZoomK));
  vec3  Nn = normalize(vec3(-(sl.x + ds.x), 1.0, -(sl.y + ds.y)));
  vec3  Ng = normalize(vec3(-sl.x, 1.0, -sl.y));

  // ── Colour ──
  // hollows are read at the width of a gully, whatever level the rest comes from
  float conc = N.a;
  {
    int lc = min(3, uLevels - 1);
    if (l < lc) conc = mix(textureLod(uLN, levelUV(xz, lc), 0.0).a, conc, 0.35);
  }
  // thin snow leaves the proud beds showing; deep snow buries them
  float snowD = (wet > 0.5) ? -1.0 : snowDepth(xz, vHeight, slope, conc) - 0.05 * mtn * rock * clamp(relief, -2.0, 3.0);
  float snow  = smoothstep(-0.07, 0.07, snowD);
  float grass = (wet > 0.5 ? 0.0 : veg * (1.0 - smoothstep(0.62, 0.95, steep))) * (1.0 - snow) * alpine(vHeight) * (1.0 - 0.9 * crag);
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
  float bd = 0.5;
  // (the rock's colour goes nowhere unless there is rock, mountain or a stone here)
  if (uFast < 0.5 || rock > 0.0 || mtn > 0.001 || m0.stone > 0.0005) {
    float bed = vHeight / 0.45 + 1.5 * gnoise(xz * 0.02) + 0.3 * gnoise(xz * 0.4);
    bd = h12(vec2(floor(bed), 3.0));
    rockC *= 0.78 + 0.40 * mix(bd, h12(vec2(floor(bed) + 1.0, 3.0)), smoothstep(0.80, 1.0, fract(bed)));
  }
  rockC *= 0.9 + 0.2 * n2;
  // Mountain rock is its own stone, not the colour of the country below:
  // grey beds with rusty and pale ones among them, and grey scree under it.
  if (mtn > 0.001) {
    float hue = bedId;
    float patchy = gnoise(gxz(xz) * 0.0017 + 31.0);
    vec3  stone = mix(vec3(0.22, 0.21, 0.21), vec3(0.27, 0.22, 0.19), smoothstep(0.70, 0.95, hue) * smoothstep(0.45, 0.75, patchy));
    stone = mix(stone, vec3(0.30, 0.29, 0.28), 0.6 * smoothstep(0.0, 0.2, hue) * (1.0 - smoothstep(0.2, 0.4, hue)));
    stone *= 0.88 + 0.24 * hue;
    stone *= (0.78 + 0.40 * mix(bd, 0.5, 0.5)) * (0.9 + 0.2 * n2) * (0.85 + 0.3 * n1);
    // an airless world's rock keeps the colour of its own ground
    if (bare > 0.0) stone = mix(stone, rockC * (1.05 + 0.40 * hue) * (0.9 + 0.2 * n1), 0.55 * bare);
    if (uGround.w < 0.5) stone = rockC * (1.10 + 0.40 * hue) * (0.9 + 0.2 * n1);
    rockC = mix(rockC, stone, 0.85 * mtn);
    dust  = mix(dust,  vec3(0.27, 0.26, 0.25) * (0.9 + 0.25 * n2), 0.8 * high);
    sandC = mix(sandC, vec3(0.31, 0.30, 0.28) * (0.9 + 0.2 * n2), 0.8 * high);
  }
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
    if (uFast < 0.5 || (far < 1.0 && gravel > 0.0))
      albedo *= 1.0 - 0.10 * gravel * (0.5 + gnoise(xz * 23.0)) * (1.0 - far);
  }
  albedo *= 1.0 - 0.12 * m0.ripple * (1.0 - smoothstep(0.02, 0.10, fw));
  // dark streaks down slopes where water ran
  albedo *= 1.0 - 0.18 * flow * uGround.x * smoothstep(0.1, 0.5, steep);

  // Grass. Close by the blades are real and this is the shaded soil between
  // them; past their reach the ground is the top of the sward itself.
  if (grass > 0.001) {
    vec3  gc  = mix(uGrassCol, uGrassDry, grassDry(xz)) * (0.9 + 0.2 * n2);
    float far = smoothstep(uGrassFar * 0.45, uGrassFar * 0.95, dist);
    albedo = mix(albedo, mix(albedo * 0.22 + gc * 0.34, gc * 0.72, far), grass);
  }

  // Forest. Under the trees you can see, a dark floor of litter; past where
  // trees are drawn, the ground is the top of the canopy.
  float forest = forestAt(xz) * treeLine(xz, vHeight) * (1.0 - smoothstep(0.80, 1.15, steep)) * (wet > 0.5 ? 0.0 : 1.0);
  if (forest > 0.001) {
    // Close by, the floor of the wood. A little way off the gaps between
    // crowns are deep shade, not soil. Past the last real tree, the crowns
    // themselves: mottled at the size of a tree.
    float mid = smoothstep(40.0, 150.0, dist);
    float far = smoothstep(uForestP.z * 0.80, uForestP.z * 0.98, dist);
    vec3  litter = mix(albedo, vec3(0.085, 0.062, 0.038) * (0.8 + 0.4 * n2), 0.5) * 0.8;
    float crowns = mix(ggNoise(xz * 0.16) * 0.6 + ggNoise(xz * 0.047) * 0.4, 0.5, smoothstep(4.0, 30.0, fw));
    vec3  floorC = mix(litter, uCanopyCol * 0.22, mid);
    albedo = mix(albedo, mix(floorC, uCanopyCol * (0.30 + 0.50 * crowns) * (0.45 + 0.55 * smoothstep(0.0, 0.6, uSunDir.y)), far), forest);
  }

  // Snow: it buries the small shapes of the ground and lies on the crowns of a far wood.
  float spec = 0.0, gloss = 24.0;
  if (snow > 0.001) {
    float sn = snow * (1.0 - 0.45 * forest);
    albedo = mix(albedo, vec3(0.83, 0.86, 0.91) * (0.96 + 0.06 * n2), sn);
    Nn = normalize(mix(Nn, Ng, sn * mix(0.30, 0.95, smoothstep(0.05, 0.80, snowD))));
    spec = 0.04 * sn; gloss = 40.0;
  }

  // ice and frost
  float lunar = uLunar * (1.0 - max(grass, forest) * (1.0 - picK));
  if (uIce > 0.001) {
    float ic = smoothstep(0.45, 0.75, uIce + 0.35 * n1 + 0.25 * n3 - 0.4 * rock);
    albedo = mix(albedo, uColIce * (0.92 + 0.08 * n2), ic);
    spec = 0.05 * ic; gloss = 60.0;
  }

  if (picK > 0.0) {
    albedo = mix(albedo, pic.rgb, picK);
    spec *= 1.0 - picK;
  }
  // small hollows between stones and ripples catch less sky
  float cav = clamp(1.0 - 9.0 * rise / max(e, 0.004) * 0.02, 0.6, 1.0);
  ao *= mix(cav, 1.0, snow);

  ao *= rockSky(vRel);
  ao *= 1.0 - 0.6 * forest * (1.0 - picK);          // the canopy hides most of the sky
  float sunLit = S * rockShadow(vRel, Ng);
  // the sun cannot light a face turned away from it, however the detail tilts
  sunLit *= smoothstep(-0.05, 0.05, dot(Ng, uSunDir));
  vec3 col;
  if (wet > 0.5) {
    // open liquid: only its own colour here. The surface (waves, the sky
    // mirrored in it, the sun's path) is shaded with the sky, in the composite.
    col = mix(uColLiquid, vec3(dot(uColLiquid, vec3(0.3, 0.5, 0.2))) * vec3(0.85, 1.10, 1.05), 0.45) * (uSkyAmb * 0.62 + uSunRad * max(uSunDir.y, 0.0) * 0.16 * S);
  } else {
    col = shadeSurface(albedo, Nn, V, sunLit, ao, lunar, spec, gloss);
  }
  if (uDebug > 4.5) col = vec3(snow) * 0.25;
  if (uDebug > 0.5 && uDebug < 3.5) {
    if (uDebug < 1.5) col = vec3(sand, gravel, rock) * 0.2;
    else if (uDebug < 2.5) col = vec3(S * ao) * 0.2;
    else col = (Nn * 0.5 + 0.5) * 0.2;
  }
  oColor = vec4(col, (wet > 0.5 && (uDebug < 0.5 || uDebug > 3.5)) ? 2.0 : 1.0);
  oDist  = vec4(dist, 0.0, 0.0, 1.0);
}
