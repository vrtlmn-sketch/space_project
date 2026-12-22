#version 460 core
layout(depth_less) out float gl_FragDepth;
layout(location = 0) out vec4 outAlbedo;      // colour x weight, weight
layout(location = 1) out vec4 outNormal;      // normal x weight, heat x weight
layout(location = 2) out vec4 outPlace;       // place in its planet x weight (+4 in x: the second), unbroken x weight (minus: the second)

in vec2 vE;
flat in vec3  vC;
flat in float vR;
flat in vec3  vP0;
flat in vec4  vQ;
flat in vec3  vOut;
flat in float vT;
flat in float vBroken;
flat in float vSparse;
flat in float vShock;
flat in int   vBody;
flat in vec4  vLong;
flat in float vTop;

uniform mat4  uProj;
uniform float uUnit;
uniform vec2  uRadius;
uniform float uSpacing;
uniform float uPix;          // a pixel at distance 1
uniform int   uMode;
uniform float uHazeOf;
uniform sampler2D uSurface;    // the surface, for the mist
uniform vec2  uFrontScale, uFrontMax;
uniform sampler2D uTex0, uTex1, uNorm0, uNorm1;
uniform vec4  uHas;          // has a picture (2), strength of its relief (2)
uniform vec3  uColor[2];
#include "collision_light.glsl"
#include "collision_shock.glsl"
#include "collision_inner.glsl"

vec3 turnBack(vec4 q, vec3 v) { vec3 a = -q.yzw; return v + 2.0 * cross(a, cross(a, v) + q.x * v); }
vec3 turn(vec4 q, vec3 v)     { return v + 2.0 * cross(q.yzw, cross(q.yzw, v) + q.x * v); }

float h31(vec3 p) { p = fract(p * 0.1031); p += dot(p, p.zyx + 31.32); return fract((p.x + p.y) * p.z); }
vec4 noiseD(vec3 x) {                                  // smooth noise and its slope
  vec3 i = floor(x), f = fract(x), u = f * f * (3.0 - 2.0 * f), du = 6.0 * f * (1.0 - f);
  float a = h31(i), b = h31(i + vec3(1,0,0)), c = h31(i + vec3(0,1,0)), d = h31(i + vec3(1,1,0));
  float e = h31(i + vec3(0,0,1)), g = h31(i + vec3(1,0,1)), h = h31(i + vec3(0,1,1)), k = h31(i + vec3(1,1,1));
  float k1 = b - a, k2 = c - a, k3 = e - a, k4 = a - b - c + d, k5 = a - c - e + h, k6 = a - b - e + g, k7 = -a + b + c - d + e - g - h + k;
  return vec4(a + k1*u.x + k2*u.y + k3*u.z + k4*u.x*u.y + k5*u.y*u.z + k6*u.z*u.x + k7*u.x*u.y*u.z,
              du * vec3(k1 + k4*u.y + k6*u.z + k7*u.y*u.z, k2 + k5*u.z + k4*u.x + k7*u.z*u.x, k3 + k6*u.x + k5*u.y + k7*u.x*u.y));
}

void main() {
  float loose = smoothstep(0.12, 0.7, vBroken);
  if (uMode == 2) {                                    // dust between the pieces
    float side = length(vLong.xy), al = side > 1e-3 ? dot(vE, vLong.xy) / side : 0.0;
    float r2 = (dot(vE, vE) - al * al * (1.0 - 1.0 / (side * side * vLong.w * vLong.w + 1.0 - side * side))) / (vR * vR);
    if (r2 > 1.0) discard;
    gl_FragDepth = 0.5;
    if (vShock > 0.5) {                                // haze: faint, wide, and warm with what it is of
      float n = 0.5;
      if (vR > 14.0 * uPix * -vC.z) n = noiseD((vP0 + turnBack(vQ, transpose(uViewRot) * vec3(vE, 0.0)) / (vBody == 0 ? uRadius.x : uRadius.y)) * 6.0 + 11.0).x;
      vec3  l = vec3(uLightCount == 0 ? 0.30 : 0.0);
      for (int i = 0; i < min(uLightCount, 8); ++i) l += uLightCol[i] * 0.30;
      l += glowAll(vC) * 0.30;
      float hot = smoothstep(1400.0, 4500.0, vT);
      float a = 1.0 - pow(1.0 - min(0.060 * (exp(-3.0 * r2) - 0.0498) * vBroken * (0.35 + 1.3 * n), 0.5), uHazeOf);
      l = l * mix(vec3(0.44, 0.31, 0.22), vec3(0.80, 0.60, 0.44), hot) + glow(vT) * 1.6 + mix(vec3(1.0, 0.20, 0.05), vec3(1.0, 0.62, 0.28), smoothstep(2600.0, 5600.0, vT)) * 0.2 * hot * glowLight(vT) * uHotGain;
      outAlbedo = vec4((uRealistic != 0 ? l : min(l, vec3(1.0))) * a, a * 0.7);
      outNormal = outPlace = vec4(0.0);
      return;
    }
    // Behind the surface it is hidden, and it fades into it without an edge.
    float z0 = texelFetch(uSurface, min(ivec2(gl_FragCoord.xy * uFrontScale), ivec2(uFrontMax)), 0).r;
    float gone = z0 > 0.0 ? smoothstep(-0.5, 0.5, (uProj[3][2] / (z0 + uProj[2][2]) / uUnit + vC.z) / vR + 0.5) : 1.0;
    float a = (exp(-3.0 * r2) - 0.0498) * vBroken * gone;
    if (a < 0.002) discard;
    // Wisps: folds of a field fixed in the matter, so they are carried along with it.
    float Rb = vBody == 0 ? uRadius.x : uRadius.y;
    vec3  q = vP0 + turnBack(vQ, transpose(uViewRot) * vec3(vE, 0.0)) / Rb;
    vec4  n0 = noiseD(q * 5.0 + 3.0);
    vec4  n1 = noiseD(q * 11.0 + n0.yzw * 0.9);
    float wisp = 1.0 - abs(2.0 * n1.x - 1.0); wisp *= wisp;
    a *= mix(0.25 + 1.9 * wisp * (0.5 + n0.x), 0.6 + 0.8 * n1.x, vSparse);
    vec3 c = vec3(0.0);
    for (int i = 0; i < min(uLightCount, 8); ++i) c += uLightCol[i] * 0.30;
    if (uLightCount == 0) c = vec3(0.30);
    c += glowAll(vC) * 0.30;
    float hot = smoothstep(1500.0, 5000.0, vT);
    c = c * mix(mix(vec3(0.36, 0.25, 0.18), vec3(0.85, 0.70, 0.58), hot), vec3(0.62, 0.55, 0.48), vSparse)
      + (glow(vT) * 1.5 + mix(vec3(1.0, 0.26, 0.08), vec3(1.0, 0.72, 0.48), smoothstep(3000.0, 6000.0, vT)) * 0.2 * hot * wisp * glowLight(vT) * uHotGain) * (1.0 - vSparse);
    a = 1.0 - pow(1.0 - min(mix(0.11, 0.20, max(hot, vSparse)) * a, 0.7), uHazeOf);
    outAlbedo = vec4((uRealistic != 0 ? c : min(c, vec3(1.0))) * a, a);
    outNormal = outPlace = vec4(0.0);
    return;
  }

  if (uMode == 4) {                                    // a bit of rock or melt, straight into the scene
    float px = uPix * -vC.z, r = length(vE) / vR, edge = 1.0;
    vec3  m = turnBack(vQ, transpose(uViewRot) * vec3(vE, 0.0)) / vR;
    if (vR > 2.0 * px) edge = 0.45 + 0.75 * noiseD(m * 1.9 + vP0 * 91.0).x;
    float a = vR < 1.5 * px ? 1.0 - 0.5 * r * r : 1.0 - smoothstep(edge - 1.5 * px / vR, edge, r);
    if (r > 1.0 || a < 0.08) discard;
    float z = vC.z * uUnit;
    gl_FragDepth = clamp((uProj[2][2] * z + uProj[3][2]) / -z, 0.0, 1.0);
    vec3 N = normalize(vec3(vE / vR, sqrt(max(1.0 - r * r, 0.05))) + (vR > 4.0 * px ? (noiseD(m * 4.0 + vP0 * 91.0).yzw) * 0.35 : vec3(0.0)));
    vec3 rock = mix(vec3(0.27, 0.185, 0.135), vec3(0.17, 0.155, 0.145), h31(vP0 * 731.0)), c = vec3(0.0);
    for (int i = 0; i < min(uLightCount, 8); ++i) c += rock * uLightCol[i] * (max(dot(N, uViewRot * uLightDir[i]), 0.0) * 0.95 + 0.02);
    if (uLightCount == 0) c = rock * max(dot(N, normalize(uViewRot * vec3(0.0, 1.0, 1.0))), 0.05);
    c += rock * glowOn(vC, N);
    c += glow(vT * (0.90 + 0.20 * N.z));
    outAlbedo = vec4((uRealistic != 0 ? c : min(c, vec3(1.0))) * a, a);
    outNormal = outPlace = vec4(0.0);
    return;
  }

  if (uMode == 1 && gl_FragCoord.z < texelFetch(uSurface, ivec2(gl_FragCoord.xy), 0).r) discard;      // its nearest point is hidden: before any work
  float Rb = (vBody == 0) ? uRadius.x : uRadius.y;
  mat3 back = transpose(uViewRot);
  vec3 e = vec3(vE, 0.0), d = normalize(vC + e);
  // Worked out with the stretch taken back out, where the piece is a ball.
  vec3  un = vLong.xyz * (1.0 - 1.0 / vLong.w);
  vec3  es = e - un * dot(e, vLong.xyz), ds = d - un * dot(d, vLong.xyz);
  float A = dot(ds, ds), b = dot(es, ds) / A, D = b * b - (dot(es, es) - vR * vR) / A;
  if (D <= 0.0) discard;
  float sD = sqrt(D), tin = -b - sD, tout = -b + sD;
  // A piece of an unbroken planet is cut by the planet's surface. One that has
  // come loose is no longer.
  vec3  o0 = vP0 + turnBack(vQ, back * es) / Rb;
  vec3  d0 = turnBack(vQ, back * ds);
  float sky = 1.0 + smoothstep(0.10, 0.45, vBroken) * 1.4 * uSpacing / Rb;
  float pb = dot(o0, d0) / A, pD = pb * pb - (dot(o0, o0) - sky * sky) / A;
  if (pD <= 0.0) discard;
  float sP = sqrt(pD), pin = (-pb - sP) * Rb, pout = (-pb + sP) * Rb;
  float t = max(tin, pin), dn = dot(d, vOut), flat1 = (vTop - dot(e, vOut)) / (abs(dn) < 1e-4 ? 1e-4 : dn);
  if (dn < 0.0) t = max(t, flat1); else tout = min(tout, flat1);
  if (t > min(tout, pout)) discard;

  vec3 hit = vC + e + d * t;
  if (hit.z > -0.05 * vR) discard;                   // the camera is in it: what is beyond is seen, or it hides everything and shows nothing
  vec3 at  = o0 + d0 * (t / Rb);                       // the same point in the planet as it was
  float px = uPix * -hit.z;                            // a pixel here, in planet radii

  // Its weight falls to nothing at its rim, so its outline is never seen where
  // it has neighbours; where it has none, the edge is torn and not round.
  float rho2 = 1.0 - D * A / (vR * vR);
  // Torn at every size at once, whatever size the pieces are; and as the matter
  // thins out it goes to flakes and threads along the same tears.
  float edge = 1.0;
  if (loose > 0.0 && vR > 2.0 * px) {
    bool  bit = vR < 0.5 * uSpacing;
    float f0 = bit ? Rb / vR * 2.1 : 0.75 * Rb / uSpacing;
    float rag = noiseD(at * f0 + 7.0).x * (bit ? 1.0 : 0.46);
    if (!bit) rag += noiseD(at * f0 * 2.7 + 17.0).x * 0.31 + (f0 * 6.5 * px < 0.6 * Rb ? noiseD(at * f0 * 6.5 + 29.0).x : 0.5) * 0.23;
    rag = clamp((rag - 0.5) * (bit ? 1.0 : 1.9) + 0.5, 0.0, 1.0);
    edge = bit ? mix(1.0, 0.12 + 1.45 * rag, loose) : mix(1.0, 0.36 + 1.05 * rag, loose) * (1.0 - vSparse * clamp(1.95 - 1.75 * rag, 0.0, 1.0));
  }
  if (edge < 0.05) discard;
  float w = 1.0 - rho2 / (edge * edge);
  if (vR < 1.2 * px) w = 1.0 - 0.5 * rho2;             // a speck
  if (w < (uMode == 0 ? 0.16 : 0.02)) discard;
  w *= w;
  if (uMode == 1 && loose > 0.0) {                                    // comes in and goes out by degrees, as it nears the front
    float z0 = texelFetch(uSurface, ivec2(gl_FragCoord.xy), 0).r;
    w *= smoothstep(0.0, 0.35 * loose * vR, hit.z - (z0 > 0.0 ? -uProj[3][2] / (z0 + uProj[2][2]) / uUnit : -1e9));
    if (w < 1e-4) discard;
  }

  float z = (hit.z - (uMode == 0 ? mix(1.2, 1.9, loose * (1.0 - vSparse)) * vR : 0.0)) * uUnit;
  gl_FragDepth = clamp((uProj[2][2] * z + uProj[3][2]) / -z, 0.0, 1.0);
  if (uMode == 0) { outAlbedo = outNormal = outPlace = vec4(0.0); return; }

  vec3  dir  = normalize(at);
  float deep = (1.0 - length(at)) * Rb / uSpacing;     // under the surface, in particles
  bool  first = (vBody == 0);

  // Rock: lumps in lumps, each size dropped before it is finer than a pixel.
  float f1 = 3.0 * Rb / uSpacing * 0.35, f2 = f1 * 3.3, f3 = f2 * 3.1;
  float k2 = 1.0 - smoothstep(0.15, 0.5, px / Rb * f2), k3 = 1.0 - smoothstep(0.15, 0.5, px / Rb * f3);
  vec4 n1 = vec4(0.5, 0.0, 0.0, 0.0), n2 = n1, n3 = n1;
  if (vBroken > 0.04) {
    n1 = noiseD(at * f1);
    if (k2 > 0.0) n2 = mix(n2, noiseD(at * f2 + 3.0), k2);
    if (k3 > 0.0 && vSparse > 0.0) n3 = mix(n3, noiseD(at * f3 + 5.0), k3);
  }
  float lump = n1.x * 0.45 + n2.x * 0.33 + n3.x * 0.22;
  vec3  bump = n1.yzw * 0.45 + n2.yzw * 0.40 + n3.yzw * 0.32;

  vec2 uv = vec2(atan(dir.z, dir.x) / 6.2831853, acos(clamp(dir.y, -1.0, 1.0)) / 3.14159265);
  if (uv.x < 0.0) uv.x += 1.0;
  vec3 crust = uColor[vBody];
  if ((first ? uHas.x : uHas.y) > 0.0) {
    float lod = max(log2(max(float(first ? textureSize(uTex0, 0).y : textureSize(uTex1, 0).y) * px / (Rb * 3.14159265), 1e-4)), 0.0);
    crust = first ? textureLod(uTex0, uv, lod).rgb : textureLod(uTex1, uv, lod).rgb;
  }
  float lum = dot(crust, vec3(0.299, 0.587, 0.114));
  float sea = smoothstep(0.02, 0.14, crust.b - max(crust.r, crust.g)) * (1.0 - smoothstep(0.32, 0.60, lum));
  crust = mix(crust, mix(crust * 0.32, vec3(0.20, 0.19, 0.18), loose), sea);      // torn sea floor is rock: the water goes up as steam
  vec3 skinN = dir;
  float relief = first ? uHas.z : uHas.w;
  if (relief > 0.0 && loose < 1.0) {
    float nl = max(log2(max(float(first ? textureSize(uNorm0, 0).y : textureSize(uNorm1, 0).y) * px / (Rb * 3.14159265), 1e-4)), 0.0);
    vec3 m = (first ? textureLod(uNorm0, uv, nl).xyz : textureLod(uNorm1, uv, nl).xyz) * 2.0 - 1.0;
    m = normalize(vec3(m.xy * relief * 4.0, max(m.z, 1e-4)));
    vec3 east = normalize(vec3(-dir.z, 0.0, dir.x) + 1e-6), down = cross(dir, east);
    if (down.y > 0.0) down = -down;
    skinN = normalize(east * m.x + down * m.y + dir * m.z);
  }

  // Seas and forests are a film: what has been torn up is rock and dust.
  float whole = 1.0 - smoothstep(0.02, 0.62, vBroken + 0.5 * (lump - 0.5) * loose);
  vec3 dust = mix(vec3(0.27, 0.165, 0.105), vec3(0.19, 0.16, 0.145), n1.x);
  dust = mix(dust, mix(vec3(dot(crust, vec3(0.299, 0.587, 0.114))), crust, 0.35), 0.22);      // a little of its colour, or it reads as green slime
  dust = mix(dust, vec3(0.25, 0.235, 0.23), smoothstep(0.46, 0.52, 1.0 - length(at)) * 0.7);      // the iron
  dust *= 0.72 + 0.56 * lump;
  float top = 1.0 - smoothstep(0.25, 0.60, deep + 0.35 * (lump - 0.5));
  // Ground the shock has been through is broken and bare, also where it tears later.
  vec3 sk = shockAt(dir, vBody);
  float bare = sk.x > 0.0 ? smoothstep(0.05, 0.40, sk.y) * smoothstep(0.0, 0.15, sk.x) : 0.0;
  vec3 torn = mix(dust, mix(crust, dust, 0.92 * bare) * (0.8 + 0.4 * lump), top * (1.0 - smoothstep(0.15, 0.75, vBroken)));
  vec3 albedo = mix(torn, mix(crust, dust, 0.92 * bare * smoothstep(0.05, 0.9, sk.x)), whole);
  float burnt = smoothstep(1500.0, 4500.0, vT);
  albedo = mix(albedo, dust * vec3(0.75, 0.55, 0.45), burnt * (1.0 - whole) * 0.6);

  // Solid matter faces out of itself, not out of each particle.
  vec3 ball = es + ds * t;
  ball = normalize(ball - un * dot(ball, vLong.xyz));
  vec3 N = normalize(mix(vOut, ball, mix(0.10, 0.75, vSparse)) + 1e-5);
  if (dot(N, -d) < -0.2) N = ball;
  vec3 g = uViewRot * turn(vQ, bump);
  g -= N * dot(g, N);
  N = normalize(N - g * mix(0.07, 0.16, smoothstep(14.0, 50.0, vR / px)) * loose);
  // Ground keeps the facing it had in its planet only while it has not been
  // tipped over: from then on, its relief goes on the way it faces now.
  vec3 was = uViewRot * turn(vQ, dir), rough = uViewRot * turn(vQ, skinN) - was;
  N = normalize(mix(N, was, whole * smoothstep(0.55, 0.88, dot(was, vOut) / max(length(vOut), 1e-4))) + rough * whole * (1.0 - bare) * (1.0 - smoothstep(0.02, 0.14, vBroken)));      // its old mountains do not outlive it

  // Molten matter: hotter along the folds it has been stirred into.
  float fold = 1.0 - abs(2.0 * n1.x - 1.0) * 1.6; fold = max(fold, 0.0) * max(1.0 - abs(2.0 * n2.x - 1.0) * 1.2, 0.0);
  // Close up the folds are seen for what they are: dark skin, bright between.
  float close = smoothstep(14.0, 50.0, vR / px) * loose;
  float T = vT * (0.86 + 0.28 * lump) * (1.0 - close * 0.50 * (smoothstep(0.35, 0.70, n2.x * 0.6 + n1.x * 0.4) - 0.35));
  // Solid ground glows only with what it has been heated by, and through its cracks.
  float ground = 300.0 + max(vT - 1250.0, 0.0) * (0.95 + 0.5 * (lump - 0.5));
  T = mix(T, ground, max(top, whole));
  T *= mix(1.0, 0.84 + 0.42 * fold * fold, loose);
  // Under the crust it is molten, whatever it has been through. The crust goes
  // in patches as the ground is pulled about: the pattern is fixed in the
  // planet, and an opening only ever grows.
  // Not all of it is as hot: red here and yellow there, over wide stretches.
  if (loose > 0.0) {
    float vary = noiseD(at * 3.1 + 41.0).x * 0.65 + noiseD(at * 7.3 + 13.0).x * 0.35;
    vary = clamp((vary - 0.5) * 2.2 + 0.5, 0.0, 1.0);
    T *= mix(1.0, 0.66 + 0.50 * vary, loose);
  }
  float m = vBody == 0 ? uInner.x : uInner.y;
  if (m > 0.0 && vBroken > 0.02) {
    float grain = clamp((n1.x * 0.50 + n2.x * 0.34 + (k3 > 0.0 ? mix(0.5, noiseD(at * f3 + 5.0).x, k3) : 0.5) * 0.16 - 0.5) * 1.9 + 0.5, 0.0, 1.0);
    float gone = smoothstep(0.02, 0.62, vBroken) * 0.92;
    float open = (1.0 - smoothstep(gone - 0.10, gone + 0.06, grain)) * smoothstep(0.03, 0.12, vBroken);
    float from = mix(1.0 - length(vP0), 1.0 - length(at), 0.4);
    float bared = max(smoothstep(0.05, 0.17, from), open);
    // Where it has been bare for a while it skins over, dark in places.
    float Tin = innerHeat(max(from, 0.18), vBody) * (0.80 + 0.40 * grain) * (0.74 + 0.40 * noiseD(at * 3.1 + 41.0).x) * mix(0.80, 1.0, exp(-max(uSince, 0.0) / 25.0));
    T = max(T, Tin * bared * smoothstep(0.03, 0.20, vBroken));
    albedo *= mix(1.0, mix(0.55, 0.30, bared), m * smoothstep(0.03, 0.30, vBroken));
  }
  T = max(T, (4600.0 + 2600.0 * lump) * smoothstep(0.05, 0.34, vShock + 0.10 * (lump - 0.5)) * (1.0 - 0.75 * vSparse) * exp(-max(uSince, 0.0) / 2.5));                      // struck this moment
  // Where in which planet it is from: what the ground's own detail is drawn by.
  outPlace = vec4(at + vec3(vBody == 0 ? 0.0 : 4.0, 0.0, 0.0), vBody == 0 ? whole : -whole) * w;
  outAlbedo = vec4(albedo, 1.0) * w;
  outNormal = vec4(N, T * 0.001) * w;
}
