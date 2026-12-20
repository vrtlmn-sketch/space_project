#version 460 core
// Planets in a collision (collision.cpp): no vertex input, everything is read
// from the buffers. Each particle has one body, and once its part of the planet
// has broken up, many bits of all sizes that lie along the flow.
struct From { vec4 p; vec4 pad; };                 // where in its planet (radius 1) it came from, seed; which planet
layout(std430, binding = 10) readonly buffer FromBuf { From from[]; };
layout(std430, binding = 11) readonly buffer NowBuf  { uint now[]; };         // 10 a particle: Rec in collision.cpp
layout(std430, binding = 13) readonly buffer WasBuf  { uint was[]; };         // the recorded frame before it
layout(std430, binding = 12) readonly buffer ListBuf { uint list[]; };        // what to draw: particle * 64 + piece (63: the particle itself, of the inside)

uniform mat4  uProj;
uniform mat3  uViewRot;
uniform vec3  uCentre;       // the pair's centre of mass in view space, in planet radii
uniform vec3  uHeart;        // the middle of the larger planet, view space
uniform sampler2D uSurface;
uniform vec2  uFrontMax;
uniform float uMixT;         // how far from the one frame to the other
uniform float uUnit;         // AU per planet radius
uniform float uSpacing;
uniform vec2  uRadius;
uniform float uHeat;         // kelvin per unit of heat
uniform float uBits;         // bits drawn of each loose particle
uniform float uPix;
uniform int   uMode;         // 0 front surface, 1 added up, 2 dust between, 3 whole view, 4 bits

out vec2 vE;                 // from the centre of the piece, across the view
flat out vec3  vC;
flat out float vR;
flat out vec3  vP0;
flat out vec4  vQ;
flat out vec3  vOut;
flat out float vT;
flat out float vBroken;
flat out float vSparse;
flat out float vShock;
flat out int   vBody;
flat out vec4  vLong;          // the way the piece is drawn out, and how far
flat out float vTop;          // how far over its middle the ground ends

#include "collision_shock.glsl"
#include "collision_inner.glsl"
vec3 turn(vec4 q, vec3 v) { return v + 2.0 * cross(q.yzw, cross(q.yzw, v) + q.x * v); }
float h11(float p) { p = fract(p * 0.1031); p *= p + 33.33; p *= p + p; return fract(p); }
vec4 turnOf(uint a, uint b) {
  uvec3 o = uvec3(a & 0xffffu, a >> 16, b & 0xffffu);
  int big = int((o.x & 1u) | ((o.y & 1u) << 1));
  vec3 v = (vec3(o >> 1) / 32766.0 * 2.0 - 1.0) * 0.70710678;
  vec4 q;
  q[big] = sqrt(max(0.0, 1.0 - dot(v, v)));
  q[(big + 1) & 3] = v.x; q[(big + 2) & 3] = v.y; q[(big + 3) & 3] = v.z;
  return q;
}

void none() { gl_Position = vec4(2.0, 2.0, 2.0, 1.0); }

void main() {
  vTop = 1e3;
  vE = vec2(0.0); vC = vOut = vP0 = vec3(0.0); vR = vT = vBroken = vSparse = vShock = 0.0; vQ = vec4(1,0,0,0); vBody = 0; vLong = vec4(1.0, 0.0, 0.0, 1.0);
  if (uMode == 3) { gl_Position = vec4(vec2(gl_VertexID & 1, gl_VertexID >> 1) * 4.0 - 1.0, 0.5, 1.0); return; }

  const vec2 K[6] = vec2[6](vec2(-1,-1), vec2(1,-1), vec2(1,1), vec2(-1,-1), vec2(1,1), vec2(-1,1));
  uint one = list[gl_VertexID / 6];
  int part = int(one & 63u), i = int(one >> 6), w = i * 10;

  From f = from[i];
  float m = uMixT;
  vec3  p       = mix(uintBitsToFloat(uvec3(was[w], was[w+1], was[w+2])), uintBitsToFloat(uvec3(now[w], now[w+1], now[w+2])), m);
  vec4  q0      = turnOf(was[w+3], was[w+4]), q = turnOf(now[w+3], now[w+4]);
  q = normalize(mix(dot(q0, q) < 0.0 ? -q0 : q0, q, m));
  float squeeze = mix(float(was[w+4] >> 16), float(now[w+4] >> 16), m) / 65535.0 * 8.0;
  float u       = mix(float(was[w+6] >> 16), float(now[w+6] >> 16), m) / 65535.0;
  vec3  outN    = mix(unpackSnorm4x8(was[w+7]).xyz, unpackSnorm4x8(now[w+7]).xyz, m);
  float broken  = mix(float(was[w+7] >> 24), float(now[w+7] >> 24), m) / 255.0;
  vec3  ax0     = unpackSnorm4x8(was[w+8]).xyz, axis = unpackSnorm4x8(now[w+8]).xyz;
  axis = normalize(mix(dot(ax0, axis) < 0.0 ? -ax0 : ax0, axis, m) + vec3(1e-5, 0.0, 0.0));
  float longer  = exp2(mix(float(was[w+8] >> 24), float(now[w+8] >> 24), m) / 255.0 * 3.0);

  float sh = mix(float(was[w+9] & 255u), float(now[w+9] & 255u), m) / 255.0;
  vShock = sh * sh;
  float T = u * u * 16.0 * uHeat;
  T = T / (1.0 + T / 9000.0);                       // what melting and boiling take up
  vBody    = int(f.pad.x);
  float Rb = (vBody == 0) ? uRadius.x : uRadius.y;
  float expo   = length(outN);
  float loose  = smoothstep(0.12, 0.7, broken);
  float sparse = (1.0 - smoothstep(0.24, 0.46, squeeze)) * loose;
  // What throws off dust: the thin, and every torn surface from the start.
  float spray = max(1.0 - smoothstep(0.34, 0.62, squeeze), smoothstep(0.10, 0.30, expo) * 0.9) * loose;
  // The matter round it, spread as thin as it now is and drawn out along the flow.
  float wide = mix(1.0, clamp(pow(max(squeeze, 0.02) / 0.6, -0.3333), 1.0, 2.2), loose);
  float along = mix(1.0, clamp(longer, 1.0, 5.0), loose);
  vec3  p0 = f.p.xyz;
  float r;
  vec3  wave = shockAt(p0, vBody);
  float lift = shockLift(wave) * (1.0 - loose);
  p += turn(q, normalize(p0 + 1e-6)) * lift * 0.035 * Rb;

  if (uMode == 2 && part > 0) {                        // haze: matter too fine to be drawn, as the glow stands for stars
    float k = f.p.w * 977.0 + float(part) * 13.7 + float(i % 4096);
    float z = h11(k) * 2.0 - 1.0, a = h11(k + 3.1) * 6.2831853, far = h11(k + 7.7);
    vec3  o = turn(q, vec3(sqrt(1.0 - z * z) * vec2(cos(a), sin(a)), z));
    float thin = 1.0 - smoothstep(0.34, 0.70, squeeze);
    if (part == 1) {
      r = uSpacing * mix(1.8, 3.4, h11(k + 5.3)) * wide;
      p += (o * far + axis * (h11(k + 9.1) * 2.0 - 1.0) * along) * uSpacing * wide;
      // With nothing round it, it is no ball of haze but a long faint streak.
      float alone = 1.0 - smoothstep(0.215, 0.32, squeeze);
      r *= mix(1.0, 1.5, alone);
      vLong = vec4(uViewRot * axis, mix(clamp(along, 1.2, 2.6), 4.5, alone));
      vBroken = loose * thin * mix(1.0, 0.16, alone);
    } else if (part == 3) {                            // dust lying on torn ground, of its own colour: where the one ends and the other begins is not to be seen
      r = uSpacing * mix(1.1, 2.0, h11(k + 5.3));
      p += (outN / max(expo, 0.2) * (0.25 + 0.75 * far) + o * 0.7) * uSpacing;
      vBroken = 2.6 * loose * smoothstep(0.12, 0.36, expo) * smoothstep(0.30, 0.52, squeeze);
    } else {
      float up = far * far * 4.5;
      r = uSpacing * (1.6 + 0.65 * up);
      p += (outN / max(expo, 0.2) * up + o * 1.2) * uSpacing;
      vBroken = loose * smoothstep(0.14, 0.40, expo) * (1.0 - 0.7 * thin) * smoothstep(0.215, 0.36, squeeze) / (1.0 + 0.35 * up);
      T /= 1.0 + 0.10 * up;
    }
    T *= 0.72 + 0.50 * h11(k + 21.7);
    vShock = 1.0;                                      // says it is haze
    vec3 C = uViewRot * p + uCentre;
    vBroken *= smoothstep(0.8, 3.0, -C.z / r);
    if (vBroken <= 0.01 || C.z > -r * vLong.w) { none(); return; }
    // How much of it is hidden, for all of it at once: cut pixel by pixel,
    // every flake in front of it was a hard dark hole in it.
    float seen = 0.0;
    for (int t = 0; t < 10; ++t) {
      float th = float(t) * 2.3999632, rr = sqrt((float(t) + 0.5) / 10.0) * 0.85 * r;
      vec4  c = uProj * vec4((C + vec3(cos(th), sin(th), 0.0) * rr) * uUnit, 1.0);
      vec2  at = clamp(c.xy / c.w * 0.5 + 0.5, 0.0, 1.0);
      float z0 = texelFetch(uSurface, ivec2(at * uFrontMax), 0).r;
      seen += z0 > 0.0 ? smoothstep(-0.6, 0.6, (uProj[3][2] / (z0 + uProj[2][2]) / uUnit + C.z) / r + 0.3) : 1.0;
    }
    vBroken *= seen * 0.1;
    if (vBroken <= 0.02) { none(); return; }
  } else if (uMode == 2) {
    vShock = 0.0;
    r = uSpacing * 2.6 * wide;
    vBroken = loose * smoothstep(0.10, 0.40, expo) * smoothstep(0.2135, 0.235, squeeze);
    // Dust and spray thrown up where the shock came by.
    float up = wave.x > 0.0 ? smoothstep(0.0, 0.12, wave.x) * exp(-wave.x * 1.5) * smoothstep(0.15, 0.7, wave.y) * (1.0 - loose) * smoothstep(0.16, 0.30, expo) : 0.0;
    vSparse = up / max(up + vBroken, 1e-4);
    if (up > vBroken) { r = uSpacing * 2.4; p += turn(q, normalize(p0 + 1e-6)) * uSpacing * (0.2 + 1.1 * min(wave.x, 1.0)); }
    vBroken = max(vBroken, up);
    vec3 C = uViewRot * p + uCentre;
    vBroken *= smoothstep(0.6, 2.0, -C.z / r);       // not while the camera is in it
    if (vBroken <= 0.01 || C.z > -r) { none(); return; }
  } else if (part == 0 || part == 63) {
    r = uSpacing * mix(1.15, 1.50, loose) * mix(1.0, wide, 0.5) * mix(1.0, 0.42, sparse * sparse);
    // Drawn out by the flow, so that a thin stream is a thread and not beads.
    float L = mix(1.0, clamp(along * 1.25, 1.0, 2.8), loose * (1.0 - 0.6 * sparse));
    r *= pow(L, -0.40);
    vLong = vec4(uViewRot * axis, L);
    vBroken = broken;
    // At the surface it ends where the ground does: flat, or every piece is a dome.
    if (part == 0) vTop = mix(1.6 * r * L, min((1.0 - length(p0)) * Rb, 0.5 * uSpacing) + 0.08 * uSpacing, smoothstep(0.12, 0.28, expo) * (1.0 - sparse));
  } else {
    float k = f.p.w * 977.0 + float(part) * 13.7 + float(i % 4096);
    float z = h11(k) * 2.0 - 1.0, a = h11(k + 3.1) * 6.2831853, l = pow(h11(k + 7.7), 0.3333);
    vec3  o = vec3(sqrt(1.0 - z * z) * vec2(cos(a), sin(a)), z) * l * uSpacing;
    p0 += o / Rb;
    vec3 d = turn(q, o) * 1.5;
    float da = dot(d, axis);
    d = (d - axis * da) * inversesqrt(along) + axis * da * along;
    p += d * wide;
    // Some are thrown well clear of the ground they come from.
    float fling = h11(k + 23.1); fling = max(fling - 0.45, 0.0) / 0.55;
    p += (outN / max(expo, 0.2) + d / uSpacing * 0.45) * uSpacing * 7.0 * fling * fling * fling * loose * smoothstep(0.12, 0.35, expo);
    float h = h11(k + 11.3);
    r = uSpacing * (mix(0.020, 0.070, h * h * h) + 0.06 * pow(h, 18.0)) * spray * clamp(uBits - float(part) + 1.0, 0.0, 1.0);
    if (r < uSpacing * 0.004) { none(); return; }
    vBroken = broken;
    T *= 0.55 + 0.85 * h11(k + 17.9);                  // no two alike: the grain of molten matter
  }

  if (part == 63 && uMode != 2) p -= outN / max(expo, 0.3) * 0.7 * uSpacing;      // inward, or it shows past the outline
  vec3 C = uViewRot * p + uCentre;
  if (part == 63 && uMode != 2) {                     // behind the surface, whatever lies there
    float back = 1.0 + 4.5 * uSpacing / max(-C.z, 0.3 * uSpacing);
    C *= back; r *= back;
    outN = turn(q, normalize(f.p.xyz + 1e-6)); expo = 1.0;
    if (loose < 0.5 && -C.z > 14.0 * uSpacing && dot(uViewRot * outN, normalize(C)) > 0.25) { none(); return; }        // the far half: never seen through a gap
  }
  if (C.z > -0.2 * r * vLong.w) { none(); return; }
  r = max(r, uMode == 2 ? 0.0 : 0.7 * uPix * -C.z);
  float reach = r * vLong.w;
  // Fitted to the piece: as long as it looks from here, and no wider than it is.
  vec2  k2 = K[gl_VertexID % 6] * 1.06;
  float side = length(vLong.xy);
  vec2  lie = side > 1e-3 ? vLong.xy / side : vec2(1.0, 0.0);
  float far = r * sqrt(side * side * vLong.w * vLong.w + 1.0 - side * side);
  // Off to the side of the view its far end leans outward.
  float lean = 1.0 + 0.5 * reach / max(-C.z, 1e-3);
  vE = (lie * k2.x * far + vec2(-lie.y, lie.x) * k2.y * r) * (vLong.w > 1.01 ? lean : 1.0);
  vC = C; vR = r; vP0 = p0; vQ = q; if (uMode != 2) vSparse = sparse;
  // Only what lies at the surface knows which way is out of it. What has been
  // churned up from inside, and what lines a dent, faces anywhere, and came out
  // as black holes: near the planet it faces away from its middle.
  vec3  off = C - uHeart, up = normalize(off + 1e-6), own = uViewRot * (outN / max(expo, 1e-4));
  float near = 1.0 - smoothstep(1.2, 1.8, length(off) / uRadius.x);
  float trust = smoothstep(0.10, 0.45, expo) * mix(1.0, 0.75 * smoothstep(-0.1, 0.8, dot(own, up)), near);
  // What has come up from under the crust is molten, and small things cool first.
  if (uMode == 2 || uMode == 4) T = max(T, innerHeat(1.0 - length(p0), vBody) * mix(0.55, 0.85, exp(-max(uSince, 0.0) / 8.0)));
  vT = T;
  vOut = normalize(mix(up, own, mix(1.0, trust, max(loose, near * smoothstep(0.02, 0.12, broken)))) + 1e-5);
  vec4 clip = uProj * vec4((C + vec3(vE, 0.0)) * uUnit, 1.0);
  // The depth of its nearest point: a pixel only lies further, so what is
  // hidden can be thrown out before it is worked out.
  // In the front pass everything is set back by at least 1.2 radii.
  float nz = min(C.z + (uMode == 2 ? 0.0 : reach) - (uMode == 0 ? 1.2 * r : 0.0), C.z * 0.02) * uUnit;
  clip.z = clamp((uProj[2][2] * nz + uProj[3][2]) / -nz, 0.0, 1.0) * clip.w;
  gl_Position = clip;
}
