#version 460 core
// ─── Landing site generator ─────────────────────────────────────────────────
// A site is a stack of square height maps centred on the landing point, each
// four times finer than the one above it. Every level starts as its parent,
// upsampled, plus the detail its own resolution can carry, and is then eroded
// (landErode.glsl + the passes here). Heights are metres above the landing
// point. See landing.cpp for the order the passes run in.
//
// uMode 0  build a level's raw terrain          -> height, aux
// uMode 1  one thermal (talus) relaxation step  -> height, aux
// uMode 2  apply a round of droplet erosion     -> height, aux
// uMode 3  finish a level                       -> height, material map, normals
// uMode 4  sun shadow for a level               -> shadow
in vec2 vUV;
layout (location = 0) out vec4 o0;
layout (location = 1) out vec4 o1;
layout (location = 2) out vec4 o2;

#include "land_common.glsl"

uniform int   uMode;
uniform int   uTop;        // 1 = the coarsest level (no parent)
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

float H0() { return planetTerrain(normalize(uP0)); }   // the planet's height at the landing point
vec2 siteXZ() { return (vUV - 0.5) * uN * uSpacing; }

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

// One size class of impact craters: bowls with raised rims on a jittered grid.
// `fresh` collects how young the nearest ones are, which is where their blocks lie.
float craterField(vec2 xz, float cell, float dens, float salt, inout float fresh) {
  vec2  p = xz / cell + salt * vec2(13.7, 29.3);
  vec2  b = floor(p - 0.5);
  float acc = 0.0;
  for (int j = 0; j < 2; ++j)
  for (int i = 0; i < 2; ++i) {
    vec2 c = b + vec2(i, j);
    // Under air the small ones never form or are soon filled: only big, old bowls.
    float air = (uGround.w > 0.5 || uGround.x > 0.3) ? smoothstep(40.0, 700.0, cell) : mix(0.3, 1.0, smoothstep(3.0, 150.0, cell));
    if (h12(c + 7.7 + salt) > dens * air) continue;
    vec2  fp  = c + 0.5 + (h22(c + salt) - 0.5) * 0.6;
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

float band(vec2 xz, float lam, float ridgeShare) {
  float k = floor(log2(lam) + 40.5);
  vec2  o = vec2(h12(vec2(k, 3.7)), h12(vec2(k, 9.1))) * 61.0 + SO.xy;
  float a = 6.2831853 * h12(vec2(k, 1.3));
  mat2  r = mat2(cos(a), sin(a), -sin(a), cos(a));
  vec2  p = r * (xz / lam) + o;
  float g = gnoise(p);
  float rd = (1.0 - abs(2.6 * g)) * 0.55 - 0.18;      // sharp crests, wide floors
  return mix(g, rd, ridgeShare) * 1.6;
}

void modeBuild() {
  vec2  xz = siteXZ();
  float h = 0.0, sed = 0.0, flow = 0.0, rocky = 0.0;
  float slopeP = 0.0;
  if (uTop == 1) {
    vec3 d = normalize(uP0 + (uE * xz.x - uNn * xz.y) / uRadiusM);   // map v runs south
    h = (planetTerrain(d) - H0()) * uReliefM;
  } else {
    // The parent covers four times the ground, so this level is its middle quarter.
    vec2 puv = 0.5 + (vUV - 0.5) * 0.25;
    h = bicubic(uParentH, puv).r;
    vec4 a = texture(uParentA, puv);
    sed = a.r; flow = a.g; rocky = a.b;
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
  float plains = smoothstep(-0.22, 0.30, gfbm(xz / 9000.0 + SO.xy, 3) + 0.45 * gfbm(xz / 900.0 + SO.yz, 2));
  float calm   = mix(0.10, 1.0, plains);
  if (uTop == 0) calm *= mix(0.55, 1.5, smoothstep(0.03, 0.45, slopeP)) * (1.0 - 0.65 * clamp(sed / 0.6, 0.0, 1.0));
  float lamMax = (uTop == 1) ? uLambda0 : uSpacing * 16.0;
  float lamMin = uSpacing * ((uFinest == 1) ? 4.0 : 8.0);
  float ridgeShare = clamp(uTerrain.z * 1.1, 0.0, 0.85);
  for (float lam = lamMax; lam >= lamMin * 0.999; lam *= 0.5) {
    float a = amp0 * pow(lam / uLambda0, 0.86);
    h += a * calm * band(xz, lam, ridgeShare);
  }

  // Craters of the sizes this level resolves. Equal numbers per size class is
  // the real distribution (as many per decade of size at every scale).
  if (uCrater.x > 0.001) {
    float fresh = 0.0;
    float dens = clamp(uCrater.x * 0.55, 0.0, 0.8);
    h += craterField(xz, uSpacing * 110.0, dens,        1.0 + float(uTop), fresh);
    h += craterField(xz, uSpacing * 42.0,  dens * 0.9,  2.0 + float(uTop), fresh);
    if (uTop == 1) h += craterField(xz, uSpacing * 300.0, dens * 0.7, 5.0, fresh);
    rocky = max(rocky * 0.8, fresh);
  }
  if (uOcean > 0.5) h = 0.0;
  o0 = vec4(h, 0.0, 0.0, 1.0);
  o1 = vec4(sed, flow, rocky, 0.0);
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
    float lim  = uTalus * dist;
    float in_  = max(0.0, (hn - h) - lim);
    float out_ = max(0.0, (h - hn) - lim);
    dh  += (in_ - out_) * uRate / length(vec2(i, j));
    got += in_ * uRate / length(vec2(i, j));
  }
  // Hold the border: a level has to meet its parent there.
  vec2  q = abs(vUV - 0.5) * 2.0;
  float edge = (uTop == 1) ? 1.0 : smoothstep(1.0, 0.86, max(q.x, q.y));
  o0 = vec4(h + dh * edge, 0.0, 0.0, 1.0);
  o1 = vec4(max(a.r + (dh > 0.0 ? dh : dh * 0.5) * edge, 0.0), a.g, a.b, a.a);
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
  o0 = vec4(h + dh, 0.0, 0.0, 1.0);
  o1 = vec4(max(a.r + dh, 0.0), a.g + fl * edge, a.b, a.a);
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

  float wet = 0.0;
  if (uOcean > 0.5) wet = 1.0;
  else if (uLiquid.x > 0.5) {
    float sea = (seaHeight() - H0()) * uReliefM;
    if (h < sea) { wet = 1.0; h = sea; slope = vec2(0.0); }
  }
  o0 = vec4(h, 0.0, 0.0, 1.0);
  // Sediment depth and water traffic squeezed to 0..1 for the material and the
  // rock scatter: both only ever ask "little or a lot".
  o1 = vec4(1.0 - exp(-a.r / 0.35), 1.0 - exp(-a.g * 0.12), clamp(a.b, 0.0, 1.0), wet);
  o2 = vec4(slope, ao, 1.0);
}

// March toward the sun through this level's heights; the parent's answer
// covers whatever lies beyond this level's edge. The closest the ray comes to
// the ground, against the sun's width, gives a soft edge.
void modeShadow() {
  float lit = 1.0;
  if (uTop == 0) lit = texture(uArrS, vec3(0.5 + (vUV - 0.5) * 0.25, float(uLayer + 1))).r;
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
      vec2 uv = vUV + hdir * t / uN;
      if (uv.x < 0.0 || uv.y < 0.0 || uv.x > 1.0 || uv.y > 1.0) break;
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
  else                 modeShadow();
}
