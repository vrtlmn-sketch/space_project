#version 460 core
// ─── Landing site over the space scene ──────────────────────────────────────
// The ground was drawn into its own buffer. Here it goes on top of the sky the
// rest of the renderer already drew. If the planet has air, that air is marched
// from the eye (to the ground for distance haze, to the top of the atmosphere
// for the sky itself), clouds are marched where the ray crosses their layer,
// and open water mirrors that same sky by asking for it a second time along
// the reflected ray.
in vec2 vUV;
layout (location = 0) out vec4 FragColor;
layout (location = 1) out vec4 FragFront;   // the half-size pass only: cloud between the eye and the ground (what it adds, what it hides)

uniform sampler2D uColor;       // ground radiance, a = 1 ground, 2 open water (rgb = the water's own colour)
uniform sampler2D uDistTex;     // metres to the ground
uniform sampler2D uSkyTex;      // the sky and its clouds, drawn first at half size
uniform sampler2D uFrontTex;    // and the cloud in front of the ground, from that same pass
uniform sampler2D uSunLut;
uniform sampler2D uWeather;     // where clouds are and how tall, drawn once over the whole reach of the sky
uniform sampler3D uNoise3;      // the stored cloud noise: a block that repeats in every direction (landNoiseFrag.glsl fills it)
uniform float uNoiseOn;         // 1 once it is filled
uniform vec4  uNoiseMean;       // its mean, by channel
uniform vec4  uWeatherMap;      // its centre, 1 / its width, 1 = use it (of the drifting pattern), 2 = use it (of the site's own ground: the globe's clouds)
uniform vec4  uGJ;              // site metres -> the region's frame (rows of a 2 x 2), and the site centre in it:
uniform vec2  uGOf;             // clouds are laid out there, so they stay where they are when the site is built again further on
uniform vec3  uWP0, uWE, uWN;   // the frame the weather map is drawn in, in the planet's own space
// Clouds belong to the planet, not to the piece of ground under the eye. A
// direction from the planet's centre, in this view's frame (x east, y up, z
// south at the point under the eye), is taken:
uniform mat3  uToMap;           // to (east, out, south) of the weather map's frame, turned by how far the deck has drifted since the map was drawn
uniform mat3  uToDeck;          // to the planet's own space, turned with the deck: the clouds' shapes are laid out there
uniform vec4  uGlobeCloud0, uGlobeCloud1;   // the globe's cloud deck as its own shader is given it (x of the first = 0: not linked)
uniform int   uSunLutOn;
uniform int   uPass;            // 1 = draw that sky, 2 = use it, 0 = march the sky here, 3 = fill the sun table, 4 = draw the weather
uniform mat3  uViewInv;         // view -> local
uniform vec2  uTanHalf;         // tan(fov/2) * (aspect, 1)
uniform float uHasAir;
uniform float uRadiusM;
uniform float uFade;      // how much of the picture the sky is: its air and clouds, over whatever is behind
uniform float uGFade;     // and the ground: 1 = the ground view alone; less lets the globe show through, under that sky
uniform float uGlobeUnder;   // 1 = the globe is what lies under the sky where there is no ground: it is not to be hidden
uniform float uThickM;          // depth of the atmosphere shell
uniform float uFalloff;
uniform float uIntensity;
uniform vec3  uScatter;
uniform float uCamAlt;          // metres above the sphere
uniform vec2  uCamXZ;           // where the eye stands on the site
uniform vec3  uSunDir;
uniform vec3  uSunCol;          // colour / d^2, before the air
uniform vec3  uSkyAmb;          // light from the whole sky
uniform vec3  uSkyAmbDay;       // the same under a high sun: from high up, clouds far off take it by the sun where they are
uniform vec4  uCloud;           // coverage (0 = none), whiteness, drift, softness
uniform vec3  uCloudTint;
uniform vec2  uCloudAlt;        // base and top of the layer, metres
uniform float uTime;
uniform float uCloudTime;       // the wind's clock: real seconds, running faster while time is played fast
uniform sampler2D uSpaceTex;    // what is behind the ground view: stars, the galaxy, moons
uniform float uSpaceOn;
uniform vec3  uGlintDir[3];     // the brightest other worlds in the sky, and the light each sends here
uniform vec3  uGlintCol[3];
uniform int   uGlintCount;
uniform float uDim;            // dusk and night: ground and air this much darker, so the exposure can rise for the stars
uniform float uDebug;          // 4 = water's Fresnel weight, 5 = the sky it reflects, 6 = its slope

vec3 gSca, gExt;                // scattering and extinction per unit of depth
float gEye;                     // the eye's height above the sphere, metres
float gHi = 0.0;                // 0 near the ground, 1 high over it, where what is in view lies under other suns than the eye's
float gAirT0 = 0.0;             // where along the ray the air begins (from over it)
bool  gAirHit = false;          // the ray ends on the ground

// Haze: dust and droplets in the lowest kilometre or two. Grey, thrown mostly
// forward, and measured in real metres, because the air shell itself is drawn
// many times deeper than a real one. It is what whitens the sky toward the
// horizon and fades far ground and far cloud into it.
const float kHazeExt = 4.2e-5;  // per metre at the ground: far hills go pale by ten or twenty kilometres
const float kHazeH   = 1500.0;  // metres over which it thins out
float hazeAt(float alt) { return exp(-max(alt, 0.0) / kHazeH); }

const vec3 LUM = vec3(0.299, 0.587, 0.114);

float dens(float alt) {
  float a = clamp(alt / uThickM, 0.0, 1.0);
  return exp(-a * uFalloff) * (1.0 - a);
}
// Altitude after going t along a ray that starts at altitude a0 with zenith cosine mu.
float altAt(float a0, float mu, float t) {
  float r0 = uRadiusM + a0;
  return a0 + t * (2.0 * r0 * mu + t) / (sqrt(r0 * r0 + 2.0 * r0 * t * mu + t * t) + r0);
}
float shellDist(float a0, float mu, float h) {
  float r0 = uRadiusM + a0, b = r0 * mu;
  return -b + sqrt(max(b * b + (h - a0) * (2.0 * uRadiusM + h + a0), 0.0));
}
float exitDist(float a0, float mu) { return shellDist(a0, mu, uThickM); }
bool hitsPlanet(float a0, float mu) {
  if (mu >= 0.0) return false;
  float r0 = uRadiusM + a0;
  float b  = r0 * mu;
  return b * b - a0 * (2.0 * uRadiusM + a0) > 0.0;
}
// How much of the sun a point sees past the planet's edge. Soft: the edge of
// the planet's shadow in the air is the terminator, and it is wide.
float sunVis(float al, float ms) {
  if (ms >= 0.0) return 1.0;
  float hc = (uRadiusM + al) * sqrt(max(1.0 - ms * ms, 0.0)) - uRadiusM;
  return smoothstep(-0.006 * uThickM, 0.014 * uThickM, hc);
}
// The air between a point and the sun depends only on the point's height and
// the sun's height there, so it is worked out once into a small table.
vec2 sunLutUV(float al, float mu) {
  float m = clamp(mu, -0.5, 1.0);
  float u = m >= 0.0 ? 0.5 + 0.5 * sqrt(m) : 0.5 - 0.5 * sqrt(-2.0 * m);
  return vec2(u, sqrt(clamp(al / uThickM, 0.0, 1.0)));
}
float sunDepthMarch(float a0, float mu) {
  float len = exitDist(a0, mu);
  float od = 0.0;
  const int NL = 8;
  for (int i = 0; i < NL; ++i) {
    float t = len * (float(i) + 0.5) / float(NL);
    od += dens(altAt(a0, mu, t));
  }
  return od * len / float(NL) / uThickM;
}
float sunDepth(float a0, float mu) {
  if (uSunLutOn == 0) return sunDepthMarch(a0, mu);
  vec2 sz = vec2(textureSize(uSunLut, 0));
  return texture(uSunLut, (sunLutUV(a0, mu) * (sz - 1.0) + 0.5) / sz).r;
}
float hg(float c, float g) { float k = 1.0 + g * g - 2.0 * g * c; return (1.0 - g * g) / (12.566 * k * sqrt(k)); }

float ch(vec3 p) { p = fract(p * 0.3183099 + 0.1); p *= 17.0; return fract(p.x * p.y * p.z * (p.x + p.y + p.z)); }
float cn(vec3 x) {
  vec3 i = floor(x), f = fract(x);
  f = f * f * (3.0 - 2.0 * f);
  return mix(mix(mix(ch(i), ch(i + vec3(1,0,0)), f.x), mix(ch(i + vec3(0,1,0)), ch(i + vec3(1,1,0)), f.x), f.y),
             mix(mix(ch(i + vec3(0,0,1)), ch(i + vec3(1,0,1)), f.x), mix(ch(i + vec3(0,1,1)), ch(i + vec3(1,1,1)), f.x), f.y), f.z);
}
#include "clouds_common.glsl"
float cfbm(vec3 p, int oct) {
  float a = 0.5, s = 0.0;
  for (int i = 0; i < oct; ++i) { s += a * cn(p); p = p * 2.03 + vec3(17.1, 3.3, 9.7); a *= 0.5; }
  return s;
}

// ── Air ──
// Light scattered once toward the eye along a ray of length t1, plus what has
// already bounced around the sky (which is what keeps twilight from being a
// bright patch in a black dome), plus low haze that throws the sun's own
// reddened light forward: the glow round a low sun.
vec3 airMarch(float a0, vec3 rd, float t1, float dither, int NV, out vec3 trOut) {
  float mu = rd.y, sd = dot(rd, uSunDir);
  float phR = 0.75 * (1.0 + sd * sd);
  float phM = (0.8 * hg(sd, 0.80) + 0.2 * hg(sd, 0.30)) * 12.566;
  // the sky's own second-hand light: follows the sun well below the horizon
  float f = max(uFalloff, 0.1);
  float vert = (1.0 - exp(-f)) / f - (1.0 - (1.0 + f) * exp(-f)) / (f * f);
  // how high the sun stands: at the eye, or from high up at the place the ray is deepest in the air
  float sunY = uSunDir.y;
  if (gHi > 0.0) {
    float tR = gAirHit ? t1 : 0.5 * (gAirT0 + t1);
    sunY = mix(sunY, (uSunDir.y * (uRadiusM + a0) + tR * sd) / (uRadiusM + altAt(a0, mu, tR)), gHi);
  }
  float twi = smoothstep(-0.32, 0.03, sunY);
  float am  = 1.0 / (max(sunY, 0.0) + 0.16);
  vec3  ms  = 0.34 * (gSca / max(max(gSca.r, gSca.g), max(gSca.b, 1e-4))) * exp(-gExt * vert * am) * twi * twi;
  // Twilight: red light from under the horizon mixing with the blue overhead.
  // A pink band low all round the sky, purple above the glow on the sun's side.
  float twW  = smoothstep(0.26, 0.05, sunY) * smoothstep(-0.36, -0.08, sunY) * (1.0 - gHi);
  float toS  = dot(normalize(rd.xz + vec2(1e-5)), normalize(uSunDir.xz + vec2(1e-5)));
  float ev   = max(mu, 0.0);
  float belt = exp(-pow((ev - 0.12) / 0.11, 2.0)) * (0.55 + 0.45 * abs(toS));
  float high = exp(-pow((ev - 0.36) / 0.22, 2.0)) * (0.35 + 0.65 * max(toS, 0.0));
  ms *= (1.0 + 1.3 * twW) * mix(vec3(1.0), vec3(2.6, 0.85, 1.30), twW * belt) * mix(vec3(1.0), vec3(1.55, 0.80, 1.60), twW * high);
  vec3  msH = (0.30 * exp(-gExt * vert * am * 0.6) * twi * twi + 1.6 * ms) * 0.93;
  float phH = 0.93 * (0.55 * hg(sd, 0.66) + 0.45 * hg(sd, 0.15)) * 12.566;
  vec3  inS = vec3(0.0);
  float od = 0.0, odH = 0.0, tp = gAirT0;
  for (int i = 0; i < NV; ++i) {
    float f1 = (float(i) + 1.0) / float(NV);
    // steps grow: the air near the eye matters most. From high up it is the
    // other end that does, where the ray comes down into the thick of it.
    float tn = gAirT0 + (t1 - gAirT0) * mix(f1 * f1, gAirHit ? 1.0 - (1.0 - f1) * (1.0 - f1) : f1, gHi);
    float tm = mix(tp, tn, dither);
    float al = altAt(a0, mu, tm);
    float dn = dens(al);
    float seg = (tn - tp) / uThickM;
    float hz = hazeAt(al) * (tn - tp) * kHazeExt;
    od += dn * seg; odH += hz;
    vec3  Tv = exp(-od * gExt - odH);
    float msun = (uSunDir.y * (uRadiusM + a0) + tm * sd) / (uRadiusM + al);
    float vis = sunVis(al, msun);
    // a low sun reaches the haze through a great length of that same haze
    vis *= exp(-kHazeExt * kHazeH * hazeAt(al) / (max(msun, 0.0) + 0.012));
    if (vis > 0.001)
      inS += Tv * exp(-sunDepth(al, msun) * gExt) * vis * (dn * seg * (gSca * phR + vec3(0.09) * phM * dn) + hz * phH);
    inS += Tv * (dn * seg * gSca * ms + hz * msH);
    tp = tn;
  }
  trOut = exp(-od * gExt - odH);
  return uSunCol * inS * uIntensity;
}
vec3 sunAt(float a0, float mu, float sd, float t, float al) {
  float msun = (uSunDir.y * (uRadiusM + a0) + t * sd) / (uRadiusM + al);
  float vis = sunVis(al, msun);
  // From high up the globe is under the clouds, and it is lit by the sun as it
  // is, with no air in the way: so are they, or grey cloud lies on a lit land.
  return (vis > 0.001) ? uSunCol * exp(-sunDepth(al, msun) * gExt * (1.0 - gHi)) * vis : vec3(0.0);
}
// what the air between the eye and a point t away lets through
vec3 airTrans(float a0, float mu, float t) {
  float od = 0.0, odH = 0.0;
  for (int i = 0; i < 8; ++i) {
    float f1 = (float(i) + 0.5) / 8.0, al = altAt(a0, mu, t * f1 * f1);
    od += dens(al) * f1; odH += hazeAt(al) * f1;
  }
  return exp(-od * t / 4.0 / uThickM * gExt - odH * t / 4.0 * kHazeExt);
}

// ── Clouds ──
// A slow weather field says where clouds are at all and how tall they grow;
// billows shape them; finer, sharper noise eats at their edges so no two are
// the same soft blob. Flat bases, uneven tops.
vec2 gw(vec2 xz) { return vec2(dot(uGJ.xy, xz), dot(uGJ.zw, xz)) + uGOf; }
vec2 weatherAt(vec2 w) { return vec2(cfbm(vec3(w / 34000.0, 3.7), 3), cn(vec3(w / 7000.0 + 40.0, 9.1))); }
// What the globe shows over a place, read from the map: x = how much cloud
// (the globe's own value, nothing added), y = the cells weather breaks into,
// z = 0 past what the map was drawn for.
vec3 globeWeather(vec3 dF) {
  vec3 vm = uToMap * dF;
  if (vm.y < 0.05) return vec3(0.0);
  vec2 uv = uRadiusM * vm.xz / vm.y * uWeatherMap.z;
  float e = max(abs(uv.x), abs(uv.y));
  if (e >= 0.49) return vec3(0.0);
  return vec3(texture(uWeather, uv + 0.5).rg, 1.0 - smoothstep(0.42, 0.49, e));
}
// Clouds linked to the globe. One number says what stands over a place: how
// strongly the air is rising there. It is the globe's cloud less the cells
// weather breaks into, so where the globe is clear nothing forms and where it
// is solid all of it is cloud. Rising air turns to cloud at one height: the
// flat base. The harder it rises the higher the cloud grows: low heaps at the
// edge of a system, deep banks in it, towers in its core. What reaches the top
// of the weather can rise no further and spreads out there: a storm's anvil.
float gColTop = 1.0;      // how high the cloud over the last point asked about reaches, as a share of the layer
float gCloudLod = 0.0;    // which size of the stored noise the step of the march can show
// How strongly the air rises over a place. The globe's cloud says where there
// is cloud and how deep the system is; the cells say where in it the air goes
// up hardest. A system is one mass, low at its edge and deeper in, not a field
// of separate clouds; out of it stand the massifs where the air really goes
// up, tens of kilometres across with steep sides, and only toward the thin
// edge does sinking air open gaps.
float cloudRise(vec2 wm) {
  float tower = smoothstep(0.66, 0.84, wm.y) * smoothstep(0.35, 0.80, wm.x);
  float gap   = smoothstep(0.30, 0.10, wm.y) * (1.0 - wm.x);
  return 0.45 * wm.x + 0.80 * tower - 0.5 * gap;
}
// How hard it must rise to reach a height: more the higher, but what gets to
// the top of the weather spreads out there (a storm's anvil).
float cloudNeed(float hgt, out float anvil) {
  anvil = smoothstep(0.84, 0.88, hgt) * (1.0 - smoothstep(0.94, 0.97, hgt));
  return mix(0.08 + 1.12 * hgt, 0.96, anvil);
}
float billowMean() { return 0.5 * uNoiseMean.r + 0.35 * uNoiseMean.r + 0.15 * dot(uNoiseMean.gba, vec3(0.625, 0.25, 0.125)); }
// the most billows can add to a cloud's surface
float billowMax() { return uNoiseOn > 0.5 ? 0.8 * (1.0 - billowMean()) : 0.0; }
// Over 0 where there could be cloud at a point: one look at the map, no billows.
float cloudReach(vec3 rel, float alt) {
  float hgt = (alt - uCloudAlt.x) / (uCloudAlt.y - uCloudAlt.x);
  if (hgt <= 0.0 || hgt >= 1.0) return -1.0;
  vec3 wm = globeWeather(normalize(vec3(rel.x, uRadiusM + gEye + rel.y, rel.z)));
  if (wm.z <= 0.0) return -1.0;
  float anvil;
  return cloudRise(wm.xy) - cloudNeed(hgt, anvil) + billowMax() * smoothstep(0.0, 0.15, wm.x);
}
// Clouds linked to the globe. Rising air turns to cloud at one height: the
// flat base. The harder it rises the higher the cloud grows. What reaches the
// top of the weather can rise no further and spreads out there.
float cloudGlobe(vec3 rel, float alt, float hgt, int oct, float fine) {
  vec3 dF = normalize(vec3(rel.x, uRadiusM + gEye + rel.y, rel.z));
  vec3 wm = globeWeather(dF);
  if (wm.z <= 0.0) return 0.0;
  float rise = cloudRise(wm.xy);
  gColTop = rise > 0.96 ? 0.96 : clamp((rise - 0.08) / 1.12, 0.0, 1.0);
  float anvil;
  float need = cloudNeed(hgt, anvil);
  // billows shape a cloud that is there; they make none where the globe is clear
  float grow = smoothstep(0.0, 0.15, wm.x) * (1.0 - 0.6 * anvil);
  float m = rise - need;
  if (m + billowMax() * grow <= 0.0) return 0.0;
  vec3  pd = uToDeck * dF;
  float d;
  if (uNoiseOn > 0.5) {
    // the stored block, 16 km to a side, and again 51 km to a side turned another way, so no repeat shows
    vec3 q  = pd * ((uRadiusM + alt) / 16000.0);
    vec4 n1 = textureLod(uNoise3, q + vec3(0.0, uTime / 3600.0, 0.0), gCloudLod);        // they also slowly change shape
    float n2 = textureLod(uNoise3, q.zxy * 0.3137 + vec3(0.37, 0.11, 0.73), max(gCloudLod - 1.67, 0.0)).r;
    float B = 0.5 * n2 + 0.35 * n1.r + 0.15 * dot(n1.gba, vec3(0.625, 0.25, 0.125));
    d = m + 0.8 * (B - billowMean()) * grow;
    if (d <= 0.0) return 0.0;
    if (oct > 3 && fine > 0.01 && d < 0.32) {
      // The thin outer part of a cloud is eaten at, its body left alone: into
      // wisps low down, where it is falling apart, and round heads toward the
      // top, where it is still growing.
      vec3  e   = textureLod(uNoise3, q * 7.63 + vec3(0.5, uTime / 1800.0, 0.5), max(gCloudLod - 2.93, 0.0)).gba;
      float det = dot(e, vec3(0.625, 0.25, 0.125));
      float up  = clamp(hgt / max(gColTop, 0.05) * 3.0 - 0.6, 0.0, 1.0);
      d -= fine * 0.24 * mix(det, 1.0 - det, up) * (1.0 - smoothstep(0.0, 0.32, d)) * grow;
    }
  } else {
    // the stored noise is not there yet (it takes a few frames once): the shape without its billows
    d = m;
    if (d <= 0.0) return 0.0;
  }
  return clamp(d / max(uCloud.w * 0.55, 0.03), 0.0, 1.0) * smoothstep(0.0, 0.025, hgt) * (1.0 - smoothstep(0.95, 1.0, hgt)) * wm.z;
}
float cloudDensity(vec3 rel, float alt, int oct, float fine) {
  float hgt = (alt - uCloudAlt.x) / (uCloudAlt.y - uCloudAlt.x);
  if (hgt <= 0.0 || hgt >= 1.0) return 0.0;
  // clouds are always the globe's own now; the unlinked kind this used to fall back to was never reached
  return (uWeatherMap.w > 1.5) ? cloudGlobe(rel, alt, hgt, oct, fine) : 0.0;
}

// The high thin layer, seen from under it or from over it. What it adds, and
// how much of what is behind it it covers.
void cirrusLayer(float a0, vec3 rd, float tMax, out vec3 add, out float cover, out float a) {
  add = vec3(0.0); cover = 0.0; a = 0.0;
  float mu = rd.y;
  if (abs(mu) < 0.015) return;
  float hC = uCloudAlt.y * 1.09;
  float t;
  if (a0 <= hC) {
    if (mu < 0.0) return;
    t = shellDist(a0, mu, hC);
  } else {
    if (mu > 0.0) return;
    float r0 = uRadiusM + a0, b = r0 * mu;
    float c  = (a0 - hC) * (2.0 * uRadiusM + a0 + hC);
    float dC = b * b - c;
    if (dC <= 0.0) return;
    t = c / (-b + sqrt(dC));
  }
  if (t >= tMax) return;
  vec2  w;
  float sys = -1.0;
  if (uWeatherMap.w > 1.5) {
    // by the place on the planet, turning with the deck: east and north in metres
    vec3 dC = normalize(vec3(rd.x * t, uRadiusM + a0 + rd.y * t, rd.z * t));
    // The thin edge of the globe's cloud is this: ice high up, spread ahead of
    // a system and over it. None where the globe is clear.
    vec3 wm = globeWeather(dC);
    sys = smoothstep(0.02, 0.30, wm.x) * wm.z;
    if (sys <= 0.0) return;
    vec3 pd = uToDeck * dC;
    w = uRadiusM * vec2(atan(pd.z, pd.x), asin(clamp(pd.y, -1.0, 1.0)));
  } else w = gw(uCamXZ + rd.xz * t) + vec2(uCloud.z * 9000.0 + uCloudTime * 22.0, uCloudTime * 5.0);
  // long streaks: noise stretched along the wind, bent by a slow warp
  vec2  p  = vec2(w.x * 0.88 + w.y * 0.47, -w.x * 0.47 + w.y * 0.88);
  vec2  wp = p + 9000.0 * vec2(cn(vec3(p / 60000.0, 1.0)), cn(vec3(p / 60000.0, 6.0)));
  float n  = cfbm(vec3(wp / vec2(52000.0, 9000.0), 2.3), 5);
  float m  = cfbm(vec3(p / 90000.0, 7.9), 2);
  float d  = smoothstep(0.46, 0.78, n) * (sys >= 0.0 ? sys * (0.55 + 0.45 * smoothstep(0.30, 0.62, m)) : smoothstep(0.30, 0.62, m + (uCloud.x - 0.45) * 0.6));
  d *= 0.6 + 0.4 * cfbm(vec3(wp / vec2(9000.0, 2500.0), 4.1), 3);
  a = clamp(d * 0.75, 0.0, 0.85) * smoothstep(0.015, 0.10, abs(mu));
  if (a < 0.003) { a = 0.0; return; }
  float sd = dot(rd, uSunDir);
  float msL = (uSunDir.y * (uRadiusM + a0) + t * sd) / (uRadiusM + hC);
  vec3  L = sunAt(a0, mu, sd, t, hC) * (0.38 + 0.62 * (0.7 * hg(sd, 0.70) + 0.3 * hg(sd, -0.2)) * 12.566 * 0.35)
          + mix(uSkyAmb, uSkyAmbDay * smoothstep(-0.12, 0.6, msL), gHi) * 0.55;
  vec3  f = airTrans(a0, mu, t);
  f = mix(f, vec3(dot(f, LUM)), gHi);
  add = L * mix(uCloudTint, vec3(1.0), uCloud.y) * a * f;
  cover = a * dot(f, LUM);
}
void addCirrus(float a0, vec3 rd, inout vec3 rgb, inout float alpha) {
  vec3 add; float cover, a;
  cirrusLayer(a0, rd, 1e30, add, cover, a);
  rgb = rgb * (1.0 - cover) + add;
  alpha = 1.0 - (1.0 - alpha) * (1.0 - a);
}

// The stretch of a ray that lies inside the cloud layer, from wherever the eye
// is: under it looking up, inside it, or over it looking down.
bool cloudSpan(float a0, float mu, out float c0, out float c1) {
  c0 = 0.0; c1 = 0.0;
  float r0 = uRadiusM + a0, b = r0 * mu;
  float kB = (uCloudAlt.x - a0) * (2.0 * uRadiusM + uCloudAlt.x + a0);
  float kT = (uCloudAlt.y - a0) * (2.0 * uRadiusM + uCloudAlt.y + a0);
  float dB = b * b + kB, dT = b * b + kT;
  if (a0 < uCloudAlt.x) {                    // under it: in through the base, out through the top
    if (mu <= 0.004) return false;
    c0 = -b + sqrt(max(dB, 0.0)); c1 = -b + sqrt(max(dT, 0.0));
  } else if (a0 <= uCloudAlt.y) {            // in it: from the eye, to the base if looking down at it, else to the top
    c1 = (mu < 0.0 && dB > 0.0) ? -kB / (-b + sqrt(dB)) : -b + sqrt(max(dT, 0.0));
  } else {                                   // over it: in through the top, to the base, or out of the top again
    if (mu >= 0.0 || dT <= 0.0) return false;
    c0 = -kT / (-b + sqrt(dT));
    c1 = (dB > 0.0) ? -kB / (-b + sqrt(dB)) : -b + sqrt(dT);
  }
  return c1 > c0;
}

// The cloud along a ray, no further than tMax: what it adds, how much of what
// is behind it it covers, and how much it lets through.
void cloudLayer(float a0, vec3 rd, float dither, int NC, float tMax, out vec3 add, out float cover, out float Tc) {
  add = vec3(0.0); cover = 0.0; Tc = 1.0;
  float mu = rd.y, c0, c1;
  if (!cloudSpan(a0, mu, c0, c1)) return;
  c1 = min(c1, tMax);
  if (c1 <= c0) return;
  bool  under = a0 < uCloudAlt.x;
  bool  globe = uWeatherMap.w > 1.5;
  // In the layer the steps start short and grow: the cloud the eye is in, or
  // next to, is seen at the size it is.
  bool  inside = !under && a0 <= uCloudAlt.y;
  // The layer is deep and mostly empty air, and a ray along it is hundreds of
  // kilometres long. So the march is two stretches of 70 km: the first from
  // where the ray comes in (from over the layer, from where cloud can first
  // be), the second from where cloud can next be past it.
  float start = c0;
  if (globe && !under && !inside && c1 - c0 > 70000.0) {
    start = -1.0;
    float st = (c1 - c0) / 20.0;
    for (int i = 0; i < 20; ++i) {
      float t = c0 + (float(i) + dither) * st;
      if (cloudReach(rd * t, altAt(a0, mu, t)) > 0.0) { start = max(c0, t - st); break; }
    }
    if (start < 0.0) return;
  }
  // from over the layer and far off, detail finer than a pixel would only be noise
  float fineFar = under ? 1.0 : 1.0 - smoothstep(100.0, 400.0, start * uTanHalf.y * 4.0 / float(textureSize(uColor, 0).y));
  float thick = uCloudAlt.y - uCloudAlt.x;
  float pxAng = 3.0 * uTanHalf.y / float(textureSize(uColor, 0).y);      // a pixel and a half, as an angle
  const float kLo[4] = float[4](0.03, 0.09, 0.21, 0.45);      // toward the sun: how far, and how long a stretch each stands for, in layer thicknesses
  const float kLw[4] = float[4](0.06, 0.08, 0.18, 0.30);
  float low  = under ? smoothstep(0.004, 0.03, mu) : 1.0;   // no edge where the layer meets the horizon
  // from over the layer the eye sees further than the weather was drawn for: it thins out toward the map's edge
  bool  edge = !under && uWeatherMap.w > 0.5 && uWeatherMap.w < 1.5;
  vec2  drift = vec2(uCloud.z * 4000.0 + uCloudTime * 18.0, uCloud.z * 900.0 + uCloudTime * 5.0);
  float tSum = 0.0, wSum = 0.0;
  vec3  C = vec3(0.0);
  float sd = dot(rd, uSunDir);
  float ph = mix(hg(sd, 0.78), hg(sd, -0.25), 0.30) * 12.566;
  vec3  white = mix(uCloudTint, vec3(1.0), uCloud.y);
  const float kExt = 0.010;                           // per metre at full density, toward the eye
  const float kSun = 0.0035;                          // toward the sun: softer, standing in for the light that goes round
  for (int seg = 0; seg < 2; ++seg) {
    float s0 = start, len = min(c1 - start, 70000.0);
    int   N = NC;
    if (seg == 1) {
      if (!globe || Tc <= 0.05 || c1 <= start + 40000.0) break;
      float from = start + 40000.0, st = (c1 - from) / 20.0;
      s0 = -1.0;
      for (int i = 0; i < 20; ++i) {
        float t = from + (float(i) + dither) * st;
        if (cloudReach(rd * t, altAt(a0, mu, t)) > 0.0) { s0 = max(from, t - st); break; }
      }
      if (s0 < 0.0) break;
      len = min(c1 - s0, 70000.0); N = NC / 2;
    }
    bool grade = inside && seg == 0;
    for (int i = 0; i < N && Tc > 0.02; ++i) {
      float fA = float(i) / float(N), fB = float(i + 1) / float(N);
      if (grade) { fA *= fA; fB *= fB; }
      float dt = len * (fB - fA);
      float t  = s0 + len * mix(fA, fB, dither);
      float fine = smoothstep(520.0, 180.0, dt) * (seg == 0 ? fineFar : 0.0);
      float al = altAt(a0, mu, t);
      vec3  rel = rd * t;
      float lod = log2(max(max(dt, t * pxAng), 167.0) / 167.0);
      gCloudLod = lod;
      // each stretch thins out toward its end, and the second comes in as the first goes
      float w = low * (1.0 - smoothstep(40000.0, 70000.0, t - s0));
      if (seg == 1) w *= smoothstep(40000.0, 70000.0, t - start);
      float dn = cloudDensity(rel, al, 5, fine) * w;
      float colTop = gColTop;
      if (edge) {
        vec2 e = abs((gw(uCamXZ + rel.xz) + drift - uWeatherMap.xy) * uWeatherMap.z);
        dn *= 1.0 - smoothstep(0.40, 0.49, max(e.x, e.y));
      }
      if (dn <= 0.001) continue;
      float ld = 0.0;
      // how high the sun stands over this cloud: from high up, not what it is at the eye
      float msL = mix(uSunDir.y, (uSunDir.y * (uRadiusM + a0) + t * sd) / (uRadiusM + al), gHi);
      gCloudLod = max(lod, 1.5);
      for (int k = 0; k < 4; ++k) {
        float tt = thick * kLo[k];
        ld += cloudDensity(rel + uSunDir * tt, al + msL * tt, 3, 0.0) * thick * kLw[k];
      }
      float tau = ld * kSun;
      float hgt = (al - uCloudAlt.x) / thick;
      vec3  sunHere = sunAt(a0, mu, sd, t, al);
      // A cloud is water drops that scatter light and keep almost none of it:
      // what goes in comes out again somewhere, in every colour alike, which is
      // why it is white. The sun's light is scattered many times on its way
      // through: each time it reaches deeper and forgets more of where the sun
      // is. So the side toward the sun is bright, and a deep cloud lets little
      // through to its base, which is dark.
      float e = 0.50 * exp(-tau) * ph + 0.42 * exp(-0.30 * tau) + 0.22 * exp(-0.06 * tau);
      e *= mix(0.60, 1.0, 1.0 - exp(-dn * 5.0 - tau * 2.0));        // thin edges toward the eye are a little darker
      // The sky lights it from above, as far down as the cloud over this point
      // lets it; the lit ground from below, as far up as the cloud under it does.
      float skyOpen = globe ? exp(-max(colTop - hgt, 0.0) * thick / 900.0) : 0.5 + 0.5 * hgt;
      float gndOpen = globe ? exp(-hgt * thick / 900.0) : 1.0 - hgt;
      vec3  L = sunHere * e + mix(uSkyAmb, uSkyAmbDay * smoothstep(-0.12, 0.6, msL), gHi) * (globe ? 0.22 + 0.78 * skyOpen : skyOpen)
              + sunHere * max(msL, 0.0) * 0.06 * gndOpen;
      float a = 1.0 - exp(-dn * kExt * dt);
      C += Tc * a * L * white;
      tSum += Tc * a * t; wSum += Tc * a;
      Tc *= 1.0 - a;
    }
  }
  if (wSum > 1e-4) {
    // The air between the eye and the cloud takes blue out of the cloud's
    // light and adds its own blue light in front. Only the first, and a white
    // cloud seen through much air is brown.
    float tc = tSum / wSum, e0 = 0.0;
    if (a0 > uThickM) {
      float b = (uRadiusM + a0) * mu;
      float dS = b * b - (a0 - uThickM) * (2.0 * uRadiusM + uThickM + a0);
      e0 = (mu < 0.0 && dS > 0.0) ? min(-b - sqrt(dS), tc) : tc;
    }
    vec3 trf;
    gAirT0 = e0; gAirHit = true;
    vec3 ins = airMarch(a0, rd, tc, dither, 8, trf);
    gAirT0 = 0.0; gAirHit = false;
    // from high up the globe under the clouds is dimmed by the air and not reddened: so are they
    trf = mix(trf, vec3(dot(trf, LUM)), gHi);
    add = C * trf + (1.0 - Tc) * ins;
    cover = 1.0 - Tc;
  } else Tc = 1.0;
}
void addClouds(float a0, vec3 rd, float dither, int NC, inout vec3 rgb, inout float alpha) {
  vec3 add; float cover, Tc;
  cloudLayer(a0, rd, dither, NC, 1e30, add, cover, Tc);
  rgb = rgb * (1.0 - cover) + add;
  alpha = 1.0 - (1.0 - alpha) * Tc;
}
// Cloud between the eye and ground t away. Only from the base of the layer up:
// under it there is none.
vec4 cloudFront(float a0, vec3 rd, float dither, int NC, float tMax) {
  vec3 add; float cover, Tc;
  cloudLayer(a0, rd, dither, NC, tMax, add, cover, Tc);
  if (a0 > uCloudAlt.y * 1.09) {
    vec3 ca; float cc, cA;
    cirrusLayer(a0, rd, tMax, ca, cc, cA);
    add = add * (1.0 - cc) + ca;
    cover = 1.0 - (1.0 - cover) * (1.0 - cc);
  }
  return vec4(add, cover);
}

// The sky in a direction: rgb, and how much of the space scene it hides.
vec4 sky(float a0, vec3 rd, float dither, int NV, int NC) {
  float mu = rd.y;
  float t1 = exitDist(a0, mu);
  bool  hit = hitsPlanet(a0, mu);
  if (hit) {
    float r0 = uRadiusM + a0, b = r0 * mu;
    t1 = min(t1, -b - sqrt(max(b * b - a0 * (2.0 * uRadiusM + a0), 0.0)));
  }
  float t0 = 0.0;
  if (a0 > uThickM) {
    // from over the air: it begins where the ray goes into it, if it does
    float r0 = uRadiusM + a0, b = r0 * mu;
    float dS = b * b - (a0 - uThickM) * (2.0 * uRadiusM + uThickM + a0);
    if (mu >= 0.0 || dS <= 0.0) return vec4(0.0);
    t0 = -b - sqrt(dS);
  }
  vec3  tr;
  gAirT0 = t0; gAirHit = hit;
  vec3  rgb = airMarch(a0, rd, t1, dither, NV, tr);
  gAirT0 = 0.0; gAirHit = false;
  float alpha = clamp(1.0 - dot(tr, LUM), 0.0, 1.0);
  // By day the sky outshines the stars; the sun itself stays.
  float lumSun = max(dot(uSunCol, LUM), 1e-20);
  // Over a wide range of brightness, in stops: a narrow one drew an edge across
  // the twilight sky where the stars and the night behind them cut out.
  float day = smoothstep(-4.3, -1.4, log(max(dot(rgb, LUM) / lumSun, 1e-9)) * 0.4343)
            * (1.0 - smoothstep(0.99985, 0.99996, dot(rd, uSunDir)));
  // not over the globe seen from above: it is lit by the same sun, and it is what is being looked at
  if (!(hit && uGlobeUnder > 0.5)) alpha = max(alpha, day);
  if (uCloud.x > 0.001) {
    // whichever is further from the eye first
    bool over = a0 > uCloudAlt.y * 1.09;
    if (!over) addCirrus(a0, rd, rgb, alpha);
    if (NC > 0) addClouds(a0, rd, dither, NC, rgb, alpha);
    if (over) addCirrus(a0, rd, rgb, alpha);
  }
  return vec4(rgb, alpha);
}

// ── Water ──
// Slope of the sea at a point: a dozen wave trains from long swell to ripples,
// each running its own way. Trains too fine for this pixel are left out of the
// slope and counted in `rough` instead: far water is not flat, it is a blur of
// facets, and that is what stretches a reflection into a path.
vec2 waterSlope(vec2 xz, float fw, out float rough) {
  vec2 s = vec2(0.0);
  rough = 0.0006;
  // bent by slow sines, not lattice noise: noise cells show up in a reflection as little squares
  vec2 q = xz + 1.6 * vec2(sin(xz.y / 7.3 + 0.4 * sin(xz.x / 5.1)), sin(xz.x / 9.1 + 0.4 * sin(xz.y / 6.3)))
              + 9.0 * vec2(sin(xz.y / 61.0 + 1.0), sin(xz.x / 47.0 + 2.0));
  float L = 70.0;
  for (int i = 0; i < 20; ++i) {
    float fi = float(i);
    // Every train runs within a fan round the wind, at an angle and a length
    // that share no ratio with the others. Trains crossing near a right angle
    // at similar lengths tile the sea with a grid of rounded squares.
    float an = 0.6 + (fract(fi * 0.6180340) - 0.5) * (0.9 + 0.07 * fi);
    vec2  d  = vec2(cos(an), sin(an));
    float k  = 6.2831853 / L;
    float st = 0.085 + 0.05 * fract(fi * 0.7548777);
    if (i < 3) st *= 0.35 + 0.15 * fi;
    st *= 0.55 + 0.45 * sin(dot(q, vec2(-d.y, d.x)) * k / 5.3 + fi * 2.0) + 0.35 * sin(dot(q, d) * k / 7.9 + fi);
    float keep = 1.0 - smoothstep(0.05, 0.28, fw / L);     // gone before it is three pixels long
    float x  = dot(d, q) * k + uTime * sqrt(9.81 * k) + fi * 1.7;
    float w  = exp(sin(x) - 1.0) * cos(x);                 // peaked crests, flat troughs
    s += d * st * w * keep;
    rough += 0.18 * st * st * (1.0 - keep * keep);
    q -= d * w * L * 0.045 * keep;                         // each train is carried by the ones under it, so none repeats
    L *= 0.71 - 0.06 * fract(fi * 0.3247180);
  }
  return s;
}
vec3 shadeWater(float a0, vec3 rd, float gd, vec3 body, float dither) {
  vec2  xz = uCamXZ + rd.xz * gd;
  float px = 2.0 * uTanHalf.y / float(textureSize(uColor, 0).y);
  // a pixel near the horizon covers a long strip of sea, not a square
  float fw = gd * px * 1.5 / sqrt(clamp(-rd.y, 0.02, 1.0));
  float rough;
  vec2  sl = waterSlope(xz, fw, rough);
  vec3  N  = normalize(vec3(-sl.x, 1.0, -sl.y));
  vec3  V  = -rd;
  float sg = sqrt(rough);
  // How much sky a pixel of sea returns is the average over every facet in it,
  // and facets tilted away from the eye return far more than the mean slope
  // says: that is why a ruffled sea is pale well below the horizon.
  float nv = max(dot(N, V), 0.0);
  float spread = 1.2 * sqrt(rough + 0.02);       // ripples too fine for any train here still tilt the facets
  float f0 = pow(1.0 - clamp(nv - spread, 0.01, 1.0), 5.0);
  float f1 = pow(1.0 - clamp(nv, 0.01, 1.0), 5.0);
  float f2 = pow(1.0 - clamp(nv + spread, 0.01, 1.0), 5.0);
  float fres = 0.02 + 0.98 * (0.25 * f0 + 0.5 * f1 + 0.25 * f2);
  vec3  R = reflect(rd, N);
  R.y = abs(R.y) + 0.30 * sg + 0.004;
  R = normalize(R);
  vec3 refl = vec3(0.0);
  vec3 sunT = uSunCol;
  float skyA = 0.0;              // how much of what is behind the air the air hides, the way the water sees it
  if (uHasAir > 0.5) {
    // Ripples below any train here smear what the sea mirrors. One sharp sample
    // draws each cloud as hard-edged islands along the wave contours.
    float ja = 6.2831853 * dither;
    vec3  jt = normalize(cross(R, vec3(0.0, 1.0, 0.0)));
    vec3  jb = cross(R, jt);
    vec3  jo = (jt * cos(ja) + jb * sin(ja)) * 0.10;
    vec3  Ra = normalize(R + jo), Rb = normalize(R - jo);
    Ra.y = abs(Ra.y) + 0.003; Rb.y = abs(Rb.y) + 0.003;
    vec4 sa = sky(a0, Ra, dither, 8, 20), sb = sky(a0, Rb, 1.0 - dither, 8, 20);
    refl = 0.5 * (sa.rgb + sb.rgb);
    skyA = 0.5 * (sa.a + sb.a);
    float msun = uSunDir.y;
    sunT = uSunCol * exp(-sunDepth(a0, msun) * gExt) * sunVis(a0, msun);
  }
  // The night sky in the water: the picture behind the ground view, looked up
  // where the mirrored ray leaves the frame. Sky outside the frame cannot be
  // mirrored, so it fades toward the edges. Not the sun: its path is drawn below.
  if (uSpaceOn > 0.5 && skyA < 0.999) {
    vec3 rv = transpose(uViewInv) * R;
    if (rv.z < -1e-4) {
      vec2 uv = 0.5 + 0.5 * (rv.xy / -rv.z) / uTanHalf;
      vec2 e  = min(uv, 1.0 - uv);
      float inside = smoothstep(0.0, 0.06, min(e.x, e.y));
      float notSun = 1.0 - smoothstep(0.9990, 0.9998, dot(R, uSunDir));
      if (inside > 0.0) refl += (1.0 - skyA) * inside * notSun * textureLod(uSpaceTex, uv, 0.0).rgb;
    }
  }
  // the sun's own reflection, spread over every facet that could send it here
  vec3  H  = normalize(uSunDir + V);
  float nh = max(dot(N, H), 1e-3);
  float tan2 = (1.0 - nh * nh) / (nh * nh);
  float s2 = rough + 0.011;          // ripples finer than any train here: without them the sun draws thin rings round each crest
  float glit = exp(-tan2 / (2.0 * s2)) / (25.13 * s2 * max(V.y + sg, 0.04));
  float fh = 0.02 + 0.98 * pow(1.0 - max(dot(H, V), 0.0), 5.0);
  if (uDebug > 3.5) return (uDebug < 4.5) ? vec3(fres) * dot(uSunCol, LUM) : (uDebug < 5.5) ? refl : vec3(sl * 2.0 + 0.5, 0.5) * dot(uSunCol, LUM) * 0.2;
  // and the same path under a moon or a bright planet
  vec3 glint = vec3(0.0);
  for (int i = 0; i < uGlintCount; ++i) {
    vec3  Hg = normalize(uGlintDir[i] + V);
    float ng = max(dot(N, Hg), 1e-3);
    float tg = (1.0 - ng * ng) / (ng * ng);
    float gg = exp(-tg / (2.0 * s2)) / (25.13 * s2 * max(V.y + sg, 0.04));
    float fg = 0.02 + 0.98 * pow(1.0 - max(dot(Hg, V), 0.0), 5.0);
    glint += uGlintCol[i] * gg * fg * smoothstep(-0.01, 0.04, uGlintDir[i].y);
  }
  return mix(body, refl, fres) + sunT * glit * fh * step(0.0, uSunDir.y + 0.02) + glint;
}

void main() {
  FragFront = vec4(0.0);
  if (uPass == 4) {
    vec2 wp = uWeatherMap.xy + (vUV - 0.5) / uWeatherMap.z;
    if (uGlobeCloud0.x > 0.0) {
      // wp is a point of the site: the globe's own deck over it, with the local
      // weather only breaking it up a little
      vec3  d  = normalize(uWP0 + (uWE * wp.x - uWN * wp.y) / uRadiusM);
      float cd = cloudField(d, uGlobeCloud0, uGlobeCloud1);
      // The cells ride with the deck: laid out where the deck was when it had not drifted.
      float ca = cos(uGlobeCloud1.w), sa = sin(uGlobeCloud1.w);
      vec3  dk = vec3(d.x * ca - d.z * sa, d.y, d.x * sa + d.z * ca);
      // four sizes, from a hundredth of the radius down: evened out so that a
      // place the globe shows half covered is half covered here
      float cells = smoothstep(0.22, 0.72, cfbm(dk * 100.0 + vec3(3.7, 1.1, 8.3), 4));
      FragColor = vec4(cd, cells, 0.0, 1.0);
    } else FragColor = vec4(weatherAt(wp), 0.0, 1.0);
    return;
  }
  if (uPass == 3) {
    vec2 sz = vec2(textureSize(uSunLut, 0));
    vec2 q = (gl_FragCoord.xy - 0.5) / (sz - 1.0);
    float sgn = 2.0 * q.x - 1.0;
    float mu = sgn >= 0.0 ? sgn * sgn : -0.5 * sgn * sgn;
    FragColor = vec4(sunDepthMarch(q.y * q.y * uThickM, mu), 0.0, 0.0, 1.0);
    return;
  }
  vec4  g     = texture(uColor, vUV);
  float gd    = texture(uDistTex, vUV).r;
  bool  land  = g.a > 0.5;
  bool  water = g.a > 1.5;
  bool  air   = uHasAir > 0.5;
  if (!air && !land) discard;
  if (uPass == 2 && !land) { FragColor = texture(uSkyTex, vUV) * uFade; return; }
  gSca = uScatter * 1.35;
  // Ozone: takes green and orange out of long paths. It is what makes the sky
  // overhead stay blue at dusk and the low sun go red instead of yellow.
  float blue = clamp((uScatter.b - uScatter.r) / max(uScatter.b, 1e-3), 0.0, 1.0);
  gExt = gSca + vec3(0.085, 0.170, 0.016) * blue;

  vec2  ndc = vUV * 2.0 - 1.0;
  vec3  rd  = normalize(uViewInv * vec3(ndc * uTanHalf, -1.0));
  float a0  = max(uCamAlt, 0.0);
  gEye = a0;
  gHi  = uGlobeUnder > 0.5 ? smoothstep(uCloudAlt.x * 13.6, uCloudAlt.x * 136.0, a0) : 0.0;
  // an ordered pattern, not white noise: its error is spread evenly, so it reads as smooth instead of as grain
  float dither = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
  // From the base of the cloud layer up, cloud can lie between the eye and the ground.
  bool  front = air && uCloud.x > 0.001 && a0 >= uCloudAlt.x;

  if (uPass == 1) {
    // nothing to draw where every pixel this one could be spread over is ground
    vec2 px = 1.0 / vec2(textureSize(uColor, 0));
    float open = 0.0;
    for (int j = -1; j <= 1; ++j) for (int i = -1; i <= 1; ++i) {
      vec4 a4 = textureGather(uColor, vUV + vec2(i, j) * 2.0 * px, 3);
      open += dot(vec4(lessThan(a4, vec4(0.5))), vec4(1.0));
    }
    // and no cloud in front of the ground where every such pixel is sky
    if (front && open < 35.5) FragFront = cloudFront(a0, rd, dither, 64, land ? gd : 1e30);
    if (open < 0.5) {
      if (uGFade >= 1.0) { FragColor = vec4(0.0); return; }
      // ground that is only part of the picture yet: the sky over the globe shows through it
      FragColor = sky(a0, rd, dither, 16, 40); FragColor.rgb *= uDim;
      return;
    }
    land = false;
  }

  if (!land) {
    FragColor = sky(a0, rd, dither, 32, a0 > uCloudAlt.x * 10.0 ? 64 : 110);
    FragColor.rgb *= uDim;
    if (uPass != 1) FragColor *= uFade;
    return;
  }
  vec3 col = g.rgb;
  if (water) col = shadeWater(a0, rd, gd, g.rgb, dither);
  if (air && !(water && uDebug > 3.5)) {
    vec3 tr;
    gAirHit = true;
    vec3 ins = airMarch(a0, rd, gd, dither, 20, tr);
    gAirHit = false;
    col = col * tr + ins;
  }
  if (front) {
    vec4 cf = (uPass == 2) ? texture(uFrontTex, vUV) : cloudFront(a0, rd, dither, 48, gd);
    col = col * (1.0 - cf.a) + cf.rgb;
  }
  FragColor = vec4(col * uDim, 1.0) * uGFade;
  if (uPass == 2 && uGFade < 1.0) FragColor += (1.0 - uGFade) * uFade * texture(uSkyTex, vUV);
}
