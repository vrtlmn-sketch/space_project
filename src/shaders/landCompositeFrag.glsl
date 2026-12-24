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
layout (location = 2) out vec4 FragOk;      // the half-size pass only: r = the sky here was worked out, g = the cloud in front was
// The half-size pass a part at a time (landSkyKeepFrag): xy = which texel of
// each block of four this frame works out, z = 1 while it does. The target is
// then a quarter the size, one texel to a block.
uniform vec4  uKeep;
uniform vec2  uKeepSize;      // the half-size picture's size
layout (location = 1) out vec4 FragFront;   // the half-size pass only: cloud between the eye and the ground (what it adds, what it hides)

uniform sampler2D uColor;       // ground radiance, a = 1 ground, 2 open water (rgb = the water's own colour)
uniform sampler2D uDistTex;     // metres to the ground
uniform sampler2D uSkyTex;      // the sky and its clouds, drawn first at half size
uniform sampler2D uFrontTex;    // and the cloud in front of the ground, from that same pass
uniform sampler2D uSunLut;
uniform sampler2D uWeather;     // where clouds are and how tall, drawn once over the whole reach of the sky
uniform sampler3D uNoise3;      // the stored cloud noise: a block that repeats in every direction (landNoiseFrag.glsl fills it)
uniform float uCloudSunOn;
uniform vec3  uSunMap;          // the sun's direction in the weather map's frame
uniform vec3  uSunDeck;         // and in the space the clouds' shapes are laid out in
uniform sampler3D uAirIns, uAirTr;   // the air between the eye and ground, by place in the view and distance: its light, and what it lets through
uniform float uGScale;          // 1 = the ground's buffer is smaller than the view: it is enlarged here
uniform vec4  uAirAlt;           // from above all the ground the block is kept by the ground's HEIGHT, not its distance: (on, lowest, highest, how many heights)
uniform float uAirLut, uAirMax, uAirMin, uAirW;   // looked up there (1) or marched for each pixel; the furthest distance kept; pass 7: the distance being filled, as its cube root's share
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
#include "cloud_blast.glsl"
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
vec2  gMapUV = vec2(0.5);  // what the last point asked about left behind: its place on the map,
float gRise = 0.0, gGrow = 0.0, gMapZ = 0.0;   // how the air rises there, how much billows count, the map's edge fade,
vec3  gQ = vec3(0.0);                          // and its place in the stored noise
vec3 globeWeather(vec3 dF) {
  // A blast moves the deck (cloud_blast.glsl): read from where its cloud came
  // from. Its ground zero is given in this frame, the one under the eye.
  float bDens = 1.0, bAdd = 0.0;
  if (uBlastN > 0) dF = blastWarp(dF, bDens, bAdd);
  vec3 vm = uToMap * dF;
  if (vm.y < 0.05) return vec3(0.0);
  vec2 uv = uRadiusM * vm.xz / vm.y * uWeatherMap.z;
  float e = max(abs(uv.x), abs(uv.y));
  if (e >= 0.49) return vec3(0.0);
  gMapUV = uv + 0.5;
  vec2 w = texture(uWeather, uv + 0.5).rg;
  w.x = clamp(w.x * bDens + bAdd, 0.0, 1.0);
  return vec3(w, 1.0 - smoothstep(0.42, 0.49, e));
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
// What the globe shows as cloud over a place is a soft white of some opacity.
// Here that is, first, a thin sheet of cloud exactly that opaque seen from
// above: the same shape and softness as the globe's. Out of the sheet, heaps
// stand where the cells (spread evenly over 0..1, and much smaller than the
// globe's shapes) are under the globe's value, taller the further under: few
// and low in thin cloud, crowded and tall in thick. From high up (near = 0)
// there is only the sheet; the heaps come up out of it on the way down. So
// the globe's cloud and the clouds flown through are one thing, with detail
// added.
// x = how the air rises, y = how thin the cloud is drawn, z = how much of it is heap.
float gSigma = 1.0, gSheet = 0.0;    // how thin the last cloud asked about is drawn, and how high its sheet rises
float cloudNearK(float dist) { return 1.0 - smoothstep(0.08 * uRadiusM, 0.15 * uRadiusM, gEye); }
vec3 cloudForm(vec2 wm, float near) {
  // The globe's cloud alone gives the shape: a cloud that is one cloud from
  // space is one cloud from the ground. Thin at its edge, where the globe
  // shows it thin, and deep in its middle. No cells break it up.
  float x  = clamp(wm.x, 0.0, 1.0);
  float rv = 0.08 + 0.07 * smoothstep(0.0, 0.12, x) + 0.22 * x * x;      // the sheet: all there is from high up
  float body = near * smoothstep(0.04, 0.40, x);                           // how far the middle has grown into a deep, dense cloud
  float rise = x <= 0.001 ? 0.0 : rv + body * 0.60 * x * x;
  gSheet = rv;
  float D  = clamp((rise - 0.08) / 1.12, 0.02, 0.96) * (uCloudAlt.y - uCloudAlt.x);
  float thin = clamp(-log(1.0 - 0.97 * x) / (0.010 * D), 0.0, 1.0);
  // billows only on the deep part: they add heads to its top, they do not cut the cloud up
  return vec3(rise, mix(thin, 1.0, body), body);
}
// How hard it must rise to reach a height: more the higher, but what gets to
// the top of the weather spreads out there (a storm's anvil).
float cloudNeed(float hgt, out float anvil) {
  anvil = smoothstep(0.84, 0.88, hgt) * (1.0 - smoothstep(0.94, 0.97, hgt));
  return mix(0.08 + 1.12 * hgt, 0.96, anvil);
}
// Cloud toward the sun from a place on the weather map (uv 0..1) at a height
// in the layer: the march's two far looks (21% and 45% of the layer's depth
// away), without billows, read off the map where they fall.
float sunFar(vec2 uv01, float hv) {
  float thick = uCloudAlt.y - uCloudAlt.x;
  vec2  p = (uv01 - 0.5) / uWeatherMap.z;
  vec3  P = normalize(vec3(p.x, uRadiusM, p.y)) * (uRadiusM + uCloudAlt.x + hv * thick);
  float s = 0.0;
  for (int k = 0; k < 2; ++k) {
    vec3  Q = P + uSunMap * thick * (k == 0 ? 0.21 : 0.45);
    float r = length(Q), h = (r - uRadiusM - uCloudAlt.x) / thick;
    vec3  dq = Q / r;
    if (h <= 0.0 || h >= 1.0 || dq.y < 0.05) continue;
    vec2  uv = uRadiusM * dq.xz / dq.y * uWeatherMap.z;
    float e = max(abs(uv.x), abs(uv.y));
    if (e >= 0.49) continue;
    float anvil;
    vec3  cf = cloudForm(textureLod(uWeather, uv + 0.5, 0.0).rg, 1.0);
    float d = cf.x - cloudNeed(h, anvil);
    s += cf.y * clamp(d / max(uCloud.w * 0.55, 0.03), 0.0, 1.0) * smoothstep(0.0, 0.025, h) * (1.0 - smoothstep(0.95, 1.0, h))
       * (1.0 - smoothstep(0.42, 0.49, e)) * (k == 0 ? 0.18 : 0.30);
  }
  return s;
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
  return cloudForm(wm.xy, cloudNearK(0.0)).x - cloudNeed(hgt, anvil) + billowMax() * smoothstep(0.0, 0.15, wm.x);
}
// Clouds linked to the globe. Rising air turns to cloud at one height: the
// flat base. The harder it rises the higher the cloud grows. What reaches the
// top of the weather can rise no further and spreads out there.
float cloudGlobe(vec3 rel, float alt, float hgt, int oct, float fine) {
  vec3 dF = normalize(vec3(rel.x, uRadiusM + gEye + rel.y, rel.z));
  vec3 wm = globeWeather(dF);
  if (wm.z <= 0.0) return 0.0;
  vec3  cf = cloudForm(wm.xy, cloudNearK(0.0));
  float rise = cf.x;
  gSigma = cf.y;
  gRise = rise; // Billows roughen the top by a share of the cloud's own depth. At their full
  // size they were as tall as the cloud and cut one big cloud into many of
  // their own size (16 km).
  // (and only on the deep part: on the thin sheet they stood as rows of dots, the stored noise repeating)
  gGrow = clamp(0.7 * (rise - 0.08), 0.0, 1.0) * cf.z; gMapZ = wm.z;
  gColTop = rise > 0.96 ? 0.96 : clamp((rise - 0.08) / 1.12, 0.0, 1.0);
  float anvil;
  float need = cloudNeed(hgt, anvil);
  // billows shape a cloud that is there; they make none where the globe is clear
  float grow = gGrow * (1.0 - 0.6 * anvil);
  float m = rise - need;
  if (m + billowMax() * grow <= 0.0) return 0.0;
  vec3  pd = uToDeck * dF;
  float d;
  if (uNoiseOn > 0.5) {
    // the stored block, 16 km to a side, and again 51 km to a side turned another way, so no repeat shows
    vec3 q  = pd * ((uRadiusM + alt) / 16000.0);
    gQ = q;
    vec4 n1 = textureLod(uNoise3, q + vec3(0.0, uTime / 3600.0, 0.0), gCloudLod);        // they also slowly change shape
    float n2 = textureLod(uNoise3, q.zxy * 0.3137 + vec3(0.37, 0.11, 0.73), max(gCloudLod - 1.67, 0.0)).r;
    float B = 0.5 * n2 + 0.35 * n1.r + 0.15 * dot(n1.gba, vec3(0.625, 0.25, 0.125));
    // (billows shape the heaps; the sheet they stand in is never cut by them)
    d = max(m + 0.8 * (B - billowMean()) * grow, min(m, gSheet - need));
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
  return clamp(d / max(uCloud.w * 0.55, 0.03), 0.0, 1.0) * smoothstep(0.0, 0.025, hgt) * (1.0 - smoothstep(0.95, 1.0, hgt)) * wm.z * gSigma;
}
// The cloud a short way from the last point asked about, at another height:
// the same place on the map, so only the billows are read again.
float cloudNear(float hgt, vec3 q) {
  if (hgt <= 0.0 || hgt >= 1.0) return 0.0;
  float anvil;
  float d = gRise - cloudNeed(hgt, anvil);
  if (uNoiseOn > 0.5) {
    float grow = gGrow * (1.0 - 0.6 * anvil);
    if (d + billowMax() * grow <= 0.0) return 0.0;
    vec4 n1 = textureLod(uNoise3, q + vec3(0.0, uTime / 3600.0, 0.0), gCloudLod);
    float n2 = textureLod(uNoise3, q.zxy * 0.3137 + vec3(0.37, 0.11, 0.73), max(gCloudLod - 1.67, 0.0)).r;
    d = max(d + 0.8 * (0.5 * n2 + 0.35 * n1.r + 0.15 * dot(n1.gba, vec3(0.625, 0.25, 0.125)) - billowMean()) * grow, min(d, gSheet - cloudNeed(hgt, anvil)));
  }
  if (d <= 0.0) return 0.0;
  return clamp(d / max(uCloud.w * 0.55, 0.03), 0.0, 1.0) * smoothstep(0.0, 0.025, hgt) * (1.0 - smoothstep(0.95, 1.0, hgt)) * gMapZ * gSigma;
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
  // Not with the globe's clouds: their thin edge is the sheet now, and this
  // flat streaked shell lay over it as stripes and flipped when flown through.
  if (uWeatherMap.w > 1.5) return;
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
      vec2  mapUV = gMapUV;
      if (edge) {
        vec2 e = abs((gw(uCamXZ + rel.xz) + drift - uWeatherMap.xy) * uWeatherMap.z);
        dn *= 1.0 - smoothstep(0.40, 0.49, max(e.x, e.y));
      }
      if (dn <= 0.00002) continue;
      float sig = gSigma;
      float ld = 0.0;
      // how high the sun stands over this cloud: from high up, not what it is at the eye
      float msL = mix(uSunDir.y, (uSunDir.y * (uRadiusM + a0) + t * sd) / (uRadiusM + al), gHi);
      gCloudLod = max(lod, 1.5);
      if (globe && uCloudSunOn > 0.5) {
        // The two far looks toward the sun are stored by place and height (they
        // see whole clouds, not billows); the two near ones are one look at
        // the billows, at the place on the map this step already read.
        float tt = thick * 0.06;
        ld = (cloudNear((al + msL * tt - uCloudAlt.x) / thick, gQ + uSunDeck * (tt / 16000.0)) * 0.14
            + sunFar(mapUV, (al - uCloudAlt.x) / thick) * sig) * thick;
      } else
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
      // Seen from over the clouds: a face the sun does not reach is down among
      // other cloud, and the sky's light does not reach all of it either. That
      // is what shows towers and heaps as solid from above. (From under the
      // layer the bases are lit as they were.)
      float occ = mix(1.0, 0.30 + 0.70 * exp(-0.35 * tau), smoothstep(uCloudAlt.x, uCloudAlt.x + 0.5 * thick, a0));
      vec3  L = sunHere * e + occ * mix(uSkyAmb, uSkyAmbDay * smoothstep(-0.12, 0.6, msL), gHi) * (globe ? 0.22 + 0.78 * skyOpen : skyOpen)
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
// How much of the sun reaches ground a way off, under the clouds between it
// and the sun: the cloud's column where the sun's line crosses the low part of
// the layer, without billows.
float cloudShadow(vec3 rel) {
  if (uWeatherMap.w < 1.5 || uSunDir.y < 0.03) return 1.0;
  float thick = uCloudAlt.y - uCloudAlt.x;
  float galt  = length(vec3(rel.x, uRadiusM + gEye + rel.y, rel.z)) - uRadiusM;
  vec3  Q  = rel + uSunDir * ((uCloudAlt.x + 0.10 * thick - galt) / max(uSunDir.y, 0.12));
  vec3  wm = globeWeather(normalize(vec3(Q.x, uRadiusM + gEye + Q.y, Q.z)));
  if (wm.z <= 0.0) return 1.0;
  vec3  cf = cloudForm(wm.xy, cloudNearK(0.0));
  if (cf.x <= 0.08) return 1.0;
  float tau = clamp((cf.x - 0.08) / 1.12, 0.0, 0.96) * thick * 0.0035 * cf.y * wm.z;
  return exp(-tau);
}
void addClouds(float a0, vec3 rd, float dither, int NC, inout vec3 rgb, inout float alpha) {
  vec3 add; float cover, Tc;
  cloudLayer(a0, rd, dither, NC, 1e30, add, cover, Tc);
  rgb = rgb * (1.0 - cover) + add;
  alpha = 1.0 - (1.0 - alpha) * Tc;
}
// Cloud between the eye and ground t away. Only from the base of the layer up:
// under it there is none.
float gFrontTc = 1.0;      // what the last cloudFront let through of what is behind
vec4 cloudFront(float a0, vec3 rd, float dither, int NC, float tMax) {
  vec3 add; float cover, Tc;
  cloudLayer(a0, rd, dither, NC, tMax, add, cover, Tc);
  gFrontTc = Tc;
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
// The sky by direction, for the sea to mirror: its upper half laid out as a
// square (pass 5 fills it, a part a frame). Every pixel of water used to march
// the air and the clouds twice over for what it mirrors.
uniform sampler2D uDome;
uniform float uDomeOn;
uniform float uFastW;         // 1 = the wave trains' fixed numbers are read from the table below
vec4 skyDome(vec3 d) {
  d.y = max(d.y, 0.0);
  vec3 n = d / (abs(d.x) + abs(d.y) + abs(d.z));
  return textureLod(uDome, vec2(n.x + n.z, n.x - n.z) * 0.5 + 0.5, 0.0);
}
// What the loop in waterSlope works out for each train from its number alone:
// direction, wave number, steepness; pace, length.
const vec4 kWaveA[20] = vec4[20](
  vec4(0.988771081, 0.149438173, 0.0897597894, 0.0297500007),
  vec4(0.755425513, 0.655234516, 0.126422256, 0.0613719448),
  vec4(0.947487533, 0.319792777, 0.183083504, 0.0718170479),
  vec4(0.54613471, 0.837697387, 0.272837967, 0.0982316583),
  vec4(0.843451321, 0.537205577, 0.418751657, 0.0859755352),
  vec4(0.996155739, 0.0875999853, 0.605073273, 0.123719417),
  vec4(0.641127884, 0.767434061, 0.899624109, 0.111463323),
  vec4(0.936434329, 0.350842893, 1.37746453, 0.0992072001),
  vec4(0.316615373, 0.948554039, 1.98591101, 0.086951077),
  vec4(0.767843544, 0.640637398, 2.94586396, 0.124694958),
  vec4(0.996082544, 0.0884281173, 4.49989176, 0.112438835),
  vec4(0.455124021, 0.890428066, 6.47308874, 0.100182734),
  vec4(0.89845866, 0.439058095, 9.58002281, 0.0879266337),
  vec4(0.970702231, -0.24028559, 14.5991755, 0.125670493),
  vec4(0.63200742, 0.774962306, 20.9541512, 0.113414392),
  vec4(0.988395333, 0.151903644, 30.9406548, 0.101158246),
  vec4(0.184867695, 0.98276341, 47.039875, 0.0889021531),
  vec4(0.817494571, 0.575936258, 67.3662491, 0.126646057),
  vec4(0.977855802, -0.209279731, 99.244957, 0.114389911),
  vec4(0.41659376, 0.909092784, 150.52977, 0.102133811));
const vec2 kWaveB[20] = vec2[20](
  vec2(0.93837285, 70.0),
  vec2(1.11364377, 49.6999969),
  vec2(1.34016764, 34.3186874),
  vec2(1.63601363, 23.0289993),
  vec2(2.02680874, 15.0045624),
  vec2(2.43634343, 10.3841724),
  vec2(2.9707427, 6.98423433),
  vec2(3.67599344, 4.56141376),
  vec2(4.41381788, 3.16388059),
  vec2(5.375772, 2.13288379),
  vec2(6.64409065, 1.3962971),
  vec2(7.96875191, 0.970662653),
  vec2(9.69432926, 0.655863285),
  vec2(11.9673681, 0.43037948),
  vec2(14.3373718, 0.299853981),
  vec2(17.4220505, 0.20307216),
  vec2(21.4816475, 0.133571476),
  vec2(25.7072544, 0.0932690427),
  vec2(31.2024536, 0.0633098707),
  vec2(38.4278183, 0.0417404845));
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
  if (uFastW > 0.5) {
    for (int i = 0; i < 20; ++i) {
      float fi = float(i);
      vec4  A  = kWaveA[i];
      vec2  B  = kWaveB[i];
      vec2  d  = A.xy;
      float dq = dot(d, q);
      float st = A.w * (0.55 + 0.45 * sin(dot(q, vec2(-d.y, d.x)) * A.z / 5.3 + fi * 2.0) + 0.35 * sin(dq * A.z / 7.9 + fi));
      float keep = 1.0 - smoothstep(0.05, 0.28, fw / B.y);
      // a train too fine for this pixel only roughens it: its own shape is not needed
      if (keep <= 0.0) { rough += 0.18 * st * st; continue; }
      float x  = dq * A.z + uTime * B.x + fi * 1.7;
      float w  = exp(sin(x) - 1.0) * cos(x);
      s += d * st * w * keep;
      rough += 0.18 * st * st * (1.0 - keep * keep);
      q -= d * w * B.y * 0.045 * keep;
    }
    return s;
  }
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
    vec4 sa, sb;
    if (uDomeOn > 0.5) { sa = skyDome(Ra); sb = skyDome(Rb); }
    else { sa = sky(a0, Ra, dither, 8, 20); sb = sky(a0, Rb, 1.0 - dither, 8, 20); }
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
  FragOk    = vec4(0.0);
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
      // four sizes, from 20 km down on an Earth: evened out so that a
      // place the globe shows half covered is half covered here
      FragColor = vec4(cd, 0.0, 0.0, 1.0);     // (the cells that used to go in g are not read any more)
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
  bool  part  = uPass == 1 && uKeep.z > 0.5;
  // the place in the half-size picture this is worked out for
  vec2  fc    = part ? floor(gl_FragCoord.xy) * 2.0 + uKeep.xy + 0.5 : gl_FragCoord.xy;
  vec2  uv    = part ? fc / uKeepSize : vUV;
  vec4  g     = texture(uColor, uv);
  float gd    = texture(uDistTex, uv).r;
  // The ground's buffer enlarged: each pixel is blended from the four texels
  // round it, but only from those of one kind (ground, or water), never with
  // the sky's empty texels; how much of it is ground at all softens the outline.
  float edge = 1.0;
  if (uGScale > 0.5 && (uPass == 0 || uPass == 2)) {
    vec2 sz = vec2(textureSize(uColor, 0));
    vec2 st = uv * sz - 0.5, fl = floor(st), fr = st - fl, gc = (fl + 1.0) / sz;
    vec4 A  = textureGather(uColor, gc, 3);
    vec4 w  = vec4((1.0 - fr.x) * fr.y, fr.x * fr.y, fr.x * (1.0 - fr.y), (1.0 - fr.x) * (1.0 - fr.y));
    vec4 isL = step(0.5, A), wl = w * isL;
    float cov = dot(wl, vec4(1.0));
    if (cov < 0.25) { g.a = 0.0; gd = 1e9; }
    else {
      float best = max(max(wl.x, wl.y), max(wl.z, wl.w));
      float cls  = wl.x == best ? A.x : wl.y == best ? A.y : wl.z == best ? A.z : A.w;
      vec4  isW  = step(1.5, A);
      vec4  ws   = wl * (cls > 1.5 ? isW : 1.0 - isW);
      ws /= max(dot(ws, vec4(1.0)), 1e-6);
      g = vec4(dot(textureGather(uColor, gc, 0), ws), dot(textureGather(uColor, gc, 1), ws), dot(textureGather(uColor, gc, 2), ws), cls);
      gd = dot(textureGather(uDistTex, gc, 0), ws);
      edge = clamp((cov - 0.25) * 2.0, 0.0, 1.0);
    }
  }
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

  vec2  ndc = uv * 2.0 - 1.0;
  vec3  rd  = normalize(uViewInv * vec3(ndc * uTanHalf, -1.0));
  float a0  = max(uCamAlt, 0.0);
  gEye = a0;
  gHi  = uGlobeUnder > 0.5 ? smoothstep(uCloudAlt.x * 13.6, uCloudAlt.x * 136.0, a0) : 0.0;
  // an ordered pattern, not white noise: its error is spread evenly, so it reads as smooth instead of as grain
  float dither = fract(52.9829189 * fract(dot(fc, vec2(0.06711056, 0.00583715))));
  // From the base of the cloud layer up, cloud can lie between the eye and the ground.
  bool  front = air && uCloud.x > 0.001 && a0 >= uCloudAlt.x;

  if (uPass == 7) {
    // The air out to one distance, for every direction of the view: ground
    // pixels look it up. It is smooth across the view and in distance, so a
    // small block holds it.
    float aw = uAirW < 0.0 ? float(gl_Layer) / (uAirAlt.x > 0.5 ? uAirAlt.w - 1.0 : 63.0) : uAirW;      // all of them in one draw: by the layer
    float t = uAirMin + (uAirMax - uAirMin) * aw * aw * aw;
    if (uAirAlt.x > 0.5) {
      // Seen from above, the air changes fastest in the last kilometre over the
      // ground, and set distances from the eye fall kilometres short of the
      // ground or under it: what lay between them was wrong by an amount that
      // went round once a distance, in rings. Kept by the ground's height, each
      // is the air to where this ray comes down to that height: exact for it.
      float h  = mix(uAirAlt.y, uAirAlt.z, aw);
      float r0 = uRadiusM + a0, b = r0 * rd.y;
      t = max(-b - sqrt(max(b * b + (h - a0) * (2.0 * uRadiusM + h + a0), 0.0)), 0.0);
    }
    vec3  tr = vec3(1.0), ins = vec3(0.0);
    if (t > 0.0) { gAirHit = true; ins = airMarch(a0, rd, t, 0.5, 20, tr); }
    FragColor = vec4(ins, 1.0);
    FragFront = vec4(tr, 1.0);
    return;
  }
  if (uPass == 5) {
    // the sky by direction, for the sea to mirror (skyDome)
    vec2 e = vUV * 2.0 - 1.0;
    vec2 t = 0.5 * vec2(e.x + e.y, e.x - e.y);
    rd = normalize(vec3(t.x, max(1.0 - abs(t.x) - abs(t.y), 0.0), t.y));
    rd.y = max(rd.y, 0.003);
    rd = normalize(rd);
    land = false;
  }
  if (uPass == 1) {
    // nothing to draw where every pixel this one could be spread over is ground
    vec2 px = 1.0 / vec2(textureSize(uColor, 0));
    float open = 0.0, full = 35.5;
    if (part) {
      // This texel may stand in for any of its block of four: by what the whole block is spread over.
      vec2 bc = (floor(gl_FragCoord.xy) * 2.0 + 1.0) / uKeepSize;
      for (int j = 0; j < 4; ++j) for (int i = 0; i < 4; ++i) {
        vec4 a4 = textureGather(uColor, bc + (vec2(i, j) * 2.0 - 3.0) * px, 3);
        open += dot(vec4(lessThan(a4, vec4(0.5))), vec4(1.0));
      }
      full = 63.5;
    } else
    for (int j = -1; j <= 1; ++j) for (int i = -1; i <= 1; ++i) {
      vec4 a4 = textureGather(uColor, vUV + vec2(i, j) * 2.0 * px, 3);
      open += dot(vec4(lessThan(a4, vec4(0.5))), vec4(1.0));
    }
    // and no cloud in front of the ground where every such pixel is sky
    bool gotFront = false;
    if (front && open < full) { FragFront = cloudFront(a0, rd, dither, 64, land ? gd : 1e30); FragOk.g = 1.0; gotFront = true; }
    if (open < 0.5) {
      if (uGFade >= 1.0) { FragColor = vec4(0.0); return; }
      // ground that is only part of the picture yet: the sky over the globe shows through it
      FragOk.r = 1.0;
      // The cloud between the eye and the ground has just been marched, and the
      // globe lies where the ground does: it is the same cloud, not marched again.
      if (gotFront && land && uWeatherMap.w > 1.5) {
        FragColor = sky(a0, rd, dither, 16, 0);
        FragColor.rgb = FragColor.rgb * (1.0 - FragFront.a) + FragFront.rgb;
        FragColor.a = 1.0 - (1.0 - FragColor.a) * gFrontTc;
      } else FragColor = sky(a0, rd, dither, 16, 40);
      FragColor.rgb *= uDim;
      return;
    }
    FragOk.r = 1.0;
    land = false;
  }

  if (!land) {
    bool dome = uPass == 5;      // as the sea asks for it: fewer steps, and not dimmed here
    FragColor = sky(a0, rd, dither, dome ? 8 : 32, dome ? 20 : (a0 > uCloudAlt.x * 10.0 ? 64 : 110));
    if (dome) return;
    FragColor.rgb *= uDim;
    if (uPass != 1) FragColor *= uFade;
    return;
  }
  vec3 col = g.rgb;
  if (water) col = shadeWater(a0, rd, gd, g.rgb, dither);
  // Clouds shade ground and sea seen from a way off (near ground is lit by the site's own light).
  if (air && uCloud.x > 0.001 && gd > 3000.0)
    col *= mix(1.0, mix(0.36, 1.0, cloudShadow(rd * gd)), smoothstep(3000.0, 30000.0, gd));
  if (air && !(water && uDebug > 3.5)) {
    vec3 tr, ins;
    if (uAirLut > 0.5 && uAirAlt.x > 0.5) {
      float zf = clamp((altAt(a0, rd.y, gd) - uAirAlt.y) / (uAirAlt.z - uAirAlt.y), 0.0, 1.0) * (uAirAlt.w - 1.0);
      vec3  q  = vec3(uv, (zf + 0.5) / 64.0);
      ins = texture(uAirIns, q).rgb; tr = texture(uAirTr, q).rgb;
    } else if (uAirLut > 0.5) {
      // A smooth curve through the four kept distances round this one. Straight
      // lines between two left a kink at each, seen as rings round the point
      // under the camera.
      float zf = pow(clamp((gd - uAirMin) / (uAirMax - uAirMin), 0.0, 1.0), 1.0 / 3.0) * 63.0;
      float k = floor(zf), x = zf - k, x2 = x * x, x3 = x2 * x;
      vec4  cw = 0.5 * vec4(-x3 + 2.0 * x2 - x, 3.0 * x3 - 5.0 * x2 + 2.0, -3.0 * x3 + 4.0 * x2 + x, x3 - x2);
      ins = vec3(0.0); tr = vec3(0.0);
      for (int i = 0; i < 4; ++i) {
        vec3 q = vec3(uv, (clamp(k + float(i) - 1.0, 0.0, 63.0) + 0.5) / 64.0);
        ins += cw[i] * texture(uAirIns, q).rgb;
        tr  += cw[i] * texture(uAirTr, q).rgb;
      }
      ins = max(ins, vec3(0.0)); tr = clamp(tr, 0.0, 1.0);
    } else {
      gAirHit = true;
      ins = airMarch(a0, rd, gd, dither, 20, tr);
      gAirHit = false;
    }
    col = col * tr + ins;
  }
  if (front) {
    vec4 cf = (uPass == 2) ? texture(uFrontTex, vUV) : cloudFront(a0, rd, dither, 48, gd);
    col = col * (1.0 - cf.a) + cf.rgb;
  }
  FragColor = vec4(col * uDim, 1.0) * uGFade;
  if (uPass == 2 && uGFade < 1.0) FragColor += (1.0 - uGFade) * uFade * texture(uSkyTex, vUV);
  if (edge < 1.0) {
    if (uPass == 2) FragColor = mix(texture(uSkyTex, vUV) * uFade, FragColor, edge);
    else if (!air) FragColor *= edge;
  }
}
