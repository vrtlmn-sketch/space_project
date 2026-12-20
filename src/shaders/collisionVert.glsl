#version 460 core
// Planets in a collision (collision.cpp): no vertex input, everything is read
// from the two buffers. Each particle is one large ball and seven smaller
// pieces that only show once its part of the planet has broken up.
struct From { vec4 p; vec4 pad; };                 // where in its planet (radius 1) it came from, seed; which planet
struct Now  { vec3 p; uint q0; uint q1; uint v0; uint v1; uint n; };      // place; turn and squeeze; speed and heat; outward, broken
layout(std430, binding = 10) readonly buffer FromBuf { From from[]; };
layout(std430, binding = 11) readonly buffer NowBuf  { Now  now[]; };
layout(std430, binding = 12) readonly buffer ListBuf { uint list[]; };        // what to draw: particle * 8 + piece

uniform mat4  uProj;
uniform mat3  uViewRot;
uniform vec3  uCentre;       // the pair's centre of mass in view space, in planet radii
uniform float uUnit;         // AU per planet radius
uniform float uSpacing;
uniform vec2  uRadius;
uniform float uHeat;         // kelvin per unit of heat
uniform int   uHaze;

out vec2 vE;                 // from the centre of the ball, across the view
flat out vec3  vC;
flat out float vR;
flat out vec3  vP0;
flat out vec4  vQ;
flat out vec3  vOut;
flat out float vT;
flat out float vBroken;
flat out float vSeed;
flat out int   vBody;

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
  const vec2 K[6] = vec2[6](vec2(-1,-1), vec2(1,-1), vec2(1,1), vec2(-1,-1), vec2(1,1), vec2(-1,1));
  uint one = list[gl_VertexID / 6];
  int part = int(one & 7u), i = int(one >> 3);
  vE = vec2(0.0); vC = vOut = vP0 = vec3(0.0); vR = vT = vBroken = vSeed = 0.0; vQ = vec4(1,0,0,0); vBody = 0;

  From f = from[i];
  Now  s = now[i];
  vec3  outN   = unpackSnorm4x8(s.n).xyz;
  float broken = float(s.n >> 24) / 255.0;
  float squeeze = float(s.q1 >> 16) / 65535.0 * 8.0;
  float expo   = length(outN);
  if (expo < 0.10 && squeeze > 0.80) { none(); return; }      // buried

  float u = float(s.v1 >> 16) / 65535.0;
  float T = u * u * 16.0 * uHeat;
  T = T / (1.0 + T / 9000.0);                       // what melting and boiling take up
  vec4  q  = turnOf(s.q0, s.q1);
  vBody    = int(f.pad.x);
  float Rb = (vBody == 0) ? uRadius.x : uRadius.y;
  float loose = smoothstep(0.12, 0.7, broken);
  vec3  p = s.p, p0 = f.p.xyz;
  float r;

  if (uHaze != 0) {
    float hot = smoothstep(1700.0, 4200.0, T) * loose * smoothstep(0.12, 0.45, expo);
    if (hot <= 0.01) { none(); return; }
    r = uSpacing * 3.4;
    vBroken = hot;
  } else if (part == 0) {
    r = uSpacing * mix(1.15, 0.55, smoothstep(0.35, 0.9, broken) * smoothstep(0.12, 0.5, expo));
    vBroken = broken;
  } else {
    if (loose <= 0.02) { none(); return; }
    float k = f.p.w * 977.0 + float(part) * 13.7 + float(i % 4096);
    float z = h11(k) * 2.0 - 1.0, a = h11(k + 3.1) * 6.2831853, l = pow(h11(k + 7.7), 0.45);
    vec3  o = vec3(sqrt(1.0 - z * z) * vec2(cos(a), sin(a)), z) * l * uSpacing * 0.85;
    p0 += o / Rb;
    p  += turn(q, o) * mix(1.0, clamp(pow(max(squeeze, 0.02), -0.3333), 1.0, 3.0), loose);
    r   = uSpacing * mix(0.11, 0.44, h11(k + 11.3) * h11(k + 5.9)) * loose;
    if (length(p0) > 1.0) p0 *= 0.99 / length(p0);
    vBroken = broken;
  }

  vec3 C = uViewRot * p + uCentre;
  if (C.z > -0.2 * r) { none(); return; }
  vE = K[gl_VertexID % 6] * r * 1.12;
  vC = C; vR = r; vP0 = p0; vQ = q; vT = T;
  vOut  = uViewRot * (outN / max(expo, 1e-4));
  vSeed = f.p.w;
  vec4 clip = uProj * vec4((C + vec3(vE, 0.0)) * uUnit, 1.0);
  // The depth of the ball's nearest point: the fragment only goes further, so
  // what is hidden can be thrown out before it is shaded.
  float nz = min(C.z + r, C.z * 0.02) * uUnit;
  clip.z = clamp((uProj[2][2] * nz + uProj[3][2]) / -nz, 0.0, 1.0) * clip.w;
  gl_Position = clip;
}
