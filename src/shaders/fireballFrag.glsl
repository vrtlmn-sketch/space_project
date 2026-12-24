#version 460 core
// A fireball rising into a mushroom cloud (impact.cpp, mushNow), marched as a
// volume. Lengths are in the cap's radius; everything is relative to the camera.
// The shape is a distance field (cap, stem, skirt) cut into rounded heads by the
// billow texture. Smoke shades itself toward the light; the fire is the hot
// inside, seen only where the smoke in front is thin.
out vec4 FragColor;
uniform mat3  uViewRot;
uniform vec2  uTan;        // tan of half the view, across and up
uniform vec2  uRes;        // the pass's size
uniform vec3  uG;          // ground zero
uniform vec3  uPC;         // the planet's middle
uniform float uPR;         // its radius
uniform vec3  uUp;
uniform vec4  uShape0;     // cap's height, radius (1), half height, flat top's radius
uniform vec4  uShape1;     // stem radius, stem on, skirt radius, skirt height
uniform vec4  uHeat;       // core heat (K), fade, smoke grey, billow turnover
uniform vec3  uBc;         // what bounds it
uniform float uBr;
uniform vec3  uSunDir;
uniform vec3  uSunLit;
uniform float uHotGain, uHotSqueeze, uSeed;
uniform sampler3D uBillow;
uniform vec2  uNF;         // near and far planes (AU), for the depth it writes
uniform float uLen;        // AU a local unit

uniform float uK;          // optical depth across one cap radius of full smoke (a plume thins as it spreads)
uniform float uSurf;       // how hot its outside still is: a young fireball glows all over, smoke comes as it cools
#define K uK
// A plume (a blow too big for a mushroom): a dome from ground zero that leans
// and runs long downrange by the impact angle, hollow, over the jet it came up
// through, glowing at its foot where what it threw comes back into the air.
uniform float uPlOn;
uniform vec3  uDown;       // downrange along the ground
uniform vec4  uPl;         // cos^2 of the impact angle, lean (tan), fall-back glow, top of the air (local)
uniform float uJet;        // how much of the jet is left
uniform vec2  uBolt;       // lightning: seconds since it went off, the size of a cell (local units, about 3 km)
float gFall = 0.0;
uniform mat3  uBodyR;      // world = this x body
uniform sampler2D uPic;
uniform float uPicOn;
uniform vec3  uRockMean;
#include "impact_rock.glsl"
vec3 gRock = vec3(0.3);
float gD0 = 1.0;                                       // the smooth shape's distance at the last sample

float hs(float L) { return L > 1.0 ? pow(L, 1.0 - uHotSqueeze) : L; }
vec3 glowOf(float T) {
  if (T < 650.0) return vec3(0.0);
  float t = clamp(min(T * mix(0.47, 0.60, smoothstep(4200.0, 6200.0, T)), 3200.0), 1000.0, 6600.0) / 100.0;
  vec3 c = vec3(1.0, clamp(0.39008 * log(t) - 0.63184, 0.0, 1.0), t <= 19.0 ? 0.0 : clamp(0.54321 * log(t - 10.0) - 1.19625, 0.0, 1.0));
  c.g *= mix(0.34, 1.0, smoothstep(2800.0, 5900.0, T));
  return c / max(dot(c, vec3(0.2126, 0.7152, 0.0722)), 1e-3) * hs(min(4.8e6 * exp(-25924.0 / T), 2.0e4)) * uHotGain;
}

// Lightning in the dust (volcanic plumes, and the clouds of large blasts):
// grains rubbing in the rising cloud charge it, and cells of it discharge now
// and then, each lit from inside for a moment by the flicker of a few strokes.
// p: from ground zero. Returns how bright, against sunlit white.
float bh(vec3 c) { return fract(sin(dot(c, vec3(127.1, 311.7, 74.7)) + uSeed * 13.7) * 43758.5453); }
float bolt(vec3 p) {
  if (uPlOn > 0.5 || uBolt.x < 4.0) return 0.0;        // in a mushroom's rising dust, once it has had time to charge
  vec3 c = floor(p / uBolt.y);
  float h = bh(c), h2 = bh(c + 17.0), h3 = bh(c + 41.0);
  if (h3 > 0.3) return 0.0;                            // most cells are quiet
  float per = 3.0 + 9.0 * h2, ph = mod(uBolt.x + h * per, per);
  if (ph > 0.35) return 0.0;                           // a flash of a few strokes, a third of a second
  float strokes = step(0.4, fract(ph * 23.0 + h)) * (1.0 - ph / 0.35);
  // brightest along the channel (a line through the cell), lighting the cloud round it
  vec3 o = (c + 0.5) * uBolt.y, ax = normalize(vec3(h - 0.5, 1.0, h2 - 0.5));
  vec3 q = p - o; float r = length(q - ax * dot(q, ax)) / uBolt.y;
  return strokes * (6.0 * exp(-r * r / 0.002) + 0.8 * exp(-r / 0.25));
}

float smin(float a, float b, float k) { float h = clamp(0.5 + 0.5 * (b - a) / k, 0.0, 1.0); return mix(b, a, h) - k * h * (1.0 - h); }

vec3 E1 = vec3(1.0, 0.0, 0.0), E2 = vec3(0.0, 0.0, 1.0);

// The plume in its own leaned frame: downrange (leaned with height, stretched
// that way, squeezed uprange) and sideways.
vec2 plumeXZ(vec3 hz, float y) {
  float x = dot(hz, uDown) - uPl.y * max(y, 0.0);
  x /= x > 0.0 ? 1.0 + 0.6 * uPl.x : 1.0 - 0.45 * uPl.x;
  return vec2(x, dot(hz, cross(uUp, uDown)));
}
// The smooth shape, before billows: about the distance to its surface.
float shape(vec3 p, out float y, out vec3 hz) {
  float hc = uShape0.x, Rv = uShape0.z, Rr = uShape0.w;
  y = length(p + uG - uPC) - uPR;                      // height over the ground (the planet is round)
  hz = p - uUp * dot(p, uUp);
  if (uPlOn > 0.5) {
    // the ball round its fallen centre, cut to its cone, and the column under it
    vec2 xz = plumeXZ(hz, y);
    float r = length(xz), yc = y - hc;
    float d = max(length(vec2(r, yc)) - 1.0, r * uShape1.y - yc * uShape1.x);
    float w = uShape0.w * (1.0 + 1.5 * clamp(y / max(Rv, 1e-4), 0.0, 1.0));
    d = smin(d, max(r - w, y - Rv), 0.05);
    return d * (1.0 - 0.45 * uPl.x) * inversesqrt(1.0 + uPl.y * uPl.y);
  }
  float rho = length(hz);
  float a = max(1.0 - Rr, 0.05);
  float d = (length(vec2(max(rho - Rr, 0.0) / a, (y - hc) / Rv)) - 1.0) * min(a, Rv);
  if (uShape1.y > 0.0) {
    float f = clamp(y / max(hc, 1e-3), 0.0, 1.0);
    float Rs = uShape1.x * (1.0 + 1.5 * pow(1.0 - f, 3.0));
    d = smin(d, max(rho - Rs, y - hc), 0.3);
    // the dust at its foot rolls out over the ground: a ring of billows (its
    // head) round a thin carpet of dust
    float Rk = uShape1.z, hk = uShape1.w;
    float carpet = (length(vec2(rho / Rk, y / (0.45 * hk))) - 1.0) * 0.45 * hk;
    float ring = length(vec2(rho - max(Rk - hk, 0.0), y - 0.8 * hk)) - hk;
    d = smin(d, smin(carpet, ring, 0.15), 0.3);
  }
  return d;
}
const float kReach = 0.4;
// A plume's density before rays and billows: what shades it from far off.
float plumeSmooth(vec3 p) {
  float y; vec3 hz; shape(p, y, hz);
  vec2 xz = plumeXZ(hz, y);
  float r = length(xz), yc = y - uShape0.x, e0 = length(vec2(r, yc));
  float cone = (r * uShape1.y - yc * uShape1.x) / max(e0, 1e-3);
  float dens = pow(clamp(1.0 - e0 * e0, 0.0, 1.0), 2.5) * smoothstep(0.05, -0.25, cone)
             * mix(1.0, 0.6, smoothstep(0.25, 0.85, e0));
  float w = uShape0.w * (1.0 + 1.5 * clamp(y / max(uShape0.z, 1e-4), 0.0, 1.0));
  return max(dens, uJet * smoothstep(w, 0.4 * w, r) * (1.0 - smoothstep(uShape0.z, 1.6 * uShape0.z + 0.02, y))) * uHeat.y;
}                              // as far out as a billow can push the surface

// p: from ground zero. Density 0..1 and how hot (0..1).
float field(vec3 p, out float heat, bool fine) {
  float hc = uShape0.x, Rv = uShape0.z, y; vec3 hz;
  float d = shape(p, y, hz);
  if (d > kReach) { heat = 0.0; return 0.0; }
  vec3 q = vec3(dot(hz, E1), y - hc, dot(hz, E2));
  vec3 P = q * 0.9 + vec3(uSeed, 1.7 * uSeed, uHeat.w);
  float b = texture(uBillow, P).r;
  float bf = fine ? texture(uBillow, P * 2.9 + 0.37).r : 0.55;
  // heads on heads: a third, finer size only near the surface, where it shows
  float bg = fine && uPlOn < 0.5 && abs(d) < 0.25 ? texture(uBillow, P * 8.3 + 0.71).r : 0.55;
  gD0 = d;
  d -= ((b - 0.55) * 0.55 + (bf - 0.55) * 0.18 + (bg - 0.55) * 0.07) * min(1.0, 1.5 * Rv);   // a thin spreading plume is not cut through
  if (uPlOn > 0.5) {
    // Every bit flies on its own, so most of the mass (the slow part) is near
    // where it left and it thins out to its edge, streaked by the direction it
    // was thrown in (a ray keeps its direction and stretches as it flies).
    vec2 xz = plumeXZ(hz, y);
    float r = length(xz), yc = y - hc, hB = Rv;
    float e0 = length(vec2(r, yc));
    vec3 u = vec3(xz.x, yc, xz.y) / max(e0, 1e-4);
    float ba = texture(uBillow, u * 2.1 + vec3(uSeed, 0.3 * uSeed, 0.0)).r;
    float bc = texture(uBillow, u * 6.3 + vec3(0.61, uSeed, 0.2)).r;
    float bd = texture(uBillow, u * 15.7 + vec3(0.13, 0.7, uSeed)).r;
    float ray = smoothstep(0.25, 0.85, 0.45 * ba + 0.35 * bc + 0.2 * bd);
    // the fast part is a small share of the mass: it thins out over the outer half
    float e = e0 - (ray - 0.5) * 0.5 * smoothstep(0.3, 1.0, e0) + (b - 0.55) * 0.04;     // a dense ray reaches further
    float cone = (r * uShape1.y - yc * uShape1.x) / max(e0, 1e-3) - (ray - 0.5) * 0.25;
    float dens = pow(clamp(1.0 - e * e, 0.0, 1.0), 2.5) * smoothstep(0.05, -0.25, cone)
               * mix(1.0, 0.08 + 1.8 * ray, smoothstep(0.25, 0.85, e0));
    // the column it came up through, hot while it still comes
    float w = uShape0.w * (1.0 + 1.5 * clamp(y / max(hB, 1e-4), 0.0, 1.0)) * (0.8 + 0.4 * b);
    float colm = uJet * smoothstep(w, 0.4 * w, r) * (1.0 - smoothstep(hB, 1.6 * hB + 0.02, y));
    dens = max(dens, colm);
    if (fine) {     // made of the ground round where it struck: each ray of it the ground that way
      float lr;
      vec3 wv = hz / max(length(p), 1e-3);
      gRock = rockAt(transpose(uBodyR) * normalize(uUp + 0.04 * wv), uRockMean, lr);
    }
    heat = max(colm, 1.0 - smoothstep(0.1, 0.85, e)) * (1.25 - 0.5 * b);
    heat = max(heat, uSurf * (0.8 + 0.4 * b));
    // what comes back down into the air glows: falling, it is lower than it
    // would be had it left level (below 2 hB - hc), and in the air
    gFall = uPl.z * (1.0 - smoothstep(0.3 * uPl.w, uPl.w, y)) * step(y, 2.0 * hB - hc) * smoothstep(0.5, 0.9, e0)
          * (1.0 + uPl.x * clamp(xz.x, -1.0, 1.0)) * (0.4 + 1.2 * ray);
    return dens * uHeat.y;
  }
  // hot deep inside the cap, hotter in its creases; the stem and skirt are dust
  // The fire is under the smooth shape; the heads stand out of it in cooled
  // soot, so it lies just under the surface in the creases between them.
  heat = clamp((0.02 - gD0) / 0.25, 0.0, 1.0) * (1.25 - 0.5 * b) * smoothstep(-0.2, 0.4, y - (hc - Rv));
  heat = max(heat, uSurf * (0.8 + 0.4 * b));
  return smoothstep(0.05, -0.05, d) * uHeat.y;
}

bool planetShadow(vec3 p) {
  vec3 o = p + uG - uPC;
  float b = dot(o, uSunDir), c = dot(o, o) - uPR * uPR;
  return c > 0.0 && b < 0.0 && b * b > c;
}

void main() {
  vec2 ndc = gl_FragCoord.xy / uRes * 2.0 - 1.0;
  vec3 dir = normalize(transpose(uViewRot) * vec3(ndc * uTan, -1.0));
  vec3 oc = -uBc;
  float b = dot(oc, dir), disc = b * b - (dot(oc, oc) - uBr * uBr);
  if (disc <= 0.0) discard;
  float sq = sqrt(disc), t0 = max(-b - sq, 0.0), t1 = -b + sq;
  // the ground hides what is behind it
  vec3 op = -uPC;
  float pb = dot(op, dir), pc = dot(op, op) - uPR * uPR, pd = pb * pb - pc;
  if (pd > 0.0) { float tp = -pb - sqrt(pd); if (tp > 0.0) t1 = min(t1, tp); }
  if (t1 <= t0) discard;
  E1 = normalize(abs(uUp.y) < 0.9 ? vec3(uUp.z, 0.0, -uUp.x) : vec3(0.0, -uUp.z, uUp.y));
  E2 = cross(uUp, E1);
  // Through empty space by the smooth shape's distance; inside its reach in
  // even steps. The smoke is thick, so most rays end a few steps in.
  float dt = clamp((t1 - t0) / 48.0, 0.02, 0.07);
  float jit = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
  float T = 1.0;
  vec3 col = vec3(0.0);
  const float sh[4] = float[4](0.12, 0.3, 0.6, 1.1);
  float t = t0 + jit * dt, tau = 0.0, tFront = -1.0;
  int lit = 0;
  for (int i = 0; i < 96 && t < t1; ++i) {
    vec3 p = dir * t - uG;
    float yy; vec3 hh;
    float ds = shape(p, yy, hh);
    if (ds > kReach + dt) { t += ds - kReach; continue; }
    t += dt;
    float heat, dn = field(p, heat, true), fallH = gFall, d0H = gD0;
    vec3 rockH = gRock;
    if (dn < 0.003) continue;
    float a = 1.0 - exp(-dn * K * dt);
    // the light that reaches it through the cloud: it changes slowly along the
    // ray, so it is looked for on every other sample that has smoke
    if ((lit++ & 1) == 0) {
      tau = 0.0; float last = 0.0, h2;
      // the nearest look reads the billows (they shade each other); further
      // ones only the smooth shape, which is what decides how deep in it is
      tau = field(p + uSunDir * sh[0], h2, false) * K * sh[0]; last = sh[0];
      for (int k = 1; k < 4; ++k) {
        float yy2; vec3 hh2;
        // a plume is mostly thin rays round a dense middle: its own smooth
        // density, not its outline, says how much is in the way
        float dk = uPlOn > 0.5 ? plumeSmooth(p + uSunDir * sh[k])
                               : smoothstep(0.15, -0.25, shape(p + uSunDir * sh[k], yy2, hh2)) * uHeat.y;
        tau += dk * K * (sh[k] - last); last = sh[k];
      }
    }
    float vis = planetShadow(p) ? 0.0 : 1.0;
    // dust lights itself up inside by scattering many times: a plume's fine dust more than smoke
    vec3 L = uPlOn > 0.5 ? uSunLit * (vis * (0.6 * exp(-tau) + 0.5 * exp(-0.15 * tau)) + 0.12)
                         : uSunLit * (vis * (exp(-tau) + 0.3 * exp(-0.25 * tau)) + 0.07);
    // the fire lights the soot round it: the undersides and creases of the
    // heads orange, through the smoke between (not a plume: it has no fire inside)
    if (uPlOn < 0.5) L += glowOf(uHeat.x) * 0.25 * exp(-K * 0.7 * max(d0H + 0.12, 0.0));
    float Tk = max(300.0 + (uHeat.x - 300.0) * heat, fallH > 0.0 ? 300.0 + 2300.0 * min(fallH, 1.2) : 0.0);
    vec3 alb = vec3(uHeat.z);
    if (uPlOn > 0.5) {                  // its rock's colour and brightness
      alb = min(rockH * 1.35, vec3(0.9));         // powdered rock is a little lighter than the ground it was
    }
    float fl = dn > 0.3 && heat < 0.3 ? bolt(p) : 0.0;
    vec3 flash = fl > 0.0 ? vec3(0.80, 0.86, 1.0) * hs(fl * 40.0) * uHotGain * smoothstep(0.3, 0.6, dn) : vec3(0.0);
    col += T * a * (L * alb + glowOf(Tk) + flash);
    T *= 1.0 - a;
    if (T < 0.5 && tFront < 0.0) tFront = t;
    if (T < 0.01) break;
  }
  if (T > 0.999) discard;
  // Depth: where it has hidden half of what is behind it, else where its ray
  // ends (just in front of the ground there).
  float tz = (tFront > 0.0 ? tFront : 0.999 * min(t, t1)) * uLen * -(uViewRot * dir).z;
  gl_FragDepth = clamp(uNF.x * (uNF.y - tz) / ((uNF.y - uNF.x) * max(tz, 1e-30)), 1e-9, 1.0);
  FragColor = vec4(col, T);
}
