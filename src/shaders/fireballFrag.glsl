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

const float K = 9.0;       // optical depth across one cap radius of full smoke

float hs(float L) { return L > 1.0 ? pow(L, 1.0 - uHotSqueeze) : L; }
vec3 glowOf(float T) {
  if (T < 650.0) return vec3(0.0);
  float t = clamp(min(T * mix(0.47, 0.60, smoothstep(4200.0, 6200.0, T)), 3200.0), 1000.0, 6600.0) / 100.0;
  vec3 c = vec3(1.0, clamp(0.39008 * log(t) - 0.63184, 0.0, 1.0), t <= 19.0 ? 0.0 : clamp(0.54321 * log(t - 10.0) - 1.19625, 0.0, 1.0));
  c.g *= mix(0.34, 1.0, smoothstep(2800.0, 5900.0, T));
  return c / max(dot(c, vec3(0.2126, 0.7152, 0.0722)), 1e-3) * hs(min(4.8e6 * exp(-25924.0 / T), 2.0e4)) * uHotGain;
}

float smin(float a, float b, float k) { float h = clamp(0.5 + 0.5 * (b - a) / k, 0.0, 1.0); return mix(b, a, h) - k * h * (1.0 - h); }

vec3 E1 = vec3(1.0, 0.0, 0.0), E2 = vec3(0.0, 0.0, 1.0);

// The smooth shape, before billows: about the distance to its surface.
float shape(vec3 p, out float y, out vec3 hz) {
  float hc = uShape0.x, Rv = uShape0.z, Rr = uShape0.w;
  y = length(p + uG - uPC) - uPR;                      // height over the ground (the planet is round)
  hz = p - uUp * dot(p, uUp);
  float rho = length(hz);
  float a = max(1.0 - Rr, 0.05);
  float d = (length(vec2(max(rho - Rr, 0.0) / a, (y - hc) / Rv)) - 1.0) * min(a, Rv);
  if (uShape1.y > 0.0) {
    float f = clamp(y / max(hc, 1e-3), 0.0, 1.0);
    float Rs = uShape1.x * (1.0 + 1.5 * pow(1.0 - f, 3.0));
    d = smin(d, max(rho - Rs, y - hc), 0.3);
    d = smin(d, (length(vec2(rho / uShape1.z, y / uShape1.w)) - 1.0) * uShape1.w, 0.3);
  }
  return d;
}
const float kReach = 0.4;                              // as far out as a billow can push the surface

// p: from ground zero. Density 0..1 and how hot (0..1).
float field(vec3 p, out float heat, bool fine) {
  float hc = uShape0.x, Rv = uShape0.z, y; vec3 hz;
  float d = shape(p, y, hz);
  if (d > kReach) { heat = 0.0; return 0.0; }
  vec3 q = vec3(dot(hz, E1), y - hc, dot(hz, E2));
  vec3 P = q * 0.9 + vec3(uSeed, 1.7 * uSeed, uHeat.w);
  float b = texture(uBillow, P).r;
  float bf = fine ? texture(uBillow, P * 2.9 + 0.37).r : 0.55;
  d -= (b - 0.55) * 0.55 + (bf - 0.55) * 0.18;
  // hot deep inside the cap, hotter in its creases; the stem and skirt are dust
  heat = clamp(-d / 0.45, 0.0, 1.0) * (1.25 - 0.5 * b) * smoothstep(-0.2, 0.4, y - (hc - Rv));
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
  float t = t0 + jit * dt;
  for (int i = 0; i < 96 && t < t1; ++i) {
    vec3 p = dir * t - uG;
    float yy; vec3 hh;
    float ds = shape(p, yy, hh);
    if (ds > kReach + dt) { t += ds - kReach; continue; }
    t += dt;
    float heat, dn = field(p, heat, true);
    if (dn < 0.003) continue;
    float a = 1.0 - exp(-dn * K * dt);
    // the light that reaches it through the cloud
    float tau = 0.0, last = 0.0, h2;
    for (int k = 0; k < 4; ++k) { tau += field(p + uSunDir * sh[k], h2, false) * K * (sh[k] - last); last = sh[k]; }
    float vis = planetShadow(p) ? 0.0 : 1.0;
    vec3 L = uSunLit * (vis * (exp(-tau) + 0.3 * exp(-0.25 * tau)) + 0.07);
    float Tk = 300.0 + (uHeat.x - 300.0) * heat;
    col += T * a * (L * uHeat.z + glowOf(Tk));
    T *= 1.0 - a;
    if (T < 0.01) break;
  }
  if (T > 0.999) discard;
  FragColor = vec4(col, T);
}
