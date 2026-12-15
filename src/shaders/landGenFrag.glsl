#version 460 core
// ─── Landing site generator ─────────────────────────────────────────────────
// A site is a stack of square height maps centred on the landing point, each
// four times finer than the one above it. Every level starts as its parent,
// upsampled, plus the detail its own resolution can carry, and is then eroded
// (landErode.glsl + the passes here). Heights are metres above the planet's
// own level (its sea, where it has one), the same from any site: the ground
// is a function of the place on the planet, laid out in the frame of the
// region the site is in (uAE, uAS), so a site built a little further on
// holds the same ground. See landing.cpp for the order the passes run in.
//
// uMode 0  build a level's raw terrain          -> height, aux
// uMode 1  one thermal (talus) relaxation step  -> height, aux
// uMode 2  apply a round of droplet erosion     -> height, aux
// uMode 3  finish a level                       -> height, material map, normals
// uMode 4  sun shadow for a level               -> shadow
// uMode 5  one step of running water (drainage, valley cutting) -> height, aux, drainage
// uMode 6  a level's first drainage, from its parent's
in vec2 vUV;
layout (location = 0) out vec4 o0;
layout (location = 1) out vec4 o1;
layout (location = 2) out vec4 o2;

#include "land_common.glsl"

uniform int   uMode;
uniform int   uTop;        // 1 = the coarsest level (no parent)
uniform int   uQuick;      // 1 = the quick kind of site: nothing is eroded or slumped afterwards
uniform int   uFinest;     // 1 = the finest level
uniform float uSpacing;    // metres per texel
uniform float uN;          // texels per side
uniform vec3  uP0, uE, uNn;        // site frame in the planet's own space: centre direction, east, north
uniform float uRadiusM;
uniform float uReliefM;    // metres per unit of the planet's height function
uniform float uLambda0;    // finest wavelength the globe's function carries, metres
uniform vec4  uGround;     // erosion, sediment, rocks, has air (0/1)
uniform float uOcean;      // 1 = the landing point is open water (textured planets)
uniform sampler2D uParentH, uParentA;
uniform sampler2D uSrcH, uSrcA;
uniform isampler2D uDelta, uFlowI;
uniform float uTalus, uRate;
uniform vec3  uSunDir;     // local: x east, y up, z north
uniform sampler2DArray uArrH, uArrS;
uniform int   uLayer;
uniform float uSunSize;
uniform sampler2D uMtnMap;   // pictured planets: how mountainous, over the coarsest level
uniform float uMtnSpan;     // metres the mountain map covers
uniform vec4  uMtn;          // 1 = the map says where, mountain height (metres), running water (0..1), 1 = slopes rest at a loose angle
uniform sampler2D uStream, uParentS;
uniform float uAreaK;     // cells of the level in one cell of this pass (valleys cut at half size: 4)

uniform vec3  uAE, uAS;     // the region's east and south, in the planet's own space
uniform vec2  uGO;          // the site's centre in the region's frame, metres
uniform vec2  uGOw;         // the same, wrapped to this level's period
uniform vec2  uWinC;        // ground that follows the camera: this level's window centre, texels from the site's middle
uniform float uWinHalf;     // half the width of what is finished in it, texels (0 = the whole level)
uniform int   uTor;         // 1 = a strip of a window that has moved: the parent is found by place
uniform int   uFollow;      // 1 = a site whose levels follow the camera
uniform float uReach;       // shadows: how many texels toward the sun a level looks itself (0 = to its edge); past that the level above says
uniform float uLim;         // mode 10: how far the worked ground may leave the quick ground's shape, metres
uniform float uGPer;        // this level's period, metres (0 = the widest level: not wrapped)
uniform sampler2D uPic;     // the planet's picture
uniform sampler2D uHgt;     // measured heights round the site, metres above the planet's datum, on the region's lattice
uniform int   uHgtOn;
uniform float uHgtCell;     // metres a cell
uniform vec2  uHgtO;        // the first cell's index
uniform float uHgtCell2;    // the finer square's cell (the uHgt texture's second float), 0 = none
uniform vec2  uHgtO2;
uniform float uHgtLam;      // nothing wider than this is made up: the heights have it
uniform float uPicRelief;   // metres the picture's own light and dark stand for as relief (airless pictured worlds), 0 = none
uniform int   uPicSea;      // 1 = the picture says where the water is
uniform float uLift;        // pictured worlds with seas: how far the land stands out of them, metres
uniform float uMtnCell;     // metres a cell of the mountain map
uniform vec2  uMtnO;        // the map's first cell, in cells of the region's frame

float href() { return (uLiquid.x > 0.5) ? seaHeight() : 0.5; }   // the level heights are measured from
// Which texel of the ground this is, counted from the site's middle. The
// texture holds the window round uWinC wrapped: a texel keeps its place in the
// texture for as long as it is in the window.
vec2 texK() {
  vec2 q  = vUV * uN - 0.5 * uN;
  vec2 lo = uWinC - 0.5 * uN;
  return lo + mod(q - lo, uN);
}
vec2 siteXZ() { return texK() * uSpacing; }
// Where there is a sea, heights are measured from it, and which side of it a
// point is on is decided ONCE, by the raw build of the widest level. No finer
// level and no later pass may take a point across: land stays land, water
// stays water, whatever detail or wear is added.
bool hasSea() { return (uLiquid.x > 0.5 || uPicSea == 1) && uOcean < 0.5; }
float keepSide(float was, float now) {
  if (!hasSea()) return now;
  return was > 0.0 ? max(now, min(was, 0.05)) : min(now, was);
}
// A site point's place in the region's frame, less the site centre's (small terms only: exact to centimetres).
vec2 gLocal(vec2 xz) {
  vec3  t = (uE * xz.x - uNn * xz.y) / uRadiusM;
  float s = dot(t, t), q = sqrt(1.0 + s);
  vec3  dl = t - (s / (q * (1.0 + q))) * (uP0 + t);
  return uRadiusM * vec2(dot(dl, uAE), dot(dl, uAS));
}

// Catmull-Rom, 16 taps: a level has to inherit its parent's shape exactly, and
// bilinear would leave the parent's texel grid printed on every slope.
vec4 cubicW(float t) {
  float t2 = t * t, t3 = t2 * t;
  return vec4(-0.5 * t3 + t2 - 0.5 * t, 1.5 * t3 - 2.5 * t2 + 1.0,
              -1.5 * t3 + 2.0 * t2 + 0.5 * t, 0.5 * t3 - 0.5 * t2);
}
vec4 bicubic(sampler2D s, vec2 uv) {
  vec2 sz = vec2(textureSize(s, 0));
  vec2 p  = uv * sz - 0.5;
  vec2 i  = floor(p), f = p - i;
  vec4 wx = cubicW(f.x), wy = cubicW(f.y);
  vec4 acc = vec4(0.0);
  for (int y = 0; y < 4; ++y)
    for (int x = 0; x < 4; ++x)
      acc += wx[x] * wy[y] * texelFetch(s, clamp(ivec2(i) + ivec2(x - 1, y - 1), ivec2(0), ivec2(sz) - 1), 0);
  return acc;
}

// the same, at a place given in texels, on a texture that wraps
vec4 bicubicP(sampler2D s, vec2 p) {
  vec2 sz = vec2(textureSize(s, 0));
  vec2 i  = floor(p), f = p - i;
  vec4 wx = cubicW(f.x), wy = cubicW(f.y);
  vec4 acc = vec4(0.0);
  for (int y = 0; y < 4; ++y)
    for (int x = 0; x < 4; ++x)
      acc += wx[x] * wy[y] * texelFetch(s, ivec2(mod(i + vec2(float(x - 1), float(y - 1)), sz)), 0);
  return acc;
}

// One size class of impact craters: bowls with raised rims on a jittered grid.
// `fresh` collects how young the nearest ones are, which is where their blocks lie.
float craterField(vec2 xz, float cell, float dens, float salt, inout float fresh, float perM) {
  vec2  p = xz / cell + floor(salt * vec2(13.7, 29.3));
  vec2  b = floor(p - 0.5);
  float acc = 0.0;
  for (int j = 0; j < 2; ++j)
  for (int i = 0; i < 2; ++i) {
    vec2 cp = b + vec2(i, j);
    vec2 c  = (perM > 0.0) ? mod(cp, perM / cell) : cp;
    // Under air the small ones never form or are soon filled: only big, old bowls.
    float air = (uGround.w > 0.5 || uGround.x > 0.3) ? smoothstep(40.0, 700.0, cell) : mix(0.3, 1.0, smoothstep(3.0, 150.0, cell));
    if (h12(c + 7.7 + salt) > dens * air) continue;
    vec2  fp  = cp + 0.5 + (h22(c + salt) - 0.5) * 0.6;
    float u   = h12(c + 3.1 + salt);
    float rad = 0.07 + 0.33 * u * u * u;             // in cells: most are small
    float age = h12(c + 9.4 + salt);                 // 0 new, 1 worn down
    float d   = length(p - fp) / rad;
    if (d < 2.4) {
      float keep  = mix(1.0, 0.12, pow(age, (uGround.w > 0.5) ? 0.35 : 0.8));
      float depth = 0.30 * rad * cell * keep * uCrater.z;
      float bowl  = (d < 1.0) ? (d * d - 1.0) : 0.0;
      float rimH  = 0.22 * depth;
      float rim   = (d < 1.0) ? pow(d, 6.0) : exp(-(d - 1.0) / 0.32) * smoothstep(2.4, 1.6, d);
      acc += bowl * depth + rim * rimH;
      fresh = max(fresh, (1.0 - age) * smoothstep(2.2, 0.9, d) * smoothstep(0.35, 0.8, d));
    }
  }
  return acc;
}

float band(vec2 xz, float lam, float ridgeShare, float perM) {
  float k = floor(log2(lam) + 40.5);
  vec2  o = vec2(h12(vec2(k, 3.7)), h12(vec2(k, 9.1))) * 61.0 + SO.xy;
  float g;
  if (perM > 0.0) {
    // wrapped: whole-cell offsets, and octaves turned a quarter against each other
    vec2 q = (mod(k, 2.0) < 0.5) ? xz : vec2(xz.y, -xz.x);
    g = gnoiseW(q / lam, perM / lam, floor(o));
  } else {
    float a = 6.2831853 * h12(vec2(k, 1.3));
    mat2  r = mat2(cos(a), sin(a), -sin(a), cos(a));
    // Pushed about by a wider, slower noise first. Gradient noise has its
    // hollows and crests on its own grid, and as the widest size on a world
    // with water that grid showed as lakes in even rows.
    vec2 p = r * (xz / lam) + o;
    p += 0.55 * vec2(gnoise(p * 0.37 + 3.1), gnoise(p * 0.37 + 11.7)) + 0.16 * vec2(gnoise(p * 1.9 + 5.0), gnoise(p * 1.9 + 9.0));
    g = gnoise(p);
  }
  float rd = (1.0 - abs(2.6 * g)) * 0.55 - 0.18;      // sharp crests, wide floors
  return mix(g, rd, ridgeShare) * 1.6;
}

// Ridges: connected crest lines (where a warped noise field crosses zero),
// one face steeper than the other, rising to summits and sinking to passes
// along their length. Spurs branch off the main ridges, not off the valleys.
float ridgeLine(vec2 p, float lean) {
  float g = gnoise(p);
  return clamp(1.0 - abs(g) * (g * lean > 0.0 ? 2.15 : 1.45), 0.0, 1.0);
}
float ridgeNet(vec2 xz, float lam) {
  vec2 p = xz / lam + SO.xy * 3.1;
  p += 0.42 * vec2(gnoise(p * 0.47 + 3.1), gnoise(p * 0.47 + 11.7)) + 0.10 * vec2(gnoise(p * 2.3 + 5.0), gnoise(p * 2.3 + 9.0));
  float lean  = gnoise(p * 0.21 + 40.0);
  float main  = ridgeLine(p, lean);
  // summits come to a point along the crest too
  float along = 0.28 + 0.42 * smoothstep(-0.30, 0.35, gnoise(p * 0.83 + 17.0) + 0.5 * gnoise(p * 2.1 + 23.0)) + 0.34 * pow(clamp(1.0 - 3.0 * abs(gnoise(p * 1.37 + 29.0)), 0.0, 1.0), 1.4);
  float spur  = ridgeLine(p * 2.9 + 7.7, -lean);
  float rib   = ridgeLine(p * 8.3 + 1.9, lean);
  float body  = pow(main, 1.4) * along;      // faces steepen toward the crest, so a summit is a horn and not a dome
  return body + 0.30 * spur * (0.15 + body) + 0.15 * rib * body * (1.0 - 0.6 * main);
}

// Low open country and high country, in provinces tens of kilometres across
// (0 = low). A generated world's ranges and roughness stand in the high ones.
float lowLand(vec2 G) {
  float n = gfbm(G / 60000.0 + SO.zx, 3) + 0.35 * gfbm(G / 14000.0 + SO.xy, 3);
  return smoothstep(-0.10, 0.22, n);
}

// Open water in the planet's picture, 0..1. The picture's shore is a soft
// band kilometres wide: noise decides where in that band the shore runs.
// `inland` is 0 at the shore, 1 well away from it.
float picSea(vec3 d, vec2 G, out float inland) {
  float u = atan(d.z, d.x) / 6.2831853;
  if (u < 0.0) u += 1.0;
  float v = acos(clamp(d.y, -1.0, 1.0)) / 3.14159265;
  // uPic is the planet's reading: its alpha is the sea, worked out once for
  // the whole planet (deep water that is nearly black counts, snow does not).
  float s = textureLod(uPic, vec2(u, v), 0.0).a;
  inland = 1.0 - smoothstep(0.25, 0.60, s);
  // Noise wider than it shifts the shore by: the shore winds, it does not break into islands.
  float w = (s - 0.5) * 0.7 + 0.12 * gfbm(G / 9000.0 + SO.xy, 3) + 0.03 * gfbm(G / 1700.0 + SO.yx, 3);
  return smoothstep(-0.04, 0.04, w);
}
// An airless pictured world: the relief its picture shows as light and dark
// (the reading's alpha), -1..1. Read smoothly: its texels are kilometres wide.
float picRelief(vec3 d) {
  float u = atan(d.z, d.x) / 6.2831853;
  if (u < 0.0) u += 1.0;
  float v = acos(clamp(d.y, -1.0, 1.0)) / 3.14159265;
  vec2 ts = vec2(textureSize(uPic, 0));
  vec2 p = vec2(u, v) * ts - 0.5, i = floor(p), f = p - i;
  f = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
  return textureLod(uPic, (i + 0.5 + f) / ts, 0.0).a * 2.0 - 1.0;
}

// How mountainous a point of a pictured planet is, and how far its range lifts it (0..1).
float rangeAt(vec2 xz, out float M) {
  float raw = texture(uMtnMap, (xz / uMtnCell - uMtnO) / 80.0).r;
  M = smoothstep(0.10, 0.80, raw + 0.45 * gfbm(xz / 30000.0 + SO.yx, 3) * smoothstep(0.02, 0.30, raw));
  float wet = uMtn.z;
  float ws = clamp(pow(uRadiusM / 6.371e6, 0.75), 0.15, 1.5);      // a small world's ranges are small
  float range = 0.55 * band(xz, 42000.0 * ws, wet, 0.0) + 0.30 * band(xz, 19000.0 * ws, wet, 0.0) + 0.15 * band(xz, 9000.0 * ws, wet, 0.0);
  float body = pow(clamp((range + 0.62) / 1.25, 0.0, 1.3), 1.5) * 0.34;
  float peak = (uMtn.w > 0.5 ? 0.50 : 0.78) * ridgeNet(xz, 6800.0 * ws);
  return M * (body + peak * smoothstep(0.25, 0.75, M));
}

// Outcrops: blocks of bedrock with crevices between them, each block its own
// height. Returns 0..1; `face` is high at a block's edge.
float crags(vec2 p, out float face, float per) {
  vec2 b = floor(p), f = p - b;
  float d1 = 9.0, d2 = 9.0, hid = 0.0;
  for (int j = -1; j <= 1; ++j) for (int i = -1; i <= 1; ++i) {
    vec2 c = vec2(i, j);
    vec2 id = (per > 0.0) ? mod(b + c, per) : b + c;
    vec2 o = c + 0.15 + 0.7 * h22(id + 17.0) - f;
    float d = dot(o, o);
    if (d < d1) { d2 = d1; d1 = d; hid = h12(id + 3.3); } else if (d < d2) d2 = d;
  }
  float gap = sqrt(d2) - sqrt(d1);
  face = 1.0 - smoothstep(0.0, 0.22, gap);
  return (0.35 + 0.65 * hid) * smoothstep(0.0, 0.30, gap);
}

float hgtAt(vec2 G) { return bicubicP(uHgt, G / uHgtCell - uHgtO - 0.5).r; }

void modeBuild() {
  vec2  xz = siteXZ();
  vec2  gl = gLocal(xz);
  vec2  G  = uGO + gl;                                  // for everything wider than this level
  vec2  Gf = (uGPer > 0.0) ? uGOw + gl : G;             // for this level's own detail
  float h = 0.0, sed = 0.0, flow = 0.0, rocky = 0.0;
  float slopeP = 0.0, M = 0.0;
  float sea = 0.0, inland = 1.0;
  float hPar = 0.0;
  if (uTop == 1) {
    vec3 d = normalize(uP0 + (uE * xz.x - uNn * xz.y) / uRadiusM);   // map v runs south
    if (uMtn.x > 0.5 && uHgtOn == 1) {
      // A world whose heights were measured: the widest level is those heights.
      // Sea is where they are under its level; ranges, basins and craters are
      // where the planet has them. Only what is finer than the measurement is
      // made here, by the levels under this one, and more of it where the
      // measured ground is rough (M, from the same heights).
      h = hgtAt(G);
      rangeAt(G, M);
      if (uPicSea == 1) { sea = smoothstep(6.0, -6.0, h); inland = smoothstep(0.0, 200.0, h); }
    } else if (uMtn.x > 0.5) {
      // A pictured world: its picture says where the ranges and the seas are.
      // The picture's own relief says where the ranges are; noise breaks the
      // map's coarse cells into foothills and spurs, and the range is raised here.
      float t0 = planetTerrainK(d, 0.0), t1 = planetTerrainK(d, 1.0);
      if (uPicSea == 1) sea = picSea(d, G, inland);
      float rg = rangeAt(G, M);
      // Of the height function, what stands on the continents is kept where the
      // picture is rough and mostly dropped on its plains. Its broad swell
      // would lift whole continents kilometres over the sea the picture
      // shows, so with a pictured sea little of that is kept.
      h = ((t0 - href()) * (uPicSea == 1 ? 0.12 : 1.0) + (t1 - t0) * mix(0.15, 1.0, M)) * uReliefM;
      h += uMtn.y * rg;
      if (uPicRelief > 0.0) h += uPicRelief * picRelief(d);
    } else {
      float low = lowLand(G);
      h = (planetTerrainK(d, mix(0.22, 1.0, low)) - href()) * uReliefM;
      float mm = ridged(d * uTerrain.w + SP * 1.3, 5);
      M = clamp(uTerrain.z * mm * mm * 2.4, 0.0, 1.0) * low;
    }
  } else {
    // The parent covers four times the ground, so this level is its middle quarter.
    vec2 puv = 0.5 + (vUV - 0.5) * 0.25;
    if (uTor == 1) {
      vec2 pp = texK() * 0.25 + 0.5 * uN - 0.5;
      h = bicubicP(uParentH, pp).r;
      puv = (pp + 0.5) / uN;
    } else h = bicubic(uParentH, puv).r;
    // The level under the widest takes the finer measurement where the file has it.
    if (uHgtOn == 1 && uHgtCell2 > 0.0 && abs(uSpacing - uHgtCell2) < 0.01 * uSpacing) {
      vec2  hp = G / uHgtCell2 - uHgtO2 - 0.5;
      vec2  he = min(hp, vec2(textureSize(uHgt, 0)) - 1.0 - hp);
      float hk = smoothstep(2.0, 18.0, min(he.x, he.y));
      if (hk > 0.0) h = mix(h, bicubicP(uHgt, hp).g, hk);
    }
    hPar = h;
    // The parent's grid was too coarse to hold a crest: give back what it rounded off.
    if (uMtn.x > 0.5 && uSpacing > 3.9 && uHgtOn == 0) {       // (measured heights have no made-up ranges to give back)
      float ps = uSpacing * 4.0, Mi;
      vec2  q  = xz / ps - 0.5, qi = floor(q), qf = q - qi;
      vec2  c0 = (qi + 0.5) * ps;
      float r00 = rangeAt(uGO + gLocal(c0), Mi), r10 = rangeAt(uGO + gLocal(c0 + vec2(ps, 0.0)), Mi);
      float r01 = rangeAt(uGO + gLocal(c0 + vec2(0.0, ps)), Mi), r11 = rangeAt(uGO + gLocal(c0 + vec2(ps)), Mi);
      vec2  bq = abs(vUV - 0.5) * 2.0;
      float give = uMtn.y * (rangeAt(G, Mi) - mix(mix(r00, r10, qf.x), mix(r01, r11, qf.x), qf.y));
      if (uPicSea == 1) give *= smoothstep(-5.0, 40.0, h);
      h += give;
    }
    vec4 a = texture(uParentA, puv);
    sed = a.r; flow = a.g; rocky = a.b; M = a.a;
    vec2 e = vec2(1.0 / uN, 0.0);
    float ps = uSpacing * 4.0;
    slopeP = length(vec2(texture(uParentH, puv + e.xy).r - texture(uParentH, puv - e.xy).r,
                         texture(uParentH, puv + e.yx).r - texture(uParentH, puv - e.yx).r)) / (2.0 * ps);
  }

  // Detail this level can carry and its parent could not. Amplitude falls with
  // wavelength (a fractal surface), and is held down where the ground is flat
  // or buried in sediment and let go on slopes: plains stay plains.
  float rough  = mix(0.35, 1.3, uDetail.x);
  float amp0   = uLambda0 * 0.050 * rough * (0.45 + uTerrain.z);
  float plains = smoothstep(-0.22, 0.30, gfbm(G / 9000.0 + SO.xy, 3) + 0.45 * gfbm(G / 900.0 + SO.yz, 2));
  float calm   = mix(0.10, 1.0, plains) * mix(0.40, 1.05, M);
  if (uTop == 0) calm *= mix(0.55, 1.5, smoothstep(0.03, 0.45, slopeP)) * (1.0 - 0.65 * clamp(sed / 0.6, 0.0, 1.0));
  // a pictured sea: the shore is low and even, and the sea bed is left alone
  if (uPicSea == 1) calm *= (uTop == 1) ? mix(0.05, 1.0, inland) : smoothstep(-30.0, 25.0, h);
  float lamMax = (uTop == 1) ? ((uHgtOn == 1) ? min(uLambda0, uHgtLam) : uLambda0) : uSpacing * 16.0;
  float lamMin = uSpacing * ((uFinest == 1) ? 4.0 : 8.0);
  // Water leaves sharp crests; a dry world's mountains are worn round by impacts.
  float ridgeShare = clamp(uTerrain.z * 1.1 + 0.7 * M, 0.0, 0.97) * mix(0.35, 1.0, max(uMtn.z, step(0.5, uGround.w)));
  for (float lam = lamMax; lam >= lamMin * 0.999; lam *= 0.5) {
    if (uHgtOn == 1 && lam > uHgtLam * 1.01) continue;      // the measurement has this size
    float a = amp0 * pow(lam / uLambda0, 0.86);
    h += a * calm * band(Gf, lam, ridgeShare, uGPer);
  }

  // Where there are mountains and weather, bedrock breaks out of the slopes
  // in fields of crags: big buttresses on the wider levels, tors and blocks
  // on the fine ones.
  // (Not on the quick kind of site: crags are cut as blocks and it is the
  // slumping after that makes tors of them. Left raw they tile the ground.)
  if (uQuick == 0 && M > 0.03 && uTop == 0 && uSpacing < 20.0 && uSpacing > 0.9) {
    float cell  = uSpacing * 16.0;
    float field = gfbm(G / 520.0 + SO.zy, 3) + 0.5 * gnoise(G / (cell * 5.0) + SO.xz) + 0.9 * smoothstep(0.15, 0.6, slopeP);
    float mask  = smoothstep(0.10, 0.55, field) * smoothstep(0.03, 0.35, M) * (1.0 - clamp(sed / 0.5, 0.0, 1.0));
    if (mask > 0.01) {
      float face;
      float c = crags(Gf / cell + floor(SO.xy), face, uGPer / cell);
      h += cell * 0.30 * mask * c;
      rocky = max(rocky, mask * (0.55 + 0.45 * face));
    }
  }

  // Craters of the sizes this level resolves. Equal numbers per size class is
  // the real distribution (as many per decade of size at every scale).
  if (uCrater.x > 0.001) {
    float fresh = 0.0;
    float dens = clamp(uCrater.x * 0.55, 0.0, 0.8);
    // (With measured heights the planet's own craters are in them: only the
    // sizes too small for the measurement are made here.)
    float cMax = (uHgtOn == 1) ? uHgtLam * 2.0 : 1e30;
    if (uTop == 1) {
      if (uHgtOn == 0) {
        h += craterField(G, uSpacing * 110.0, dens,       2.0, fresh, 0.0);
        h += craterField(G, uSpacing * 42.0,  dens * 0.9, 3.0, fresh, 0.0);
        h += craterField(G, uSpacing * 300.0, dens * 0.7, 5.0, fresh, 0.0);
      }
    } else {
      if (uSpacing * 128.0 < cMax) h += craterField(Gf, uSpacing * 128.0, dens,       1.0, fresh, uGPer);
      if (uSpacing * 32.0  < cMax) h += craterField(Gf, uSpacing * 32.0,  dens * 0.9, 2.0, fresh, uGPer);
    }
    rocky = max(rocky * 0.8, fresh);
  }
  // A pictured sea. Land stands out of it whatever the swell and the detail
  // made of it, and rises from its shore; the sea goes down through the shore to a shelf.
  if (uTop == 1 && uPicSea == 1 && uHgtOn == 0) {
    float s = 2.5 * uLift;
    h = (uLift + 0.5 * (h + sqrt(h * h + s * s))) * mix(0.02, 1.0, inland);
    h = mix(h, -(30.0 + 300.0 * sea), sea);
  }
  // A finer level is its parent with detail added, and the detail may not move
  // the shore: what it adds is held under the height the parent stands above
  // the sea (or lies below it), so it fades out toward the water's edge.
  if (uTop == 0 && hasSea()) {
    float dl = h - hPar, lim = 0.75 * abs(hPar);
    h = hPar + dl * lim / sqrt(dl * dl + lim * lim + 1e-9);
  }
  if (uOcean > 0.5) h = min(h, -50.0);
  o0 = vec4(h, 0.0, 0.0, 1.0);
  o1 = vec4(sed, flow, rocky, M);
}

// Material slides off anything steeper than the talus angle and piles up
// below. Symmetric between a cell and each neighbour, so it conserves volume.
void modeThermal() {
  ivec2 p  = ivec2(gl_FragCoord.xy);
  ivec2 mx = textureSize(uSrcH, 0) - 1;
  float h  = texelFetch(uSrcH, p, 0).r;
  vec4  a  = texelFetch(uSrcA, p, 0);
  float dh = 0.0, got = 0.0;
  for (int j = -1; j <= 1; ++j)
  for (int i = -1; i <= 1; ++i) {
    if (i == 0 && j == 0) continue;
    float hn   = texelFetch(uSrcH, clamp(p + ivec2(i, j), ivec2(0), mx), 0).r;
    float dist = length(vec2(i, j)) * uSpacing;
    // loose ground rests at the talus angle; a high range's bedrock stands as cliffs
    float lim  = uTalus * dist * mix(1.0, uMtn.w < 0.5 ? 2.5 : 2.4, smoothstep(0.30, 0.80, a.a));
    float in_  = max(0.0, (hn - h) - lim);
    float out_ = max(0.0, (h - hn) - lim);
    dh  += (in_ - out_) * uRate / length(vec2(i, j));
    got += in_ * uRate / length(vec2(i, j));
  }
  // Standing rock does not slump: only what is loose slides.
  if (uMtn.w < 0.5) dh *= 1.0 - 0.9 * clamp(a.b, 0.0, 1.0);
  // Hold the border: a level has to meet its parent there.
  vec2  q = abs(vUV - 0.5) * 2.0;
  float edge = (uTop == 1) ? 1.0 : smoothstep(1.0, 0.86, max(q.x, q.y));
  o0 = vec4(keepSide(h, h + dh * edge), 0.0, 0.0, 1.0);
  // On a dry world what slides off a face lies below it as blocks.
  float rubble = uMtn.w * clamp(got * edge / (0.04 * uSpacing), 0.0, 1.0);
  o1 = vec4(max(a.r + (dh > 0.0 ? dh : dh * 0.5) * edge, 0.0), a.g, max(a.b, rubble), a.a);
}

// Running water, after Schott et al. 2024 (multi-scale stream power erosion).
// Each cell collects the drainage its higher neighbours send it, shared out
// by slope, and the ground is cut by drainage^0.8 x slope^2, never below the
// cell it drains to. A cell with no way out fills until it has one. Run many
// times at each level; a level starts from its parent's drainage, so rivers
// reach it already formed.
const ivec2 kN8[8] = ivec2[8](ivec2(0, 1), ivec2(1, 1), ivec2(1, 0), ivec2(1, -1), ivec2(0, -1), ivec2(-1, -1), ivec2(-1, 0), ivec2(-1, 1));
void modeStream() {
  ivec2 p  = ivec2(gl_FragCoord.xy);
  ivec2 mx = textureSize(uSrcH, 0) - 1;
  float hh[25];
  for (int j = -2; j <= 2; ++j) for (int i = -2; i <= 2; ++i)
    hh[(j + 2) * 5 + i + 2] = texelFetch(uSrcH, clamp(p + ivec2(i, j), ivec2(0), mx), 0).r;
  float h = hh[12];
  vec4  a = texelFetch(uSrcA, p, 0);
  float area = uSpacing * uSpacing;
  float stream = area;
  float cell = area / uAreaK;
  float low = h, slope = 0.0, hmin = 1e30;
  for (int k = 0; k < 8; ++k) {
    ivec2 q  = kN8[k];
    float hq = hh[(q.y + 2) * 5 + q.x + 2];
    float dk = (k & 1) == 1 ? 1.41421356 : 1.0;
    hmin = min(hmin, hq);
    float s = (h - hq) / dk;
    if (s > slope) { slope = s; low = hq; }
    if (hq <= h) continue;
    ivec2 pq = p + q;
    if (pq.x < 0 || pq.y < 0 || pq.x > mx.x || pq.y > mx.y) continue;
    float sum = 0.0, mine = 0.0;
    for (int m = 0; m < 8; ++m) {
      ivec2 r  = q + kN8[m];
      float sr = (hq - hh[(r.y + 2) * 5 + r.x + 2]) / ((m & 1) == 1 ? 1.41421356 : 1.0);
      if (sr <= 0.0) continue;
      float w = sr * sqrt(sr);
      sum += w;
      if (r == ivec2(0)) mine = w;
    }
    if (sum > 0.0) stream += mine / sum * texelFetch(uStream, pq, 0).r;
  }
  slope /= uSpacing;
  vec2  qd = abs(vUV - 0.5) * 2.0;
  float border = max(qd.x, qd.y);
  float edge = (uTop == 1) ? 1.0 : smoothstep(1.0, 0.86, border);
  if (uTop == 0 && border > 1.0 - 6.0 / uN) stream = texture(uParentS, 0.5 + (vUV - 0.5) * 0.25).r * 0.25;
  float sea = (uLiquid.x > 0.5 || uPicSea == 1) ? 0.0 : -1e30;     // heights are measured from the sea
  float nh = h, sed = a.r;
  edge *= smoothstep(0.0, 0.15, a.a);          // flat country is left to the rain alone
  if (h > sea) {
    if (slope <= 0.0) {
      float up = max(hmin - h, 0.0) + 0.01 * uSpacing;      // a pit: fill to its lowest side
      nh = h + up * edge; sed += up * edge;
    } else {
      // high faces are cut into gullies, with ribs of rock left between them
      // the small catchments of a face cut hardest: couloirs, not deeper valleys
      float face = float(uTop == 0) * smoothstep(0.30, 0.80, a.a) * (1.0 - smoothstep(25.0, 220.0, stream / cell));
      float cut = uRate * (0.15 + a.a) * (1.0 + 5.0 * face) * pow(stream, 0.8) * min(slope * slope, 1.0);
      nh = max(max(h - cut * edge, low), min(h, sea + 0.05));
    }
  }
  float trunk = 2.5 * max(log2(stream / cell) - 6.0, 0.0);
  o0 = vec4(nh, 0.0, 0.0, 1.0);
  o1 = vec4(sed, max(a.g, trunk * edge), a.b, a.a);
  o2 = vec4(stream, 0.0, 0.0, 1.0);
}
// Valleys cut at half size: the level, taken down...
void modeHalve() {
  o0 = vec4(texture(uSrcH, vUV).r, 0.0, 0.0, 1.0);
  o1 = texture(uSrcA, vUV);
}
// ...and what the cutting changed, put back on the full level.
void modeUnhalve() {
  ivec2 p = ivec2(gl_FragCoord.xy);
  float h = texelFetch(uSrcH, p, 0).r;
  vec4  a = texelFetch(uSrcA, p, 0);
  vec4  b0 = texture(uParentA, vUV), b1 = texture(uParentS, vUV);
  o0 = vec4(keepSide(h, h + texture(uStream, vUV).r - texture(uParentH, vUV).r), 0.0, 0.0, 1.0);
  o1 = vec4(a.r + max(b1.r - b0.r, 0.0), max(a.g, b1.g), a.b, a.a);
}
void modeStreamInit() {
  float s = uSpacing * uSpacing;
  if (uTop == 0) s = max(s, texture(uParentS, 0.5 + (vUV - 0.5) * 0.25).r * 0.25);
  o2 = vec4(s, 0.0, 0.0, 1.0);
}

void modeApply() {
  ivec2 p = ivec2(gl_FragCoord.xy);
  float h = texelFetch(uSrcH, p, 0).r;
  vec4  a = texelFetch(uSrcA, p, 0);
  // Spread each droplet's work over its neighbourhood: a few hundred thousand
  // droplets on a million cells otherwise leave their own tracks as ridges.
  float dsum = 0.0, wsum = 0.0;
  for (int j = -2; j <= 2; ++j) for (int i = -2; i <= 2; ++i) {
    float w = (3.0 - abs(float(i))) * (3.0 - abs(float(j)));
    dsum += w * float(texelFetch(uDelta, clamp(p + ivec2(i, j), ivec2(0), textureSize(uDelta, 0) - 1), 0).r);
    wsum += w;
  }
  float dh = dsum / wsum / 65536.0 * uSpacing;   // the droplets work in texel units
  dh *= mix(1.0, 0.25, smoothstep(0.30, 0.80, a.a));   // rain wears soil; a high range's rock is cut by its streams
  float fl = float(texelFetch(uFlowI, p, 0).r) / 65536.0;
  vec2  q = abs(vUV - 0.5) * 2.0;
  float edge = (uTop == 1) ? smoothstep(1.0, 0.97, max(q.x, q.y)) : smoothstep(1.0, 0.86, max(q.x, q.y));
  dh *= edge;
  // Sediment fills a hollow to its brim and no further. Many droplets end in
  // the same pit in one step, and unbounded they raise a spire out of it.
  if (dh > 0.0) {
    float brim = h;
    for (int j = -2; j <= 2; ++j) for (int i = -2; i <= 2; ++i)
      brim = max(brim, texelFetch(uSrcH, clamp(p + ivec2(i, j), ivec2(0), textureSize(uSrcH, 0) - 1), 0).r);
    dh = min(dh, max(brim - h, 0.0) + 0.02 * uSpacing);
  }
  // ...and water cuts a channel no deeper than the lowest ground beside it:
  // without that, droplets meeting on a steep slope drill a pit.
  if (dh < 0.0) {
    float low = h;
    for (int j = -2; j <= 2; ++j) for (int i = -2; i <= 2; ++i)
      low = min(low, texelFetch(uSrcH, clamp(p + ivec2(i, j), ivec2(0), textureSize(uSrcH, 0) - 1), 0).r);
    dh = max(dh, min(low - h, 0.0) - 0.02 * uSpacing);
    dh = max(dh, -0.2 * uSpacing);
  }
  o0 = vec4(keepSide(h, h + dh), 0.0, 0.0, 1.0);
  o1 = vec4(max(a.r + dh, 0.0), a.g + fl * edge, a.b, a.a);
}

// The worked ground is the quick ground with detail: valleys, rain, slumping
// and crags may shape it only so far from what the quick ground is at the same
// place (uStream holds that here). Coming down onto it, nothing changes shape.
void modeLimit() {
  ivec2 p = ivec2(gl_FragCoord.xy);
  float h = texelFetch(uSrcH, p, 0).r, ref = texelFetch(uStream, p, 0).r;
  float d = h - ref;
  o0 = vec4(keepSide(ref, ref + d * uLim / (abs(d) + uLim)), 0.0, 0.0, 1.0);
  o1 = texelFetch(uSrcA, p, 0);
}

float srcH(vec2 uv) { return textureLod(uSrcH, uv, 0.0).r; }

void modeFinish() {
  vec2  t = 1.0 / vec2(textureSize(uSrcH, 0));
  float h = srcH(vUV);
  vec4  a = texture(uSrcA, vUV);
  float hl = srcH(vUV - vec2(t.x, 0.0)), hr = srcH(vUV + vec2(t.x, 0.0));
  float hd = srcH(vUV - vec2(0.0, t.y)), hu = srcH(vUV + vec2(0.0, t.y));
  vec2  slope = vec2(hr - hl, hu - hd) / (2.0 * uSpacing);

  // How open the sky is above this point: the average of how far the ground
  // rises around it, at three radii. Cheap, and it is what makes a gully read
  // as a gully under flat light.
  float occ = 0.0;
  for (int r = 0; r < 3; ++r) {
    float rad = float(2 << (r * 2));               // 2, 8, 32 texels
    float s = 0.0;
    for (int k = 0; k < 8; ++k) {
      float an = float(k) * 0.7853982 + float(r) * 0.39;
      vec2  o  = vec2(cos(an), sin(an)) * rad;
      s += clamp((srcH(vUV + o * t) - h) / (rad * uSpacing), 0.0, 1.5);
    }
    occ += s / 8.0;
  }
  float ao = clamp(1.0 - occ * 0.55, 0.0, 1.0);

  // How hollow the ground is at the width of a gully: the ground around it,
  // less its own height. Positive in chutes and bowls, negative on ribs.
  float crad = clamp(140.0 / uSpacing, 1.5, 20.0), conc = 0.0;
  for (int k = 0; k < 8; ++k) {
    float an = float(k) * 0.7853982;
    vec2  o  = vec2(cos(an), sin(an)) * t;
    conc += 0.6 * srcH(vUV + o * crad) + 0.4 * srcH(vUV + o * crad * 0.5);
  }
  conc = (conc / 8.0 - h) / (crad * uSpacing);

  float wet = 0.0;
  if (uOcean > 0.5) { wet = 1.0; h = 0.0; slope = vec2(0.0); }
  else if (uLiquid.x > 0.5 || uPicSea == 1) {
    if (h < 0.0) { wet = 1.0; h = 0.0; slope = vec2(0.0); }       // heights are measured from the sea
  }
  o0 = vec4(h, 0.0, 0.0, 1.0);
  // Sediment depth and water traffic squeezed to 0..1 for the material and the
  // rock scatter: both only ever ask "little or a lot".
  o1 = vec4(1.0 - exp(-a.r / 0.35), 1.0 - exp(-a.g * 0.12), clamp(a.b, 0.0, 1.0), wet);
  o2 = vec4(slope, ao, conc);
}

// March toward the sun through this level's heights; the parent's answer
// covers whatever lies beyond this level's edge. The closest the ray comes to
// the ground, against the sun's width, gives a soft edge.
void modeShadow() {
  float lit = 1.0;
  vec2  kf = texK();
  if (uTop == 0) lit = texture(uArrS, vec3(uFollow == 1 ? kf * 0.25 / uN + 0.5 : 0.5 + (vUV - 0.5) * 0.25, float(uLayer + 1))).r;
  vec2  hdir = vec2(uSunDir.x, uSunDir.z);
  float hl   = length(hdir);
  if (uSunDir.y <= -0.02) { o0 = vec4(0.0); return; }
  if (hl > 1e-4) {
    hdir /= hl;
    float rise = uSunDir.y / hl;                    // metres up per metre along
    float h0 = textureLod(uArrH, vec3(vUV, float(uLayer)), 0.0).r + 0.06 * uSpacing;
    float t  = 1.5;                                 // texels
    float pen = 1.0;
    for (int i = 0; i < 72; ++i) {
      vec2 kk = kf + hdir * t;
      vec2 ko = abs(kk - uWinC);
      if (max(ko.x, ko.y) > (uWinHalf > 0.0 ? uWinHalf : 0.5 * uN)) break;
      if (uReach > 0.0 && t > uReach) break;
      vec2 uv = kk / uN + 0.5;
      float dist = t * uSpacing;
      float gap  = (h0 + rise * dist) - textureLod(uArrH, vec3(uv, float(uLayer)), log2(max(t * 0.05, 1.0))).r;
      pen = min(pen, 0.5 + gap / (uSunSize * dist));
      if (pen <= 0.0) break;
      t = t * 1.085 + 0.5;
    }
    lit *= clamp(pen, 0.0, 1.0);
  }
  o0 = vec4(lit, 0.0, 0.0, 1.0);
}

void main() {
  initSeed();
  o0 = vec4(0.0); o1 = vec4(0.0); o2 = vec4(0.0);
  if      (uMode == 0) modeBuild();
  else if (uMode == 1) modeThermal();
  else if (uMode == 2) modeApply();
  else if (uMode == 3) modeFinish();
  else if (uMode == 5) modeStream();
  else if (uMode == 6) modeStreamInit();
  else if (uMode == 7) modeHalve();
  else if (uMode == 8) modeUnhalve();
  else if (uMode == 10) modeLimit();
  else if (uMode == 9) o0 = vec4(texture(uSrcH, vUV).r, 0.0, 0.0, 1.0);
  else                 modeShadow();
}
