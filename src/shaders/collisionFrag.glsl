#version 460 core
layout(depth_less) out float gl_FragDepth;
out vec4 FragColor;

in vec2 vE;
flat in vec3  vC;
flat in float vR;
flat in vec3  vP0;
flat in vec4  vQ;
flat in vec3  vOut;
flat in float vT;
flat in float vBroken;
flat in float vSeed;
flat in int   vBody;

uniform mat4  uProj;
uniform mat3  uViewRot;
uniform float uUnit;
uniform vec2  uRadius;
uniform float uSpacing;
uniform float uPix;          // a pixel at distance 1
uniform int   uLightCount;
uniform vec3  uLightDir[8];
uniform vec3  uLightCol[8];
uniform int   uRealistic;
uniform int   uHaze;
uniform sampler2D uTex0, uTex1, uNorm0, uNorm1;
uniform vec4  uHas;          // has a picture (2), strength of its relief (2)
uniform vec3  uColor[2];

vec3 turnBack(vec4 q, vec3 v) { vec3 a = -q.yzw; return v + 2.0 * cross(a, cross(a, v) + q.x * v); }
vec3 turn(vec4 q, vec3 v)     { return v + 2.0 * cross(q.yzw, cross(q.yzw, v) + q.x * v); }

float h31(vec3 p) { p = fract(p * 0.1031); p += dot(p, p.zyx + 31.32); return fract((p.x + p.y) * p.z); }
float noise(vec3 x) {
  vec3 i = floor(x), f = fract(x); f = f * f * (3.0 - 2.0 * f);
  return mix(mix(mix(h31(i), h31(i + vec3(1,0,0)), f.x), mix(h31(i + vec3(0,1,0)), h31(i + vec3(1,1,0)), f.x), f.y),
             mix(mix(h31(i + vec3(0,0,1)), h31(i + vec3(1,0,1)), f.x), mix(h31(i + vec3(0,1,1)), h31(i + vec3(1,1,1)), f.x), f.y), f.z);
}
vec3 blackbody(float T) {
  float t = clamp(T, 1000.0, 6600.0) / 100.0;
  return vec3(1.0, clamp(0.39008 * log(t) - 0.63184, 0.0, 1.0), t <= 19.0 ? 0.0 : clamp(0.54321 * log(t - 10.0) - 1.19625, 0.0, 1.0));
}
vec3 glow(float T) {
  float b = smoothstep(1100.0, 5200.0, T);
  return blackbody(min(T * 0.60, 3200.0)) * (0.40 * b * b + 0.45 * smoothstep(5200.0, 9000.0, T));
}

void main() {
  if (uHaze != 0) {
    float r2 = dot(vE, vE) / (vR * vR);
    if (r2 > 1.0) discard;
    float a = exp(-3.5 * r2) - 0.0302;
    gl_FragDepth = gl_FragCoord.z;
    vec3 c = glow(vT) * a * vBroken * 0.10;
    FragColor = vec4(uRealistic != 0 ? c : min(c, vec3(0.1)), 1.0);
    return;
  }
  float Rb = (vBody == 0) ? uRadius.x : uRadius.y;
  vec3 e = vec3(vE, 0.0), d = normalize(vC + e);
  // Where the line of sight is inside the ball...
  float b = dot(e, d), D = b * b - dot(e, e) + vR * vR;
  if (D <= 0.0) discard;
  float sD = sqrt(D), tin = -b - sD, tout = -b + sD;
  // ...and inside the planet as it was. A piece is what is in both, so its one
  // side is the planet's surface and the rest is torn rock.
  vec3  o0 = vP0 + turnBack(vQ, transpose(uViewRot) * e) / Rb;
  vec3  d0 = turnBack(vQ, transpose(uViewRot) * d);
  float pb = dot(o0, d0), pD = pb * pb - dot(o0, o0) + 1.0;
  if (pD <= 0.0) discard;
  float sP = sqrt(pD), pin = (-pb - sP) * Rb, pout = (-pb + sP) * Rb;
  bool  skin = pin > tin;
  float t = max(tin, pin);
  if (t > min(tout, pout)) discard;

  vec3 hit = vC + e + d * t;
  float z = hit.z * uUnit;
  gl_FragDepth = clamp((uProj[2][2] * z + uProj[3][2]) / -z, 0.0, 1.0);

  vec3 at = o0 + d0 * (t / Rb);                    // the same point in the planet as it was
  float loose = smoothstep(0.12, 0.7, vBroken);
  float px = uPix * -hit.z;                         // a pixel here, in planet radii
  float fine = 1.0 - smoothstep(0.004, 0.02, px);   // small detail fades out before it is finer than a pixel
  float n1 = noise(at * 17.0 + vSeed * 3.0), n2 = mix(0.5, noise(at * 61.0), fine);
  float lump = n1 * 0.6 + n2 * 0.4;

  vec3 N, albedo;
  float T;
  vec3 dir = normalize(at);
  vec2 uv = vec2(atan(dir.z, dir.x) / 6.2831853, acos(clamp(dir.y, -1.0, 1.0)) / 3.14159265);
  if (uv.x < 0.0) uv.x += 1.0;
  bool first = (vBody == 0);
  bool pic = (first ? uHas.x : uHas.y) > 0.0;
  vec2 size = vec2(first ? textureSize(uTex0, 0) : textureSize(uTex1, 0));
  float lod = log2(max(size.y * px / (Rb * 3.14159265), 1e-4));
  vec3 crust = uColor[vBody];
  if (pic) crust = first ? textureLod(uTex0, uv, max(lod, 0.0)).rgb : textureLod(uTex1, uv, max(lod, 0.0)).rgb;
  if (skin) {
    N = dir;
    float relief = first ? uHas.z : uHas.w;
    if (relief > 0.0) {
      float nl = max(log2(max(float(first ? textureSize(uNorm0, 0).y : textureSize(uNorm1, 0).y) * px / (Rb * 3.14159265), 1e-4)), 0.0);
      vec3 m = (first ? textureLod(uNorm0, uv, nl).xyz : textureLod(uNorm1, uv, nl).xyz) * 2.0 - 1.0;
      m = normalize(vec3(m.xy * relief * 4.0, max(m.z, 1e-4)));
      vec3 east = normalize(vec3(-dir.z, 0.0, dir.x) + 1e-6);
      vec3 down = cross(dir, east);
      if (down.y > 0.0) down = -down;
      N = normalize(east * m.x + down * m.y + dir * m.z);
    }
    N = uViewRot * turn(vQ, N);
    albedo = crust;
    float lum = dot(crust, vec3(0.299, 0.587, 0.114));
    float sea = smoothstep(0.02, 0.14, crust.b - max(crust.r, crust.g)) * (1.0 - smoothstep(0.32, 0.60, lum));
    albedo *= mix(1.0, 0.32, sea);
    // Scorched as the rock under it heats up.
    float burnt = smoothstep(1500.0, 4500.0, vT) * mix(0.35, 1.0, loose);
    albedo = mix(albedo, vec3(0.16, 0.09, 0.055) * (0.6 + 0.8 * lump), burnt * 0.9);
    T = 300.0 + max(vT - 1800.0, 0.0) * mix(0.15, 0.75, loose) * smoothstep(0.25, 0.75, lump);
  } else {
    vec3 ball = normalize(e + d * t);
    N = normalize(mix(ball, vOut, 0.40));
    if (dot(N, -d) < 0.0) N = ball;
    float deep = 1.0 - length(at);
    vec3 rock = mix(vec3(0.34, 0.20, 0.12), crust, 0.35 * exp(-deep * 30.0));
    rock = mix(rock, vec3(0.30, 0.28, 0.27), smoothstep(0.46, 0.52, deep));    // the iron
    albedo = rock * (0.45 + 1.0 * lump);
    T = vT * (0.62 + 0.62 * lump);
    // The crust has a thickness: just under the surface it is still itself.
    float top = 1.0 - smoothstep(0.25, 0.60, deep * Rb / uSpacing + 0.25 * (lump - 0.5));
    albedo = mix(albedo, crust * (0.75 + 0.5 * lump), top);
    T = mix(T, 300.0 + max(T - 1800.0, 0.0) * 0.6, top);
    // Not torn yet: a gap between two pieces is still the planet's surface.
    float whole = 1.0 - smoothstep(0.04, 0.30, vBroken);
    N = normalize(mix(N, uViewRot * turn(vQ, dir), whole));
    albedo = mix(albedo, crust, whole);
    T = mix(T, 300.0, whole);
  }

  vec3  V = -d;
  float NdV = max(dot(N, V), 0.0), day = -1.0, level = 0.0;
  vec3  Lo = vec3(0.0);
  if (uLightCount == 0) {
    vec3 L = normalize(uViewRot * vec3(0.0, 1.0, 1.0));
    day = dot(N, L); level = 1.0;
    Lo = albedo * max(day, 0.0);
  }
  for (int i = 0; i < min(uLightCount, 8); ++i) {
    float nl = dot(N, uViewRot * uLightDir[i]);
    day = max(day, nl);
    level += max(uLightCol[i].r, max(uLightCol[i].g, uLightCol[i].b));
    Lo += albedo * uLightCol[i] * (max(nl, 0.0) * 0.97);
  }
  vec3 c = (Lo + albedo * 0.015 * smoothstep(-0.10, 0.12, day) * level) * mix(0.5, 1.0, smoothstep(0.0, 0.35, NdV));
  c += glow(T);
  FragColor = vec4(uRealistic != 0 ? c : min(c, vec3(1.0)), 1.0);
}
