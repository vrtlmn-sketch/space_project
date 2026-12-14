#version 460 core
layout (location = 0) in vec3 aPos;      // absolute (galaxy-local) position — used for dust field
layout (location = 2) in float aRim;     // world-lit rim factor (3D-correct edge lighting)
// Frozen copy of the position taken when the particle set was defined. The
// star's identity hashes on THIS, so a physics step cannot re-roll it. Only the
// particle path binds it (chunks hash on aLocal, which never moves for them).
layout (location = 3) in vec4 aHashPos;   // xyz frozen position, w how crowded the stars are there (1 = average)
// Far-galaxy batch only (see loadPerObject below): which galaxy this point
// belongs to, and its index inside that galaxy.
layout (location = 4) in uint aFarVid;
layout (location = 5) in uint aFarGal;
// A real star object drawn as one more star of the cloud it sits in (uExplicit):
// x = temperature, y = which brightness of star it is (vMag), z = fade toward
// its own sphere taking over, w = the root of its luminosity in Suns.
layout (location = 6) in vec4 aExplicit;
// The two dust anchors of a cloud whose stars have moved (uDustLive), each a
// measurement at a set frame. xyz = which way the star's neighbours have been
// drawn out since the freeze, times how much (less 1), as out / round / up
// at the star. w = its crowding then, packed as aHashPos.w is, plus 512 x
// how scattered its neighbours are (0..63).
layout (location = 7) in vec4 aDustA;
layout (location = 9) in vec3  aSpacing;  // x: how far apart the stars are around this one (the radius that holds one), 0 = not measured, as the dust takes it; y: how crowded its place is against a wide patch round it (a logarithm: above 0 in an arm, below in a gap); z: the spacing as the glow takes it, measured over the whole cloud
uniform vec2  uHazeNear;           // x: how far the cloud's centre is from the camera; y: how much of its light a widened lobe nearer than that gets back (0 = none)
uniform float uHazeArms;           // how far the glow's light is moved out of the gaps and into the arms (0 = not at all)
layout (location = 8) in vec4 aDustB;
uniform float uDustLive;
uniform vec2  uDustShare;         // x: a dust puff is at least this many gaps between dust-carrying stars wide (0 = its set size), y: the most it may grow
uniform vec4  uDustMix;           // x = the second anchor's share, z = how wide a scattered patch is spread
uniform int uExplicit;

// Camera-relative placement of this cloud. The CPU computes ONLY these (in
// double, once per cloud per frame) and the GPU applies them per vertex — the
// old path did the same maths per PARTICLE on the CPU and re-uploaded the whole
// buffer every frame, which is what capped particle counts.
// Starfield chunks: positions arrive as int16 normalised to [-1,1] within a
// chunk, so the real cloud-local position is centre + aPos*extent. Extent 0
// means an ordinary float cloud and aPos is used as-is.
uniform vec3  uChunkCenter;
uniform float uChunkExtent;
uniform float uChunkScreenPx;  // chunk's projected radius in pixels (0 = inactive)

uniform vec3 uCloudOrigin;   // cloud centre + camera translate (already differenced in double)
uniform mat3 uCloudRot;      // cloud rotation

uniform mat4 uProj;
uniform mat4 uWorld;
uniform vec3 uCamera;
uniform mat3 uViewRot;
uniform vec3 uViewCentre;     // view-space centre computed in DOUBLE on the CPU
uniform int  uHasViewCentre;  // 1 = use it (deep zoom); 0 = float rotate here

// Black-hole front/back split, by REAL camera-relative position (the depth buffer
// cannot sort a galaxy across ~1 AU..1e10 AU). Two-pass lensing uses this: pass 1
// holds the front particles back (draw the back field, then lens it); pass 2 draws
// only the front particles on top, covering the lens.
// Apex-cube photometry (the lens's off-camera vantages). Lensing conserves
// SURFACE BRIGHTNESS, so a patch of cloud must read equally bright per
// steradian from the vantage and from the real camera. Rule: size every
// sprite by the CAMERA's rule at the particle's camera distance, then scale
// by (camera distance / vantage distance). World-sized sprites (gas, dust)
// reduce to their own formula; fixed-pixel sprites (star cores, haze) grow
// for matter near the vantage — without this the inner region read as sparse
// dots over darkness (the fake "gap" above the shadow).
// Cosmetic single-image thin-lens bend of the FRONT particles (front pass only).

uniform int   uRealistic;    // 0 = nav look, 1 = Cinematic Performant (RT-like)
uniform int   uRenderMode;   // 0 = Point, 1 = Nebula
uniform float uRealStarLift;   // Real Stars: added to the log10 of a real star's light at the camera
uniform float uTemperature;  // Kelvin (whole-cloud base)
uniform int   uCloudPass;    // 0 = haze, 1 = core, 3 = dust (reddened extinction)
uniform float uCinePixelScale; // point-size scale so sprites keep apparent size under SSAA
uniform float uStarSize;       // artistic scale on resolved star cores (1 = legacy)
uniform float uUnresolvedStrength; // star-haze brightness (RT parity)
uniform float uUnresolvedSize;     // star-haze spread (RT parity)
uniform float uHazeLocal;          // a glow lobe is at least this many star spacings across (0 = off)
uniform vec2  uHazeFine;           // x: the widest a glow lobe may be, in world units (0 = no limit); y: the most it may shrink
uniform float uHold;             // a cloud small in the view: its light sprites are this share of their size, so it looks as it does close (0 or 1 = as they are)
uniform vec2  uSoftAA;            // the dust picture of a moving camera: x = the least width of a puff, in its pixels (0 = any); y = the least width of a lane's edge
uniform float uCoreFloor;          // the glow pass in a picture drawn smaller than usual: the star point's one-pixel floor, in this picture's pixels (0 = 1)
uniform vec2  uSoftGain;           // for a cloud whose glow and gas are drawn from part of its particles: light per glow lobe, per gas sprite
uniform float uViewportH;          // framebuffer height (px) → perspective dust sizing
// Render height the sprite sizes below are calibrated at. Sizes and their
// clamps are multiplied by uViewportH/uSpriteRefH so a sprite keeps the same
// FRACTION of the frame at any resolution. 0 = absolute pixels (old behaviour).
uniform float uSpriteRefH;
uniform float uResolvedCut;        // only stars brighter than this draw as sharp cores
uniform float uDepthG;            // distance falloff exponent for this cloud's light (0 = off)
uniform vec4  uWeaveAxis;         // xyz spin axis, w = c/a, captured with the frozen identities
uniform int   uFrontSel;          // 0 every star, 1 only those behind the dust, 2 only those in front
uniform float uFrontAmt;
uniform int   uGasSel;            // 2 = draw only the gas seeded along arm edges (after the dust)
uniform float uKnots;            // Star Knots: groups of bright young stars on crowded edges
uniform int   uDustCopy;         // Join Lanes: which fainter copy of the dust sprite, stepped along the lane (0 = the sprite itself)
uniform float uLaneJoin;
uniform float uDustTear;         // Torn Edges look
uniform float uDustFlat;         // Flat Dust look
uniform float uPointSharp;       // Sharp Points look
uniform float uDustStruct;       // 1 = a cloud with arms or lumps; less where its stars lie evenly
uniform int   uBulgeSel;         // 1 = the glow pass draws only the bulge's share that shines over the dust
uniform sampler2D uDustMap;      // this cloud's dust on screen, as density (renderCloud, step 0)
uniform int       uDustMapOn;
uniform vec2      uDustMapScale; // the part of the texture the map fills
uniform float     uDustHide;
// The glow pyramid (renderCloud): a lobe is drawn in the copy of the light
// picture where it is a few pixels wide. x = that width (0 = off), y = how
// many copies there are.
uniform vec2      uPyr;
uniform vec4      uPyrBase;      // xy: the light picture's size, zw: the whole texture's
uniform vec4      uPyrRect[16];  // where copy k sits in the texture: [2k] lobes behind what is drawn there, [2k+1] lobes in front of it
uniform sampler2D uPyrDepth;     // what is drawn in front, at the light picture's size
uniform vec2  uHazeGap;          // x: how far apart this cloud's stars are (0 = none), y: strength
uniform float uGlowJoin;         // Join Glow: the same copies, for the glow pass
uniform int   uGrainCopy;        // Star Grain: which extra copy of the star points this draw is (0 = the stars)
uniform float uLaneThin;         // Thin Lanes: dust as narrow sharp threads (flat clouds only)
uniform float uCoreGlow;         // Core Glow: brighter, warmer middle
uniform float uArmLight;          // Arm Light look
uniform float uArmBias;           // Follow Arms look
uniform float uDustWeave;         // Filaments look, 0 = each puff its own shape
uniform float uMinPt;            // smallest star point drawn, in pixels (0 = no floor)
uniform float uDepthOut;          // 0 among this cloud's stars, 1 just outside it, 2 far from it
uniform float uDepthRef;          // distance the falloff starts at (Renderer::CloudDepthRef)
uniform float uBlazeMax;           // most a near star may gain in brightness past its size cap (0 = no limit)
uniform float uGasStrength;        // glowing-gas emission near hot stars (0 = off)

// One unified dust system: a filamentary density field (FBM over galaxy-local
// position) rendered as reddened Beer-Lambert extinction. Thin dust warms the
// light (brown), thicker → deep red, thick → black. Same field, same sliders.
uniform float uDustStrength;   // overall dust amount
uniform float uDustDepth;      // optical depth of one full dust sprite (cloudFrag)
uniform float uDustReddening;  // warm→red tilt
uniform float uDustCoverage;   // how much of the field is dusty (fills the lanes)
uniform float uDustContrast;   // sharpens lanes / packs dust into dense cores
uniform float uDustClumpScale; // dust lane scale (× influence)
uniform float uDustInfluence;  // world-space dust scale (from cloud bounds)
uniform float uHashScale;      // frozen dust scale for the hash + lane (particle path)
uniform vec3  uDustAxis;       // cloud's minor principal axis (see measureDustShape)
uniform float uDustFlatten;    // 1 = isotropic (a sphere), lower = settled to the plane
uniform float uDustScaleH;     // dust layer scale height, world units; 0 = off
uniform float uDustAxisQ;      // measured c/a of the star distribution
uniform float uCloudRms;       // cloud RMS radius, local units (population gradient)
uniform float uPopColour;      // 0 = one population everywhere, 1 = full gradient
uniform float uDustSettle;     // scene dial: 0 = identity, 1 = full settling

// ── Far-galaxy batch ─────────────────────────────────────────────────────────
// A universe holds thousands of galaxies a pixel or two across. Drawn one by
// one, each cost a full set of uniform uploads and four draw calls for eight
// points. With uBatch on, all of them arrive in ONE buffer and every value that
// used to be a per-galaxy uniform is read from a table instead. The same points
// go through the same code below: the #defines after loadPerObject() point the
// per-object uniform names at these copies, so nothing else in this file (or
// in the includes) knows which path it is on.
uniform int   uBatch;
uniform float uPointDim;       // far-field flux correction (see cloudFrag.glsl)
uniform float uLfDelta0[4];    // PER OBJECT: (object centre - hole) . holeDir, in double on the CPU
struct FarGalaxy {
  vec4 c0;   // chunk centre (camera-relative), extent
  vec4 r0;   // rotation column 0, projected radius in pixels
  vec4 r1;   // rotation column 1, point dim
  vec4 r2;   // rotation column 2, temperature
  vec4 v0;   // view-space centre (deep zoom), dust influence
  vec4 d0;   // dust axis, dust flatten
  vec4 d1;   // dust scale height, axis ratio, cloud rms, hash scale
  vec4 l0;   // lens delta0 per hole
};
layout (std430, binding = 9) readonly buffer FarGalaxies { FarGalaxy gFar[]; };

vec3  bChunkCenter;  float bChunkExtent;  float bChunkScreenPx;
mat3  bCloudRot;     vec3  bViewCentre;   float bTemperature;
float bDustInfluence; float bHashScale;   vec3  bDustAxis;
float bDustFlatten;  float bDustScaleH;   float bDustAxisQ;
float bCloudRms;     float bPointDim;     float bLfDelta0[4];
int   bVertexId;

void loadPerObject() {
  if (uBatch != 0) {
    FarGalaxy g = gFar[aFarGal];
    bChunkCenter = g.c0.xyz;  bChunkExtent = g.c0.w;  bChunkScreenPx = g.r0.w;
    bCloudRot    = mat3(g.r0.xyz, g.r1.xyz, g.r2.xyz);
    bViewCentre  = g.v0.xyz;  bTemperature = g.r2.w;
    bDustInfluence = g.v0.w;  bHashScale   = g.d1.w;
    bDustAxis    = g.d0.xyz;  bDustFlatten = g.d0.w;
    bDustScaleH  = g.d1.x;    bDustAxisQ   = g.d1.y;  bCloudRms = g.d1.z;
    bPointDim    = g.r1.w;
    bLfDelta0[0] = g.l0.x; bLfDelta0[1] = g.l0.y; bLfDelta0[2] = g.l0.z; bLfDelta0[3] = g.l0.w;
    bVertexId    = int(aFarVid);
  } else {
    bChunkCenter = uChunkCenter;  bChunkExtent = uChunkExtent;  bChunkScreenPx = uChunkScreenPx;
    bCloudRot    = uCloudRot;
    bViewCentre  = uViewCentre;   bTemperature = uTemperature;
    bDustInfluence = uDustInfluence;  bHashScale = uHashScale;
    bDustAxis    = uDustAxis;     bDustFlatten = uDustFlatten;
    bDustScaleH  = uDustScaleH;   bDustAxisQ   = uDustAxisQ;  bCloudRms = uCloudRms;
    bPointDim    = uPointDim;
    bLfDelta0[0] = uLfDelta0[0]; bLfDelta0[1] = uLfDelta0[1];
    bLfDelta0[2] = uLfDelta0[2]; bLfDelta0[3] = uLfDelta0[3];
    bVertexId    = gl_VertexID;
  }
}
#define uChunkCenter   bChunkCenter
#define uChunkExtent   bChunkExtent
#define uChunkScreenPx bChunkScreenPx
#define uCloudRot      bCloudRot
#define uViewCentre    bViewCentre
#define uTemperature   bTemperature
#define uDustInfluence bDustInfluence
#define uHashScale     bHashScale
#define uDustAxis      bDustAxis
#define uDustFlatten   bDustFlatten
#define uDustScaleH    bDustScaleH
#define uDustAxisQ     bDustAxisQ
#define uCloudRms      bCloudRms
#define LF_DELTA0(h)   bLfDelta0[h]

flat out float vBaseT;    // the cloud's own temperature: one per galaxy in a batch, which a uniform cannot be
flat out float vPointDim;  // per-object far-field dim, forwarded to the fragment shader
out vec3  vColor;   // per-particle blackbody colour (stars)
out float vMag;     // per-particle magnitude (0..1, log-ish)
out float vDust;    // dust density at this particle (0 = not dusty)
out float vSeed;    // per-dust-cloud seed → unique billowing FBM shape in the frag
// Filaments: where this dust sprite sits in the cloud's shared dust pattern,
// and how the sprite's two screen axes run through it (see pass 3 below).
flat out float vGasW;       // how much of its light a gas sprite keeps (see the gas pass)
flat out float vDustThin;   // Thin Lanes, already weighted by how flat the cloud is
flat out float vDustEdge;   // on an arm's inner edge: the pattern carves less, so the lane stays whole
flat out vec3  vDustStr;    // a puff drawn out the way its stars were: xy its long axis in the sprite, z how many times longer than wide
flat out vec3 vDustO;
flat out vec3 vDustU;
flat out vec3 vDustV;
out float vHot;     // 1 = hot blue star (seeds glowing gas)
out float vRim;     // world-lit rim factor forwarded to the density map
out float vSlabW;   // depth-slab cross-fade weight (1 = full; <1 near a slab edge)
out float vUnresGain; // haze gain carrying an unresolved star's core flux (1 = none)
out float vDistGain;  // flux the size cap could not fit into area (1 = none)

// Lens frame handed to the fragment shader so it can run the map's EXPLICIT
// direction (image angle -> source angle) once per pixel. All flat: a point
// sprite is one vertex, so interpolating them would be pure cost.
// Motion streak (star cores only): the camera's travel over the shutter time,
// in view space. A star is drawn as the line it crossed in that time.
uniform vec3  uStreakView;   // AU; zero = off
uniform float uStreakMaxPx;  // longest sprite the driver will draw, buffer pixels
flat out vec4  vStreak;      // xy = direction on screen (y up), z = half length, w = core radius; buffer pixels. z = 0: a plain sprite
flat out float vStreakSize;  // the drawn sprite's side, buffer pixels
flat out vec4  vPyrClip;     // glow pyramid: the part of the texture this lobe's copy of the picture fills (z = 0: none)
flat out float vPyrSc;       // ... and how many pixels of the light picture one of that copy's stands for
flat out float vLfSrcRad;  // the source's UNLENSED half-size, screen space; 0 = not lensed
flat out vec2  vLfSrcS;    // where the source would be WITHOUT the lens, screen space
flat out vec2  vLfCenterS; // where this sprite is actually drawn, screen space
flat out float vLfHalfS;   // the drawn sprite's half-size, screen space
flat out vec3  vLfHoleN;   // owner hole's unit direction, view space
flat out vec3  vLfGeom;    // (delta, Dl, rs) of the hole that owns this image
flat out vec2  vLfSinRange;   // sin of the angles from the hole between which this image can lie (fragments outside are dropped unworked)
uniform int    uLfCull;
uniform int    uViewCull;   // 1 = a star out of view is dropped before any of its work
flat out float vLfBetaS;   // signed source angle at the sprite centre (+ direct, - secondary)

// Volumetric dust (opt-in per cloud): the dust FIELD moved to dust_common.glsl
// so the sprite path, the per-star transmission below and the screen march
// (dustVolFrag.glsl) read the SAME lanes. Aliases keep the star-identity
// hashes bit-identical to the pre-include code.

#include "dust_common.glsl"
#include "lens_forward.glsl"

float hash11(float p) { return dcHash11(p); }
float hash13(vec3 p)  { return dcHash13(p); }

vec3 blackbody(float T) {
  T = clamp(T, 1000.0, 40000.0);
  float t = T / 100.0;
  float r, g, b;
  if (T <= 6600.0) r = 1.0;
  else r = clamp(1.2929362 * pow(t - 60.0, -0.1332047592), 0.0, 1.0);
  if (T <= 6600.0) g = clamp(0.39008157876 * log(t) - 0.63184144378, 0.0, 1.0);
  else g = clamp(1.1298908609 * pow(t - 60.0, -0.0755148492), 0.0, 1.0);
  if (T >= 6600.0) b = 1.0;
  else if (T <= 1900.0) b = 0.0;
  else b = clamp(0.54320678911 * log(t - 10.0) - 1.19625408914, 0.0, 1.0);
  return vec3(r, g, b);
}

// Where a sprite sits in the cloud's one shared pattern, and how its two
// screen axes run through it (see the Filaments note in the dust pass).
float gPyrThin = 0.0;
void weaveBasis(vec3 idPos, float idScale, bool frozen, float ps) {
    vec3  hF   = idPos / idScale;
    vec3  ax   = frozen ? uWeaveAxis.xyz : uDustAxis;
    vec3  hr   = hF - dot(hF, ax) * ax;
    float rl   = length(hr);
    // The pattern is wound only outside the middle of the cloud. Wound all
    // the way in, it closes into rings round the core.
    float rc   = max(1.0, 0.3 * uCloudRms / idScale);
    float rho  = max(rl, rc);
    float flat_ = 1.0 - (frozen ? uWeaveAxis.w : uDustAxisQ);
    float wind = 3.0 * flat_;
    float psi  = wind * log(rho);
    // the sprite's half-size in pattern units, and its screen axes in the cloud's frame
    float Rw   = 0.5 * (gl_PointSize / ps) * gl_Position.w / (uProj[1][1] * uViewportH * 0.5) / idScale;
    mat3  toLocal = transpose(uCloudRot);
    vec3  U    = toLocal * vec3(uViewRot[0][0], uViewRot[1][0], uViewRot[2][0]) * Rw;
    vec3  V    = toLocal * vec3(uViewRot[0][1], uViewRot[1][1], uViewRot[2][1]) * (-Rw);   // the sprite's own y runs down
    if (rl > rc) {
      vec3 shear = cross(ax, hF) * (wind / rho);
      vec3 rh    = hr / rho;
      U += shear * dot(rh, U);
      V += shear * dot(rh, V);
    }
    float cs = cos(psi), sn = sin(psi), sq = 2.0 * flat_;
    vec3 o = hF * cs + cross(ax, hF) * sn + ax * dot(ax, hF) * (1.0 - cs);
    vec3 u = U  * cs + cross(ax, U)  * sn + ax * dot(ax, U)  * (1.0 - cs);
    vec3 w = V  * cs + cross(ax, V)  * sn + ax * dot(ax, V)  * (1.0 - cs);
    vDustO = (o + ax * dot(ax, o) * sq) * 0.8;
    vDustU = (u + ax * dot(ax, u) * sq) * 0.8;
    vDustV = (w + ax * dot(ax, w) * sq) * 0.8;
}

// ── Bent images drawn as arcs ───────────────────────────────────────────────
// A bent image is an arc: thin across, long round the hole. Drawn as a point
// it is the SQUARE that holds the arc, and most pixels of that square are
// thrown away one by one in the fragment shader, which costs nearly as much
// as drawing them. So a soft pass with a lens up is drawn in two steps:
//   uArcStage 1: the points as always, but a long bent image is not drawn.
//                Everything this shader worked out for it is written to a list.
//   uArcStage 2: one strip of triangles per entry of the list, following the
//                arc. Each vertex reads the entry back and finds its own place.
// The fragment shader is the same and is given the same values, so a pixel
// that is drawn shows what it showed before; only pixels that would have been
// thrown away are no longer asked.
uniform ivec2 uTurn;         // soft layers in turns: (how many turns, which one this draw is); x <= 1 = every sprite
uniform int  uArcStage;
uniform int  uArcCap;        // entries the list can hold
uniform float uArcMinPx;     // pixels a strip must leave out to be worth its cost
uniform vec2 uArcVp;         // the viewport being drawn into, pixels
layout (std430, binding = 10) buffer ArcList {
  uint  arcVerts; uint arcCount; uint arcFirst; uint arcBase;   // the draw command of step 2: the count is filled in here
  float arcData[];
};
noperspective out vec2 vPt;  // step 2: where in the sprite's square this vertex is
out float gl_ClipDistance[8];
vec4  gArcPos;
float gArcSize;
//@ARC_IO

// The piece of the ray (from the hole, along d) that the source's shape covers:
// (t1, t2), t2 < t1 = missed. The shape is what the fragment shader keeps of the
// source: two circles of radius r, half_ either way along ax from the source's
// middle (toS, from the hole), and the box between them. A plain disc has half_ 0.
vec2 arcChord(vec2 d, vec2 toS, vec2 ax, float half_, float r) {
  float lo = 1e30, hi = -1e30;
  for (int i = 0; i < 2; ++i) {
    vec2  C = toS + ax * (i == 0 ? half_ : -half_);
    float b = dot(C, d);
    float q = r * r - (dot(C, C) - b * b);
    if (q >= 0.0) { float sq = sqrt(q); lo = min(lo, b - sq); hi = max(hi, b + sq); }
  }
  if (half_ > 0.0) {
    vec2  px_ = vec2(-ax.y, ax.x);
    vec2  o   = vec2(dot(-toS, ax), dot(-toS, px_));
    vec2  dd  = vec2(dot(d, ax), dot(d, px_));
    dd += vec2(dd.x >= 0.0 ? 1e-9 : -1e-9, dd.y >= 0.0 ? 1e-9 : -1e-9);
    vec2  tA  = (vec2(-half_, -r) - o) / dd, tB = (vec2(half_, r) - o) / dd;
    float tn  = max(min(tA.x, tB.x), min(tA.y, tB.y)), tf = min(max(tA.x, tB.x), max(tA.y, tB.y));
    if (tf >= tn) { lo = min(lo, tn); hi = max(hi, tf); }
  }
  if (hi < 0.0) return vec2(1.0, -1.0);
  return vec2(max(lo, 0.0), hi);
}

const int ARC_RAYS = 16;     // the strip has 2 * (ARC_RAYS + 1) vertices (renderedObject.cpp draws that many)

// A bent image's place round the hole, on screen: the hole (Sh), the sprite's
// middle (Sc), the source's shape, and the two lines from the hole the image
// lies between (lo, hi: angles from the line to the sprite's middle).
//   - The bending is along the line from the hole, and a line through the hole
//     on the sky is a straight line through the hole on screen. So the image
//     lies between the two lines from the hole that touch the source.
//   - The source's shape is what the fragment shader keeps of it: a disc, or a
//     disc squeezed one way (a glow lobe thin across a flat cloud, a dust puff
//     drawn out into a rod), held as two circles and the box between them.
struct ArcFrame { vec2 Sh, Sc, u, toS, ax; float lc, px, r, half_, lo, hi; bool ring, direct; };
bool arcFrame(float sz, out ArcFrame f) {
  float R  = vLfSrcRad, hs = vLfHalfS, fy = uProj[1][1];
  vec3  n  = vLfHoleN;
  if (!(R > 0.0 && hs > 0.0 && n.z < -0.05)) return false;
  f.Sh = n.xy / -n.z * fy;
  f.Sc = vLfCenterS;
  vec2  toC = f.Sc - f.Sh;
  f.lc = length(toC);
  if (!(f.lc > 0.02 * hs)) return false;
  f.toS = vLfSrcS - f.Sh;
  float ls = length(f.toS);
  f.direct = vLfBetaS >= 0.0;
  f.u  = toC / f.lc;
  f.px = 2.0 * hs / sz;                        // one pixel, in screen units
  f.r = R; f.half_ = 0.0; f.ax = vec2(1.0, 0.0);
  if (vDustStr.z > 1.0 && (uCloudPass == 0 || uCloudPass == 3)) {
    vec2 e  = vec2(vDustStr.x, -vDustStr.y);   // the sprite's own y runs down
    f.ax    = (uCloudPass == 0) ? vec2(-e.y, e.x) : e;   // a glow lobe is thin along e, a dust rod long along it
    f.r     = R / vDustStr.z;
    f.half_ = R - f.r;
  }
  f.r = f.r * 1.02 + 0.5 * f.px;
  f.lo = 0.0; f.hi = 0.0; f.ring = false;
  // the hole inside the source: the image runs all the way round
  vec2  nearest = f.toS + f.ax * clamp(dot(-f.toS, f.ax), -f.half_, f.half_);
  if (length(nearest) <= f.r * 1.03 || !(ls > 1e-7)) f.ring = true;
  else {
    vec2 us = f.toS / ls;
    f.lo = 1e9; f.hi = -1e9;
    for (int i = 0; i < 2; ++i) {
      vec2  C   = f.toS + f.ax * (i == 0 ? f.half_ : -f.half_);
      float phi = atan(us.x * C.y - us.y * C.x, dot(us, C));
      float d   = asin(min(f.r / length(C), 1.0));
      f.lo = min(f.lo, phi - d); f.hi = max(f.hi, phi + d);
    }
    float m = 1.5 * f.px / f.lc + 0.01;
    f.lo -= m; f.hi += m;
    // and no further round than the square reaches
    if (f.lc > 1.45 * hs) { float sq = asin(1.45 * hs / f.lc) + m; f.lo = max(f.lo, -sq); f.hi = min(f.hi, sq); }
    if (f.hi - f.lo >= 6.2) f.ring = true;
    else if (!(f.hi > f.lo)) return false;
  }
  if (f.ring) { f.lo = -3.14159265; f.hi = 3.14159265; }
  // a point at a set angle from the hole must still be in front of the camera
  vec2 sr = vLfSinRange;
  bool coneIn = sr.x > 0.0, coneOut = sr.y < 0.985;
  if ((coneIn || coneOut) && acos(clamp(-n.z, -1.0, 1.0)) + (coneOut ? min(asin(clamp(sr.y, 0.0, 1.0)) * 1.003, 1.5) : asin(clamp(sr.x, 0.0, 1.0))) > 1.5) return false;
  return true;
}

// How many pixels of the sprite's square a strip would leave out: the square,
// less the part of it between the two lines and the two angles from the hole.
// A strip costs a set amount whatever it saves, so only a sprite that leaves
// out enough is drawn as one.
float arcSaves(float sz, ArcFrame f) {
  float hs = vLfHalfS, fy = uProj[1][1];
  vec3  n  = vLfHoleN;
  vec2  sr = vLfSinRange;
  float dIn = max(f.lc - 1.42 * hs, 0.0), dOut = f.lc + 1.42 * hs;
  if (sr.x > 0.0 || sr.y < 0.985) {
    vec3  dP = normalize(vec3(f.Sc / fy, -1.0));
    vec3  tv = dP - n * dot(dP, n);
    vec3  T  = tv / max(length(tv), 1e-12);
    if (sr.x > 0.0)   { float th = asin(clamp(sr.x, 0.0, 1.0)); vec3 dd = n * cos(th) + T * sin(th); dIn  = max(dIn,  length((dd.xy / -dd.z) * fy - f.Sh)); }
    if (sr.y < 0.985) { float th = asin(clamp(sr.y, 0.0, 1.0)); vec3 dd = n * cos(th) + T * sin(th); dOut = min(dOut, length((dd.xy / -dd.z) * fy - f.Sh)); }
  }
  float area = 0.5 * (f.hi - f.lo) * max(dOut * dOut - dIn * dIn, 0.0);
  return sz * sz * (1.0 - min(area / (4.0 * hs * hs), 1.0));
}

// Where vertex (ray k, inner or outer edge) of the strip sits, in units of the
// sprite's half-size from its middle, y up. false = no outline could be made:
// the whole square is drawn.
//   - The rays are spread between the two lines from the hole (arcFrame).
//   - Along a ray the source is a chord, and the image is the piece of the ray
//     the map takes onto that chord: found with the map itself, between the
//     two angles from the hole the whole image lies in (vLfSinRange).
//   - Every vertex takes the widest of its own ray and the two beside it, and
//     an outer vertex is pushed out by the sag of a straight edge, so the
//     straight pieces between rays still hold the curve.
// What reaches past the sprite's square is cut off by the clip planes set in
// arcVertex, so the outline never has to follow the square.
bool arcCorner(int k, bool outer, float sz, out vec2 P) {
  ArcFrame f;
  if (!arcFrame(sz, f)) return false;
  float R  = vLfSrcRad, hs = vLfHalfS, fy = uProj[1][1];
  vec2  sr = vLfSinRange;
  vec3  n  = vLfHoleN;
  float da     = (f.hi - f.lo) / float(ARC_RAYS);
  float chordF = 1.004 / cos(0.5 * da);
  bool  coneIn = sr.x > 0.0, coneOut = sr.y < 0.985;
  float tA = asin(clamp(sr.x, 0.0, 1.0)), tB = asin(clamp(sr.y, 0.0, 1.0));
  // this ray and the two beside it: on screen, and as directions on the sky round the hole
  vec2 Dq[3]; vec3 Tq[3];
  for (int j = 0; j < 3; ++j) {
    int q = k + j - 1;
    if (f.ring) q = (q + ARC_RAYS) % ARC_RAYS; else q = clamp(q, 0, ARC_RAYS);
    float a  = f.lo + da * float(q);
    float ca = cos(a), sa = sin(a);
    Dq[j] = vec2(f.u.x * ca - f.u.y * sa, f.u.x * sa + f.u.y * ca);
    vec3  dP = normalize(vec3((f.Sh + Dq[j] * f.lc) / fy, -1.0));
    vec3  tv = dP - n * dot(dP, n);
    Tq[j] = tv / max(length(tv), 1e-12);
  }
  float ak = f.lo + da * float(k);
  float dist;
  if (coneIn && coneOut) {
    // the source's chord, over the three rays and over the places a chord is
    // longest between rays: toward the middle of the source and of its circles
    float t1 = 1e30, t2 = -1e30;
    for (int j = 0; j < 3; ++j) {
      vec2 ch = arcChord(f.direct ? Dq[j] : -Dq[j], f.toS, f.ax, f.half_, f.r);
      if (ch.y >= ch.x) { t1 = min(t1, ch.x); t2 = max(t2, ch.y); }
    }
    for (int j = 0; j < 3; ++j) {
      vec2  C  = f.toS + f.ax * (j == 0 ? 0.0 : (j == 1 ? f.half_ : -f.half_));
      vec2  dS = C / max(length(C), 1e-12);
      vec2  dI = f.direct ? dS : -dS;
      float dA = abs(atan(f.u.x * dI.y - f.u.y * dI.x, dot(f.u, dI)) - ak);
      dA = min(dA, 6.2831853 - dA);
      if (dA <= da) {
        vec2 ch = arcChord(dS, f.toS, f.ax, f.half_, f.r);
        if (ch.y >= ch.x) { t1 = min(t1, ch.x); t2 = max(t2, ch.y); }
      }
      if (f.half_ <= 0.0) break;
    }
    vec2  dS = f.direct ? Dq[1] : -Dq[1];
    if (t2 < t1) { t1 = dot(f.toS, dS); t2 = t1; }
    float mg = 0.06 * (t2 - t1) + 0.02 * R + f.px;
    // a direct image keeps the source's order along the ray, a second image turns it round
    float tt = (outer == f.direct) ? (t2 + mg) : max(t1 - mg, 0.0);
    vec3  d1 = normalize(vec3((f.Sh + dS * tt) / fy, -1.0));
    float bb = asin(min(length(d1 - n * dot(d1, n)), 1.0));
    float want = f.direct ? bb : -bb;
    float a = tA, b = tB;
    for (int i = 0; i < 9; ++i) { float m = 0.5 * (a + b); if (lfBeta(m, vLfGeom.x, vLfGeom.y, vLfGeom.z) > want) b = m; else a = m; }
    float th = outer ? min(b * 1.003, 1.5) : a * 0.997;
    float ct = cos(th), st = sin(th);
    dist = outer ? 0.0 : 1e30;
    for (int j = 0; j < 3; ++j) {
      vec3  dd = n * ct + Tq[j] * st;
      float sd = length((dd.xy / -dd.z) * fy - f.Sh);
      dist = outer ? max(dist, sd) : min(dist, sd);
    }
  } else {
    // one of the two angles is not known: that side is left to the square
    float dIn = max(f.lc - 1.45 * hs, 0.0), dOut = f.lc + 1.45 * hs;
    if (coneIn) {
      float th = tA * 0.997, ct = cos(th), st = sin(th);
      float sdm = 1e30;
      for (int j = 0; j < 3; ++j) { vec3 dd = n * ct + Tq[j] * st; sdm = min(sdm, length((dd.xy / -dd.z) * fy - f.Sh)); }
      dIn = max(dIn, sdm);
    }
    if (coneOut) {
      float th = min(tB * 1.003, 1.5), ct = cos(th), st = sin(th);
      float sdm = 0.0;
      for (int j = 0; j < 3; ++j) { vec3 dd = n * ct + Tq[j] * st; sdm = max(sdm, length((dd.xy / -dd.z) * fy - f.Sh)); }
      dOut = min(dOut, sdm);
    }
    dOut = max(dOut, dIn);
    dist = outer ? dOut : dIn;
  }
  if (outer) dist *= chordF;
  P = (f.Sh + Dq[1] * dist - f.Sc) / hs;
  return true;
}

void arcVertex() {
  gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
  gl_PointSize = 0.0;
  vPt = vec2(0.0);
  for (int i = 0; i < 8; ++i) gl_ClipDistance[i] = 1.0;
  if (gl_InstanceID >= uArcCap) return;
  arcLoad(gl_InstanceID);
  vec4  c  = gArcPos;
  float sz = gArcSize;
  vec2  P;
  if (!arcCorner(gl_VertexID >> 1, (gl_VertexID & 1) == 1, sz, P)) {
    int q = min(gl_VertexID, 3);
    P = vec2((q & 1) == 0 ? -1.0 : 1.0, (q & 2) == 0 ? -1.0 : 1.0);
  }
  gl_Position = vec4(c.xy + P * (vec2(sz) / uArcVp) * c.w, c.z, c.w);
  vPt = vec2(0.5 + 0.5 * P.x, 0.5 - 0.5 * P.y);
  // cut to the sprite's own square, and to its copy of the picture in the glow pyramid
  gl_ClipDistance[0] = 1.0 + P.x; gl_ClipDistance[1] = 1.0 - P.x;
  gl_ClipDistance[2] = 1.0 + P.y; gl_ClipDistance[3] = 1.0 - P.y;
  if (vPyrClip.z > 0.0) {
    vec2 hv = 0.5 * uArcVp;
    gl_ClipDistance[4] = gl_Position.x * hv.x + gl_Position.w * (hv.x - vPyrClip.x);
    gl_ClipDistance[5] = gl_Position.w * (vPyrClip.z - hv.x) - gl_Position.x * hv.x;
    gl_ClipDistance[6] = gl_Position.y * hv.y + gl_Position.w * (hv.y - vPyrClip.y);
    gl_ClipDistance[7] = gl_Position.w * (vPyrClip.w - hv.y) - gl_Position.y * hv.y;
  }
}

void main() {
  if (uArcStage == 2) { arcVertex(); return; }
  vPt = vec2(0.0);
  for (int i = 0; i < 8; ++i) gl_ClipDistance[i] = 1.0;
  // Soft layers in turns (renderedObject.cpp): this draw is one turn's share of the sprites.
  if (uTurn.x > 1 && (gl_VertexID % uTurn.x) != uTurn.y) { gl_Position = vec4(2.0, 2.0, 2.0, 1.0); gl_PointSize = 0.0; return; }
  vStreak = vec4(0.0); vStreakSize = 0.0; vPyrClip = vec4(0.0); vPyrSc = 1.0;
  loadPerObject();
  vPointDim = bPointDim;
  vLfSrcRad = 0.0; vLfSrcS = vec2(0.0); vLfCenterS = vec2(0.0); vLfHalfS = 0.0;
  vLfHoleN  = vec3(0.0, 0.0, -1.0); vLfGeom = vec3(0.0); vLfBetaS = 0.0; vLfSinRange = vec2(0.0, 1e30);
  // Camera-relative position (double-precise from the CPU) — no huge-number cancel.
  // Starfield chunks arrive ALREADY camera-relative (the big subtraction was
  // done in double on the CPU), so they must not be offset again.
  vec3 aLocal, center;
  if (uChunkExtent > 0.0) {
    // uCloudRot places the chunk's stars like the ordinary path places a
    // cloud's particles; the hashes below stay on the UNROTATED aLocal so a
    // star keeps its colour, magnitude and dust when the cloud is rotated.
    // uChunkCenter itself is rotated about the cloud origin on the CPU.
    aLocal = aPos * uChunkExtent;
    center = uChunkCenter;
  } else {
    aLocal = aPos;
    center = uCloudOrigin;
  }
  // Precision split: project the cloud/chunk CENTRE (camera-relative, up to
  // ~1e12 AU for a far galaxy) and the small per-star offset SEPARATELY, then
  // sum in CLIP space. Combining them in world space (`centre + offset`) added a
  // star's offset onto a huge centre in float32, quantising the stars to a coarse
  // grid — which is why a distant galaxy could not be zoomed into while standing
  // still. Each operand here stays well-scaled, so the stars stay precise at any
  // magnification, no camera movement. Mathematically identical when the centre
  // is small (near clouds), so the normal look is unchanged.
  // Star Grain: a copy of a star sits a short way from it, a different way
  // for each copy, and less far along the cloud's axis the flatter it is, so
  // a disc's grain stays in the disc. The copies ride with their star.
  vec3 grainD = vec3(0.0);
  if (uGrainCopy > 0 && uChunkExtent <= 0.0) {
    float gs = float(bVertexId) * 1.37 + float(uGrainCopy) * 71.3;
    vec3  gv = vec3(hash11(gs + 0.1), hash11(gs + 5.3), hash11(gs + 9.7)) * 2.0 - 1.0;
    gv      -= uDustAxis * dot(gv, uDustAxis) * 0.8 * (1.0 - uDustAxisQ);
    grainD   = gv * uHashScale * 0.9;
  }
  // Flat Dust: the dust of a flat cloud is a far thinner layer than its
  // stars, so a dust sprite is drawn most of the way down toward the plane
  // from the star that carries it.
  if (uCloudPass == 3 && uDustCopy == 0 && uChunkExtent <= 0.0 && uDustFlat > 0.0)
    grainD -= uDustAxis * dot(aLocal, uDustAxis) * 0.6 * uDustFlat * (1.0 - uDustAxisQ);
  // Join Lanes: a copy of a dust sprite sits a step along the way the cloud
  // turns, ahead of its star or behind it. Only in a flat cloud: a round one
  // has no lanes to join, and its copies are not drawn (see the dust pass).
  if (uDustCopy > 0 && (uCloudPass == 3 || uCloudPass == 0) && uChunkExtent <= 0.0) {
    vec3  jr = aLocal - uDustAxis * dot(aLocal, uDustAxis);
    float jl = length(jr);
    if (jl > 0.0) {
      // copies 1 and 2 are one step ahead and behind, 3 and 4 two steps, ...
      float js = (((uDustCopy & 1) == 1) ? 1.0 : -1.0) * float((uDustCopy + 1) / 2);
      // A puff of glow has three links: near, middle and far, each somewhere
      // within its own third of the stretch and on a side of its own. Every
      // star's land somewhere different, so between them they fill it evenly,
      // for half the drawing that six fixed steps took.
      if (uCloudPass == 0) {
        float side = (hash11(float(bVertexId) * 5.9 + 0.7) < 0.5) ? 1.0 : -1.0;
        js = side * ((uDustCopy == 2) ? -1.0 : 1.0)
           * (0.5 + 1.5 * (float(uDustCopy - 1) + hash11(float(bVertexId) * 3.1 + float(uDustCopy) * 7.9)));
      }
      grainD = cross(uDustAxis, jr) / jl * js * uHashScale * (0.85 + 0.3 * hash11(float(bVertexId) * 2.9 + 3.3));
      // and a copy of glow is nudged in or out a little, so a row of them is a band and not a line
      // A dust link also sinks most of the way to the cloud's plane. From
      // above that moves nothing; seen along the disc the links gather into
      // one thin lane down the middle instead of thickening every patch.
      // In the middle, links laid along the turning run in circles and ring
      // the core, so there each one goes off in a direction of its own.
      if (uCloudPass == 3) {
        float ja = 6.2832 * hash11(float(bVertexId) * 0.77 + float(uDustCopy) * 4.1);
        vec3  jo = (cross(uDustAxis, jr) * cos(ja) + jr * sin(ja)) / jl * abs(js) * uHashScale;
        grainD   = mix(jo, grainD, smoothstep(0.12, 0.32, jl / max(uCloudRms, 1e-20)));
      }
      if (uCloudPass == 3) grainD -= uDustAxis * dot(aLocal, uDustAxis) * 0.5;
      if (uCloudPass == 0) grainD += jr / jl * uHashScale * 0.9 * (hash11(float(bVertexId) * 1.7 + float(uDustCopy) * 13.1) - 0.5);
    }
  }
  vec3 offset     = uCloudRot * (aLocal + grainD);
  // Deep zoom: use the CPU's double-computed view-space centre (uViewCentre)
  // instead of the float `uViewRot * center`, which loses ~10 AU to cancellation
  // on a ~1e8..1e12 AU centre and jitters as the view interpolates. Normal FOV
  // takes the else branch, bit-for-bit the old path.
  vec3 viewCentre = (uHasViewCentre != 0) ? uViewCentre : (uViewRot * center);
  vec3 viewOffset = uViewRot * offset;
  vec4 centreClip = uProj * vec4(viewCentre, 1.0);
  vec4 offsetClip = uProj * vec4(viewOffset, 0.0);
  gl_Position     = centreClip + offsetClip;

  // ── Gravitational lensing ────────────────────────────────────────────────
  // Every source — star, haze lobe, dust puff, in front of the hole or behind
  // it — is displaced by the SAME map, computed from its own position. There is
  // no front/back pass, no plane, no split: a source in front of the hole gets a
  // deflection of exactly zero and therefore covers the shadow, one level with
  // the hole gets half the bend, one behind gets all of it, continuously.
  // Only the DIRECT image is drawn.
  float lfSrcRad = 0.0;      // the sprite's UNLENSED angular radius (0 = not lensed)
  // A star behind the camera, or further off screen than the largest sprite
  // reaches (a whole view height, the widest bulge lobe), draws nothing, and
  // none of the work below is done for it. Not with a lens: it moves images.
  if (uViewCull != 0 && uLfCount <= 0 &&
      (gl_Position.w <= 0.0 || any(greaterThan(abs(gl_Position.xy), vec2(2.0 * gl_Position.w))))) {
    gl_Position  = vec4(2.0, 2.0, 2.0, 1.0);
    gl_PointSize = 0.0;
    return;
  }
  {
    vec4 lensed = gl_Position;
    if (!lfPlace(lensed, offset, uProj[0][0], uProj[1][1])) {
      gl_Position  = vec4(2.0, 2.0, 2.0, 1.0);   // no image here → discarded
      gl_PointSize = 0.0;
      return;
    }
    gl_Position = lensed;
  }

  vSlabW = 1.0;

  vRim = aRim;
  float id = float(bVertexId);
  // Star attributes hashed on a galaxy-local POSITION (not the vertex index): the
  // chunk path uses aLocal, so a star keeps its colour across LOD rungs; the
  // particle path uses the FROZEN aHashPos with the frozen scale, so a star keeps
  // its colour while it MOVES. hash13 is a hash, not noise — hashing the live
  // position re-rolled every moving star each physics step (the flicker).
  // For a cloud that has not moved the two are identical, so the still image is
  // unchanged. Dust is sampled at the same frozen position: it rides with the
  // stars instead of standing still while they flow through it.
  const bool frozen = (uChunkExtent <= 0.0);
  vec3  idPos   = frozen ? aHashPos.xyz : aLocal;
  // Follow Arms: above 0 in a crowded place, below 0 in a sparse one.
  float armRaw  = frozen ? mod(aHashPos.w, 4.0) - 1.0 : 0.0;
  float arm     = armRaw * uArmBias;
  // 0 in the body of the cloud, 1 out in its far reaches, where the stars are
  // too few for the crowding measure to mean much (see buildFrozenIdentity).
  float armOuter = smoothstep(0.3, 0.6, length(idPos) / max(uCloudRms, 1e-20));
  // ...and how far onto the inner edge of one this star sits (0 = not at all).
  float armEdge = frozen ? floor(aHashPos.w / 4.0) * 0.01 * uArmBias : 0.0;
  float idScale = frozen ? uHashScale : uDustInfluence;
  // ── Dust once the stars have moved ───────────────────────────────────────
  // Every dust value is a label a star was given when its identity froze, and
  // carries through a simulation. As the stars move, a patch's or a lane's
  // stars are drawn apart and their round puffs end up standing alone, as
  // balls. What is done about it is MEASURED, per star, from how its own
  // neighbours have moved since the freeze (CloudObject::updateLiveDust),
  // with nothing assumed about rotation or what kind of cloud this is:
  //  - neighbours drawn out one way: the puff is drawn out the same way,
  //    longer and thinner in depth by as much, so the row is a lane again;
  //  - neighbours scattered every way: the puff is drawn wider and fainter,
  //    the same dust over more sky, and they run together into a soft veil;
  //    a lane along an arm is let go on such a star;
  //  - and the lane measured of the stars as they stand now is added.
  // Each comes as two measurements a little apart in time, blended. Unmoved,
  // everything is the frozen value and nothing below changes.
  bool  dLive = frozen && uDustLive > 0.5;
  float dEdge = armEdge, dOuter = armOuter, dApart = 0.0;
  vec3  dPull = vec3(0.0);                // which way the puff is drawn out (cloud frame), times how much longer it is
  if (dLive) {
    float wA = mod(aDustA.w, 512.0), wB = mod(aDustB.w, 512.0);
    float nowEdge = mix(floor(wA / 4.0), floor(wB / 4.0), uDustMix.x) * 0.01 * uArmBias;
    dApart = smoothstep(0.25, 0.7, mix(floor(aDustA.w / 512.0), floor(aDustB.w / 512.0), uDustMix.x) / 63.0);
    dEdge  = max(armEdge * (1.0 - dApart), nowEdge);
    // kept against the star's own place (out, round, up), so it turns with a turning cloud
    vec3  ta = uWeaveAxis.xyz;
    vec3  rv = aLocal - ta * dot(ta, aLocal);
    float rl = length(rv);
    if (rl > 0.0) {
      rv /= rl;
      vec3 pv = mix(aDustA.xyz, aDustB.xyz, uDustMix.x);
      // not all to the same length: a lane of equal pieces reads as a chain
      dPull = (rv * pv.x + cross(ta, rv) * pv.y + ta * pv.z) * mix(0.55, 1.0, hash13(idPos / idScale + 31.7));
    }
  }
  float dLong = 1.0 + length(dPull);
  float dWide = mix(1.0, max(uDustMix.z, 1.0), dApart);   // how much wider a scattered patch's puff is drawn
  vec3  hp = idPos / idScale + 17.0;
  if (uGrainCopy > 0) hp += float(uGrainCopy) * vec3(3.1, 5.7, 9.2);   // a copy is its own star: its own colour and brightness
  float h1 = hash13(hp + vec3(0.3, 1.1, 5.5));    // temperature selector
  float h2 = hash13(hp + vec3(11.0, 2.0, 7.7));   // luminosity selector

  vBaseT = uTemperature;
  float baseT = (uTemperature > 100.0) ? uTemperature : 5000.0;
  // Broad, realistic stellar colours: mostly cool (orange/red), a hot blue-white
  // minority (young stars). pow() skews the population toward the cool end so the
  // field spans red → orange → yellow → white → blue instead of one warm band.
  // ── Stellar POPULATIONS ──────────────────────────────────────────────────
  // h1 alone gives one colour distribution everywhere, so a galaxy's bulge, its
  // arms and its halo were all drawn from the same urn. Real discs are not like
  // that: the bulge is old, metal-rich and yellow-red, while young blue stars
  // sit in the THIN disc at larger radii, where the gas is. That radial+vertical
  // colour gradient is a large part of why a real galaxy photograph reads as a
  // galaxy and not as a cloud of pastel dots.
  //
  // It costs nothing: the position is already in hand, and the shape terms are
  // the ones measureDustShape already provides. Universality comes the same way
  // the dust settling does — the HEIGHT term is weighted by (1 - q), so a sphere
  // (q = 1) keeps only the radial gradient, which is right: ellipticals really
  // do redden inward, and they have no thin disc to put young stars in.
  float youngFrac = 0.0;
  if (uPopColour > 0.0 && uCloudRms > 0.0) {
    float hh   = dot(idPos, uDustAxis);
    float rr   = length(idPos - hh * uDustAxis) / uCloudRms;
    // young where there is gas: outside the bulge, and in the thin layer
    float radial = smoothstep(0.08, 0.55, rr);
    float thin   = 1.0;
    if (uDustScaleH > 0.0) {
      float zn = hh / (uDustScaleH * 2.0);
      thin = mix(1.0, exp(-0.5 * zn * zn), 1.0 - uDustAxisQ);
    }
    youngFrac = radial * thin * uPopColour;
  }
  // Bias the temperature draw rather than replacing it, so the population keeps
  // its spread — a young region is not uniformly blue, it is the same
  // distribution shifted hot.
  // Young stars are where the stars are crowded: hotter in an arm, cooler between.
  youngFrac = max(youngFrac + 0.9 * arm, -0.6);
  float h1p = clamp(h1 * (0.72 + 0.62 * youngFrac), 0.0, 1.0);
  float T = (2600.0 + 27000.0 * pow(h1p, 3.5)) * (baseT / 5000.0);
  vColor = blackbody(T);
  vHot   = smoothstep(9000.0, 18000.0, T);   // hot blue stars seed glowing gas
  // Luminosity function: many faint, few bright (steep power law) → the field is
  // dominated by faint stars that blend into haze, not equal-brightness sparkles.
  vMag   = pow(h2, 3.0);
  // Star Knots. In a photograph of a galaxy the arms are studded with tight
  // groups of very bright points, blue-white and a few pink: young clusters
  // and the gas they light. They are as sharp as any star, so that is what
  // they are here: stars that already exist, made hot and bright. Whole small
  // cells are switched on, not single stars, so they come as irregular groups
  // with gaps between; and only stars on a crowded edge take part, so a
  // smooth cloud has none.
  float knot = 0.0;
  bool  knotPink = false;
  if (frozen && uKnots > 0.0 && uExplicit == 0) {
    float edgeRaw = floor(aHashPos.w / 4.0) * 0.01;
    float kw = clamp(2.4 * edgeRaw + 0.6 * max(armRaw, 0.0), 0.0, 1.0)
             * smoothstep(0.08, 0.20, length(idPos) / max(uCloudRms, 1e-20));   // none in the bulge
    vec3  kc = floor(idPos / (idScale * 1.3));
    float ch = hash13(kc + vec3(3.7, 9.1, 1.3));
    if (ch < 0.26 * min(uKnots, 1.0) && hash13(hp + vec3(4.4, 8.8, 2.2)) < kw) {
      float kb = hash13(hp + vec3(7.1, 0.3, 9.9));
      knot     = 1.0 + 5.0 * kb * kb * kb;          // most a little brighter, a few blazing
      // More of them pink the further out along the arms, where the gas is.
      knotPink = hash13(kc + vec3(8.2, 1.9, 6.4)) < mix(0.18, 0.40, smoothstep(0.30, 0.60, length(idPos) / max(uCloudRms, 1e-20)));
      if (knotPink) knot = max(knot, 2.2);
      // The point itself is what changes. Its share of the glow keeps the
      // colour and size it had, or every knot would sit in a pink or blue fog.
      if (uCloudPass == 1) {
        vColor = knotPink ? vec3(1.0, 0.20, 0.55) : blackbody(mix(14000.0, 30000.0, kb));
        vMag   = max(vMag, mix(0.62, 1.0, kb));
      }
      if (uCloudPass == 4) {   // only the pink ones are lit gas; a blue cluster seeds none
        vHot = knotPink ? 1.0 : 0.0;
        if (knotPink) vMag = max(vMag, 0.62);
      }
    }
  }
  if (uExplicit != 0) {
    vColor = blackbody(aExplicit.x);
    vHot   = 0.0;
    vMag   = aExplicit.y;
  }
  // The middle of a galaxy is too crowded to tell one star from the next: it
  // is a smooth mass of light, with no points in it and so no spikes off it.
  // Toward the centre the cut that decides which stars are drawn as points
  // rises until none are, and their light goes into the glow (as for any star
  // under the cut). Rides on Core Glow.
  float resCut = uResolvedCut;
  if (frozen && uCoreGlow > 0.0 && uExplicit == 0)
    resCut = max(resCut, (1.0 - smoothstep(0.05, 0.20, length(idPos) / max(uCloudRms, 1e-20))) * min(uCoreGlow, 1.0) * 1.05);
  vGasW  = 1.0;
  vDust  = 0.0;
  vDustEdge = 0.0;
  vDustThin = 0.0;
  vDustStr  = vec3(1.0, 0.0, 1.0);
  vUnresGain = 1.0;
  vDistGain = 1.0;

  if (uRealistic == 0) {
    gl_PointSize = (uRenderMode == 1) ? 8.0 : 2.0;
    return;
  }

  float ps = (uCinePixelScale > 0.0) ? uCinePixelScale : 1.0;  // SSAA point-size scale
  // RESOLUTION SCALE. Brightness in this renderer comes from sprites
  // OVERLAPPING, so a size fixed in absolute pixels means a 4K render has half
  // the relative sprite size — and therefore less overlap — than a 1080p one:
  // thinner dust lanes, weaker haze, a darker and streakier image that no
  // slider recovers. Note this is NOT what ps does: ps compensates SSAA, where
  // the buffer grows but the TARGET does not.
  float rs = (uSpriteRefH > 0.0) ? (uViewportH / uSpriteRefH) : 1.0;

  float frontW = 1.0;   // Stars in Front: this draw's share of the star (see the core pass)
  if (uCloudPass == 1) {
    // Core pass: ONLY resolved (bright) stars draw as sharp points; the faint
    // majority is left to the haze, so dense regions read as smooth unresolved
    // light instead of a continuous carpet of equal sparkles.
    bool hidden = (uExplicit == 0 && vMag < resCut);
    // Stars in Front: is this star on the camera's side of the dust? In a
    // flat cloud that is "above the dust layer, on the side the camera is on";
    // in a round one, "nearer than the middle"; and anywhere, "right next to
    // the camera". The answer is a share, taken per star, so the split is a
    // soft sorting through the layer and not a cut.
    if (uFrontSel != 0 && uExplicit == 0) {
      vec3  toCam = -(center + offset);
      float cd    = max(length(toCam), 1e-20);
      vec3  axW   = uCloudRot * uDustAxis;
      float side  = clamp(dot(toCam / cd, axW) * 4.0, -1.0, 1.0);
      float hTow  = dot(aLocal, uDustAxis) * side;
      float fP    = smoothstep(0.3, 1.4, hTow / max(uDustScaleH, 1e-20));
      float tow   = dot(offset, -center / max(length(center), 1e-20));
      float fD    = smoothstep(0.10, 0.45, tow / max(uCloudRms, 1e-20));
      float fN    = 1.0 - smoothstep(1.0, 4.0, cd / max(uDustInfluence, 1e-20));
      float f     = max(mix(fD, fP, 1.0 - uDustAxisQ), fN) * uFrontAmt;
      // A star is not switched from behind the dust to in front of it, it
      // is shared between the two draws by a share that moves smoothly, so a
      // star whose turn comes as the camera moves fades across and never pops.
      float fh = hash11(id * 5.3 + 1.7);
      float fw = (uFrontAmt > 0.0) ? smoothstep(fh - 0.18, fh + 0.18, f) : 0.0;
      if (knot > 0.0) fw = 1.0;   // a knot sits beside the lane that would hide it
      // A star standing in thick dust is seldom in front of it: left as it
      // was, the points scattered over a lane made it a glittering ribbon
      // instead of a dark one with a few stars across it. Flat clouds only.
      // Seen along the disc the lane is the whole middle layer, whatever
      // dust the star itself carries.
      {
        float sl = dustLane(idPos, idScale);
        if (uDustWeave > 0.0) {   // the same wound frame the dust pass asks in
          vec3  wAx = frozen ? uWeaveAxis.xyz : uDustAxis;
          vec3  wr  = idPos - dot(idPos, wAx) * wAx;
          float wps = 3.0 * (1.0 - (frozen ? uWeaveAxis.w : uDustAxisQ)) * log(max(length(wr) / idScale, max(1.0, 0.3 * uCloudRms / idScale)));
          float wc  = cos(wps), ws = sin(wps);
          sl = mix(sl, dustLane(idPos * wc + cross(wAx, idPos) * ws + wAx * dot(wAx, idPos) * (1.0 - wc), idScale), uDustWeave);
        }
        float thick = smoothstep(0.04, 0.25, max(sl / (dWide * dWide * dLong), 0.5 * dEdge));
        float along = 1.0 - smoothstep(0.08, 0.45, abs(dot(toCam / cd, axW)));
        float mid   = 1.0 - smoothstep(0.6, 1.6, abs(dot(aLocal, uDustAxis)) / max(uDustScaleH, 1e-20));
        fw *= 1.0 - 0.95 * max(thick, along * mid) * (1.0 - uDustAxisQ) * (1.0 - fN);
      }
      frontW   = (uFrontSel == 2) ? fw : 1.0 - fw;
      if (frontW < 0.004) hidden = true;
    }
    if (hidden) gl_PointSize = 0.0;
    // Smaller cores (closer to RT's PSF dots); the brightness lost to the
    // smaller disc comes back through the stronger shared spike pass.
    // Core sprites are up to 9 px. In a packed galaxy they overlap into
    // texture; standing inside a sparse catalogue each one reads as a ball
    // instead of a star, so the scale is exposed rather than hard-coded.
    // Star cores scale with the frame too. They are the one pass where a fixed
    // pixel size is defensible (a resolved star IS a point source), but the look
    // is the contract and a field of 2-9 px cores contributes HALF as much light
    // relative to the frame at double the resolution — which is most of why the
    // same scene rendered darker at 4K. The 1 px floor stays absolute: below one
    // pixel there is nothing to draw.
    else {
      // ── A near star GROWS, up to a limit, and then blazes instead ──────────
      // Everything else here draws a star at a fixed screen size whatever its
      // distance, so a particle you fly right up to is the same 2-9 px dot as
      // one across the galaxy and can never reach the extremes a real star
      // object does. (DrawObjectImpostor takes the other route: above the pixel
      // floor a sphere is its TRUE angular size carrying its EXACT flux, which
      // is exactly why star objects blaze up close and particles do not.)
      //
      // So give a particle an angular size too — but cap it at 5x, because one
      // of these stands in for millions of stars and letting it resolve into a
      // disc would show the trick. Between the two limits the sprite grows and
      // its intensity stays put, which IS flux ~ 1/d^2 for free, since sprite
      // area grows as 1/d^2. Past the cap the area is frozen, so the light that
      // can no longer go into area goes into BRIGHTNESS instead (vDistGain) —
      // fly closer and it does not become a ball, it becomes blinding, which is
      // what a saturating star does.
      //
      // Below the base size nothing changes at all: truePx < basePx gives a
      // ratio under 1, which is clamped away. Every existing view is untouched,
      // and the far end stays with FarFieldDim, which corrects sample COUNT and
      // is orthogonal to this.
      float basePx = max(clamp(2.0 + 5.0 * vMag, 2.0, 9.0) * ps * uStarSize * rs, 1.0);
      // The star's own radius, as a fraction of the cloud's particle spacing
      // (uHashScale is the frozen per-cloud dust scale, ~1 000 ly on milky_way).
      // Scaled off the cloud, so a 3 AU formation and a 26 kly galaxy behave the
      // same. The 0.01 is the one fitted number: it puts the growth threshold a
      // few thousand ly out and the cap a few hundred, so from outside a galaxy
      // every particle is far under basePx and nothing moves.
      float starR  = uHashScale * 0.01 * (1.0 + 2.0 * vMag);
      float truePx = starR * uProj[1][1] / gl_Position.w * (uViewportH * 0.5);
      float drawPx = clamp(truePx, basePx, 5.0 * basePx);
      gl_PointSize = drawPx;
      float over   = max(truePx / drawPx, 1.0);   // >1 only past the cap
      vDistGain    = over * over;                 // area it could not have -> brightness
      // ...up to a limit. Unbounded, a star you are parked next to came out
      // hundreds of times over white and stayed there.
      if (uBlazeMax > 0.0) vDistGain = min(vDistGain, uBlazeMax);

      // ── Depth: a star point is SMALLER the further away it is ──────────────
      // Measured from uDepthRef, the distance to the nearest stars in the
      // scene: a star at that distance is the size it always was, a further one
      // shrinks (down to a quarter), and once it is under a pixel it cannot
      // shrink, so it carries less light instead. Haze, gas and dust are not
      // touched, so the cloud's own glow stays as it is.
      // This replaces the growth above. A stand-in does not grow or blaze as
      // the camera closes on it, it steps back, because there is nothing there
      // to arrive at. A real star (uExplicit) is a place, sized by how bright
      // it looks from where the camera is.
      if (uDepthG > 0.0) {
        float camDist = length(center + offset);
        float sc      = clamp(pow(uDepthRef / max(camDist, 1e-20), uDepthG),
                              0.25, (uExplicit != 0) ? 3.0 : 1.0);
        // A galaxy seen from outside: its star points are half the size, so it
        // reads as glow with fine points in it and not as a pile of dots.
        // Further off again they halve once more (uDepthOut runs on to 2),
        // so a distant galaxy is glow with a fine dust of points, the way the
        // far side of one looks from inside it.
        float target  = basePx * sc * mix(1.0, 0.5, min(uDepthOut, 1.0)) * mix(1.0, 0.5, clamp(uDepthOut - 1.0, 0.0, 1.0));
        drawPx        = max(target, 1.0);
        gl_PointSize  = drawPx;
        vDistGain     = (target / drawPx) * (target / drawPx);
        if (uExplicit != 0) {
          // How bright it LOOKS from here: the light that reaches the camera,
          // its visible luminosity (aExplicit.w is the root of it, in Suns) over
          // distance by the same rule, on the scale the eye uses, its logarithm.
          // A point brighter than white only clips, so looking brighter has to
          // mean being bigger. The faintest real star is a point a little larger
          // and a few times stronger than a bright stand-in, so a real one can
          // always be told from the background without a gap between them; from
          // there the size and the light climb slowly at first and then fast,
          // so most are small and only a handful are the big ones, up to nine
          // pixels and twenty times over white for the brightest in the sky.
          float sraw = pow(uDepthRef / max(camDist, 1e-20), uDepthG);
          float amp  = max(aExplicit.w * sraw * sraw, 1e-9);
          float lf   = 2.0 * log(amp) * 0.4342945 + uRealStarLift;             // log10 of the light reaching the camera
          float t    = clamp((lf - 1.7) / 3.8, 0.0, 1.0);
          gl_PointSize = max((1.6 + 7.4 * t * t) * ps * rs, 1.0);
          vSeed        = gl_PointSize / ps;   // display pixels: the fragment keeps the bright core a point (cloudFrag)
          vDistGain    = ((lf < 1.7) ? max(2.5 * pow(10.0, 0.5 * (lf - 1.7)), 1.0) : 2.5 * pow(8.0, t)) * aExplicit.z;
        } else {
          float grain = (uChunkExtent > 0.0) ? uDustInfluence : uHashScale;
          vDistGain  *= mix(0.35, 1.0, smoothstep(0.0, 0.3 * grain, camDist));
        }
      }
      // A point of a pixel or two cannot sit between pixels: it snaps from
      // one to the next as the camera moves, and its brightness jumps with
      // it, which is seen as the stars flickering. So no point is drawn
      // smaller than uMinPt pixels; one that should be is drawn that size and
      // carries less light instead, the same total.
      // uMinPt is in display pixels, like the far-object dot's own limit;
      // a supersampled buffer is ps times taller, so the floor is too. A
      // buffer SMALLER than the view (exploration renders at a fixed height
      // and scales up, ps < 1) is where the point is actually drawn, so there
      // the floor is counted in the buffer's own pixels.
      float minPt = uMinPt * max(ps, 1.0);
      if (uMinPt > 0.0 && gl_PointSize < minPt) {
        float k = gl_PointSize / minPt;
        vDistGain   *= k * k;
        gl_PointSize = minPt;
      }
    }
  } else if (uCloudPass == 4) {
    // Glowing gas: only hot young stars seed emission nebulosity. Large soft
    // sprite (perspective-sized like dust), FBM-carved into filaments in the frag,
    // so the gas sits in the galaxy near its hot star-forming regions.
    // Gate tighter (hotter + brighter) so only prominent HII regions draw, and
    // cap the sprite smaller — overdraw scales with area, so this is most of the
    // perf win with little visible change.
    // Which stars seed gas. Always the hot bright ones, anywhere; and, when
    // the cloud was measured to have crowded places with an edge (arms, a
    // bar, a ring), a share of the stars along that edge too, because that is
    // where gas is squeezed into forming stars. A cloud with no such edges
    // has none of the second kind and keeps exactly the gas it had.
    bool hotSeed = vHot > 0.22 && vMag > 0.40;
    bool armSeed = false;
    if (frozen && uArmBias > 0.0) {
      float edgeRaw = floor(aHashPos.w / 4.0) * 0.01;
      float pk = uArmBias * (0.30 * edgeRaw + 0.05 * max(armRaw, 0.0))
               * smoothstep(0.12, 0.30, length(idPos) / max(uCloudRms, 1e-20));   // none in the bulge
      // Seen along the disc they would line up into one band of red, so,
      // like the lane they sit beside, fewer count the closer to edge-on.
      vec3  kd = center + offset;
      float ko = abs(dot(kd / max(length(kd), 1e-20), uCloudRot * uDustAxis));
      pk *= mix(0.2, 1.0, smoothstep(0.08, 0.45, ko));
      armSeed = hash11(id * 7.7 + 2.3) < pk;
    }
    // The arm gas sits right on the dust lane, so it is drawn after the dust
    // (uGasSel 2); under it, the lane would hide the very thing it is beside.
    bool seed = (uGasSel == 2) ? (armSeed && !hotSeed) : hotSeed;
    // In a flat cloud that gathers its gas along its lanes, the gas scattered
    // everywhere else is kept faint: spread over the whole disc it tinted all
    // of the glow mauve. Pink belongs to the lanes and the knots.
    if (uGasSel != 2) vGasW = mix(1.0, 0.3, clamp(uArmBias, 0.0, 1.0) * (1.0 - uDustAxisQ));
    // The gas along the lanes is a faint wash; what reads as pink in a real
    // galaxy is small and bright, so a pink knot's own gas is drawn tight and
    // strong (below) and the wash is held down.
    else               vGasW = mix(1.0, 0.45, 1.0 - uDustAxisQ);
    bool  ruby = knotPink && knot > 0.0 && uGasSel != 2;
    if (ruby) vGasW = mix(1.0, 3.0, 1.0 - uDustAxisQ);
    if (frozen && uSoftGain.y > 0.0) vGasW *= uSoftGain.y;
    // Seen along a flat cloud's disc, every gas cloud in it lines up behind
    // the last and the whole band of glow goes pink. From there each one
    // counts for less; seen from above nothing changes.
    {
      vec3  gd = center + offset;
      float go = abs(dot(gd / max(length(gd), 1e-20), uCloudRot * uDustAxis));
      vGasW *= mix(mix(1.0, 0.3, 1.0 - uDustAxisQ), 1.0, smoothstep(0.08, 0.45, go));
    }
    if (uGasStrength > 0.0 && seed && gl_Position.w > 1e-4) {
      vSeed = hash11(id * 12.3 + 5.0) * 20.0;
      float worldR = uDustInfluence * 2.0;
      float px = worldR * uProj[1][1] / gl_Position.w * (uViewportH * 0.5);
      if (ruby) px *= mix(1.0, 0.4, 1.0 - uDustAxisQ);
      gl_PointSize = clamp(px, (ruby ? 3.0 : 6.0) * rs, 150.0 * rs) * ps;
      // (A gas sprite that cannot get smaller kept its light, so on a cloud
      // small in the view the pink piled up as the glow used to. Where the
      // cloud's look is held, uHold, it carries less instead.)
      if (frozen && uHold > 0.0 && uHold < 1.0) {
        float lo = (ruby ? 3.0 : 6.0) * rs;
        if (px < lo) vGasW *= mix(1.0, (px * px) / (lo * lo), clamp((1.0 - uHold) / 0.3, 0.0, 1.0));
      }
      if (uDustWeave > 0.0) weaveBasis(idPos, idScale, frozen, ps);
    } else {
      gl_PointSize = 0.0;
    }
  } else if (uCloudPass == 3) {
    // Every star sitting in a dust lane carries a SMALL cloud sprite. Many of them
    // overlap where stars are dense → the dust tracks the galaxy's shape (that only
    // works with many small sprites, never a few big ones). Patch Size sets the LANE
    // scale (structure), not the sprite pixels, so shape-following holds at any size
    // and the sprites stay small (fast). The frag carves each into a wisp and, drawn
    // last, they COVER the stars behind them in the dense cores.
    float lane = dustLane(idPos, idScale);
    // Filaments: WHICH stars carry dust is asked in the same wound frame the
    // pattern is carved in (below), so a dusty region is drawn out along the
    // rotation into a lane instead of staying the island the field makes.
    if (uDustWeave > 0.0 && uDustStrength > 0.0) {
      vec3  wAx = frozen ? uWeaveAxis.xyz : uDustAxis;
      float wQ  = frozen ? uWeaveAxis.w   : uDustAxisQ;
      vec3  wr  = idPos - dot(idPos, wAx) * wAx;
      float wps = 3.0 * (1.0 - wQ) * log(max(length(wr) / idScale, max(1.0, 0.3 * uCloudRms / idScale)));
      float wc  = cos(wps), ws = sin(wps);
      vec3  wp  = idPos * wc + cross(wAx, idPos) * ws + wAx * dot(wAx, idPos) * (1.0 - wc);
      lane = mix(lane, dustLane(wp, idScale), uDustWeave);
    }
    // An arm gathers dust along its edge and is thinned of it across its
    // bright body, so the arm is light with a dark border and not the reverse.
    lane *= clamp(1.0 + 1.6 * arm * mix(-0.9, 1.0, clamp(dEdge * 2.5, 0.0, 1.0)), 0.2, 1.8);
    // The lane along an arm's inner edge. Every star there carries dust, so
    // it runs unbroken the length of the arm; away from an edge the dust
    // thins to make it stand out.
    // Torn Edges: patches of dust that lie apart from any lane are thinned,
    // so what is left reads as lanes with branches and not lanes plus spots.
    if (frozen) lane *= mix(1.0, 0.5 + 0.5 * clamp(dEdge * 4.0, 0.0, 1.0), uDustTear * (1.0 - uWeaveAxis.w));
    if (frozen) lane *= uDustStruct;   // patchy dust only as far as the stars have structure for it to follow
    // A patch that has come apart: the same dust, wider and so thinner (see
    // dLive, above). Only a patch: an arm's lane keeps its width.
    float laneP = lane * (1.0 - 0.2 * uArmBias * (1.0 - dEdge));
    float laneE = mix(0.45, 0.3, dOuter) * dEdge;
    float laneW = laneP / (dWide * dWide);
    float wide  = mix(1.0, dWide, clamp((laneW - laneE) / max(0.5 * laneW, 1e-4), 0.0, 1.0));
    lane = max(laneW, laneE);
    // Dust keeps to the cloud's plane. Well off it there is none, however
    // dusty the pattern says this star is: a dark patch out there read as a
    // smudge floating over the bulge. Flat clouds only, like the layer itself.
    {
      float hOff = abs(dot(idPos, frozen ? uWeaveAxis.xyz : uDustAxis)) / max(uDustScaleH, 1e-20);
      lane *= mix(1.0, 1.0 - smoothstep(0.9, 1.9, hOff), (1.0 - (frozen ? uWeaveAxis.w : uDustAxisQ)) * uDustSettle);
    }
    vDustEdge = dEdge;
    if (uDustStrength > 0.0 && lane * wide * wide > 0.04 && gl_Position.w > 1e-4) {
      vDust = lane;
      if (uDustCopy > 0) {
        // fainter than the patch it links, and none where the cloud is round
        float jw = ((uDustCopy <= 2) ? 0.42 : 0.26) * uLaneJoin * (1.0 - (frozen ? uWeaveAxis.w : uDustAxisQ));
        // and they stay off an arm's bright body: laid across it they made
        // the dark band wider than the arm it borders
        jw *= mix(1.0, clamp(dEdge * 2.5, 0.0, 1.0), clamp(arm * 1.5, 0.0, 1.0));
        vDust *= jw;
        if (!frozen || jw <= 0.01) vDust = 0.0;
      }
      vSeed = hash11(id * 9.1 + 4.0) * 20.0;
      // WORLD-constant puff size, perspective-projected: a dust puff is a fixed
      // fraction of the galaxy, so it shrinks with the galaxy as the camera pulls
      // back. Coverage then stays the same at any distance — no dark central blob
      // far away, no giant discs up close. (uProj[1][1] = 1/tan(fov/2). Note
      // uDustInfluence is ~0.04× the galaxy radius, so the factor is >1.)
      float worldR = uDustInfluence * 1.5;
      float px = worldR * uProj[1][1] / gl_Position.w * (uViewportH * 0.5);
      gl_PointSize = clamp(px * (0.7 + 0.5 * lane * wide * wide) * wide, 3.0 * rs, 160.0 * rs) * ps;   // sized by the dust it holds, not by how thin it is spread
      gl_PointSize = max(gl_PointSize * (1.0 - 0.4 * dEdge * (1.0 - dOuter)), 1.0);   // an arm's lane is a line beside it, not a band over it
      // Thin Lanes: half the width, so a lane is a thread through the light
      // and not a band over it. The fragment makes up the depth and sharpens
      // the edge. Only as far as the cloud is flat: a round one has no lanes.
      vDustThin    = uLaneThin * (1.0 - (frozen ? uWeaveAxis.w : uDustAxisQ));
      gl_PointSize = max(gl_PointSize * (1.0 - 0.5 * vDustThin), 1.0);
      // A puff covers its star's share of the cloud. A puff is a set size,
      // and past the middle of a galaxy the stars that carry dust are further
      // apart than that: each puff then stood alone, and a lane was a row of
      // equal dots, too small to show any of the shared pattern. So a puff is
      // at least as wide as the gap to the next star that carries dust (all
      // of them along an arm's edge, the pattern's share elsewhere), with the
      // same dust over the larger area. Where stars are close nothing changes.
      if (frozen && uDustShare.x > 0.0 && aSpacing.x > 0.0) {
        float thrG  = 0.85 - clamp(uDustCoverage, 0.0, 1.0) * 0.7;
        float fracG = clamp(1.0 / (1.0 + exp(1.7 * (thrG - 0.45) / 0.13)), 0.03, 1.0);   // about the share of stars the pattern gives dust to
        float frac  = mix(1.0, fracG, clamp((laneW - laneE) / max(0.5 * laneW, 1e-4), 0.0, 1.0));
        float need  = 2.0 * uDustShare.x * aSpacing.x / sqrt(frac) * uProj[1][1] / gl_Position.w * (uViewportH * 0.5) * ps;
        float g     = clamp(min(need, 0.25 * uViewportH * ps) / gl_PointSize, 1.0, max(uDustShare.y, 1.0));
        if (uDustCopy > 0) vDust *= 1.0 - smoothstep(1.15, 1.8, g);   // a widened puff reaches its neighbours itself: no copies to join them
        gl_PointSize *= g;
        vDust /= g * g;
      }
      // ── Filaments ──────────────────────────────────────────────────────────
      // Each puff used to be carved by its own noise, so nothing could be
      // larger or longer than one puff: a galaxy's dust was a scatter of round
      // blobs. Here every puff shows its own window onto ONE pattern laid
      // through the cloud, so a structure runs across as many puffs as it
      // likes. The pattern lives where the stars' identities do (the frozen
      // positions), so it rides with them through a simulation.
      //
      // It is wound about the cloud's spin axis by an angle that grows with
      // the logarithm of the radius, which is what differential rotation does
      // to anything left in a disc: round patches become trailing arcs. It is
      // also squeezed along that axis into sheets. Both are weighted by how
      // flat the cloud measured (1 - q), so a round cloud gets plain isotropic
      // wisps and nothing here asks what kind of galaxy this is.
      // Drawn out the way its neighbours were (see dLive): the sprite grows to hold
      // the long axis, the fragment keeps the width, and the depth thins by
      // what it gained on screen. Seen end on it is not longer, only deeper.
      if (dLong > 1.0) {
        vec3  tw = uCloudRot * dPull;
        vec2  ts = vec2(dot(vec3(uViewRot[0][0], uViewRot[1][0], uViewRot[2][0]), tw),
                        dot(vec3(uViewRot[0][1], uViewRot[1][1], uViewRot[2][1]), tw));
        float t2 = dot(ts, ts) / max(dot(tw, tw), 1e-30);
        float sz0 = gl_PointSize;
        float kS  = min(sqrt(1.0 + (dLong * dLong - 1.0) * t2), max(1.0, 420.0 * rs * ps / max(sz0, 1.0)));
        if (kS > 1.001 && dot(ts, ts) > 0.0) {
          ts = normalize(ts);
          gl_PointSize = sz0 * kS;
          vDustStr = vec3(ts.x, -ts.y, kS);     // the sprite's own y runs down
          vDust   /= kS;
          vDust   *= 3.14159 / (4.0 * (1.0 - 1.0 / kS) + 3.14159 / kS);   // a rod holds more than the ellipse of its length and width
        }
      }
      // A dust picture drawn smaller for a moving camera: no puff is
      // narrower than uSoftAA.x of its pixels. A puff one or two pixels wide
      // is drawn darker or lighter by where it falls between pixel centres,
      // so it flickers as it moves. Wider by g it holds the same dust,
      // thinner by the area it gained. A rod is made thicker before longer.
      if (uSoftAA.x > 0.0 && gl_PointSize > 0.0) {
        float zz = max(vDustStr.z, 1.0);
        float wp = gl_PointSize / zz;
        if (wp < uSoftAA.x) {
          float g = uSoftAA.x / max(wp, 1e-3);
          if (zz > 1.0) {
            float z2 = max(zz / g, 1.0);
            vDust *= (z2 / zz) * (4.0 * (1.0 - 1.0 / zz) + 3.14159 / zz) / (4.0 * (1.0 - 1.0 / z2) + 3.14159 / z2);
            g /= zz / z2;
            vDustStr.z = z2;
          }
          if (g > 1.0) { gl_PointSize *= g; vDust /= g * g; }
        }
      }
      if (uDustWeave > 0.0) weaveBasis(idPos + grainD, idScale, frozen, ps);   // a copy reads the pattern where it sits
      if (uDustCopy > 0 && vDust <= 0.0) gl_PointSize = 0.0;
    } else {
      gl_PointSize = 0.0;   // not in a dust lane / behind camera
    }
  } else {
    // Haze pass = the unresolved-star field (RT parity): each point emits a wide,
    // dim lobe; thousands overlap into a density-driven volumetric glow. Spread
    // from uUnresolvedSize (like RT's su = 0.0013*uUnresolvedSize).
    float spread = 0.3 + uUnresolvedSize * 0.03;   // default 32.4 → ~1.27
    float sz = clamp(20.0 * (0.6 + 0.7 * vMag) * spread, 8.0, 160.0) * ps * rs;

    // ── Make uResolvedCut CONSERVE light instead of deleting it ─────────────
    // The core pass skips stars fainter than the cut, but this pass draws every
    // star regardless — so total = haze(all) + cores(resolved), and raising the
    // cut simply removed light. The galaxy got dimmer and duller rather than
    // smoother, which is why the slider "did nothing good" and sat at 0.
    //
    // A star that does not resolve should still emit its light, just as an
    // unresolved lobe. So hand its core's flux to its haze lobe. Profile
    // integrals over the unit disc, in units of sprite radius squared:
    //   core  exp(-3.5 r2) * smoothstep(1, 0.5, r2) -> 0.82746
    //   haze  exp(-1.4 r2)                          -> 1.69063
    //
    // NOTE this is NOT the `vHazeBoost` that was removed (see "Light falls off
    // because objects get SMALLER"). That one gave back light a DISTANCE-capped
    // lobe had lost, up to 48x, so per-pixel brightness climbed as d^2. The
    // gain here is computed from the UNCAPPED lobe size and is therefore a pure
    // function of the star's own magnitude — identical at every distance. It
    // ranges about 1.1x to 2.8x and cannot run away.
    if (vMag < resCut) {
      // (The point's one-pixel floor is a pixel of the picture the glow is
      // tuned in. In one drawn smaller, for a moving camera, it is that much
      // less than a pixel: left at one, the bulge, whose stars all hand
      // their light over, came out brighter the smaller the picture, and
      // the exposure followed it.)
      float szCore = max(clamp(2.0 + 5.0 * vMag, 2.0, 9.0) * ps * uStarSize * rs, (uCoreFloor > 0.0) ? uCoreFloor : 1.0);
      float szHaze = clamp(20.0 * (0.6 + 0.7 * vMag) * spread, 8.0, 160.0) * ps * rs;
      float coreI  = (uChunkExtent > 0.0) ? (0.015 + 4.0 * vMag * vMag)
                                          : (0.30  + 3.5 * vMag);
      float coreF  = coreI * 0.82746 * szCore * szCore;
      float hazeF  = max(uUnresolvedStrength * 0.008 * 1.69063 * szHaze * szHaze, 1e-9);
      vUnresGain   = 1.0 + coreF / hazeF;
    }
    // A cloud seen from further off is the same picture, smaller. A lobe was
    // a set size on screen with a set light at any distance, so a galaxy's
    // whole glow stayed the same while the galaxy took up fewer and fewer
    // pixels: nine times the light to the pixel at three times the distance,
    // and from a few diameters off a galaxy was a flat white sheet with its
    // colour, lanes and stars buried. Past the distance its look is tuned at
    // (renderCloud, uHold) a lobe shrinks as the cloud does, with the light
    // to the pixel it had; one that cannot shrink further carries less.
    if (frozen && uHold > 0.0 && uHold < 1.0 && uExplicit == 0) {
      float want = sz * uHold;
      float got  = max(want, min(sz, 1.5));
      vUnresGain *= (want * want) / (got * got);
      sz = got;
    }
    // The lobe is a fixed SCREEN size, so a galaxy only a few pixels across was
    // still drawn as a stack of 8px+ lobes — a saturated ball far bigger than the
    // galaxy itself, nothing like a distant galaxy. Cap the lobe by how much
    // screen the chunk actually occupies. Up close that radius is huge and this
    // does nothing, so the near view and procedural clouds are untouched; it only
    // bites in exactly the far case that was broken. Same reasoning as the
    // perspective-sized dust puff above ("no dark central blob far away").
    // Capping alone is what makes light fall off with distance here: the lobe
    // keeps its brightness per pixel and covers fewer pixels, so the total
    // drops with the galaxy's angular area — surface brightness stays put,
    // flux goes as 1/d², which is how a receding object behaves. Returning the
    // capped-away light by the area ratio (as this once did, up to 48x) held
    // the TOTAL constant instead, so a galaxy grew brighter per pixel the
    // further away it got and ended up outshining nearby stars.
    // A cloud with particles to spare draws a finer glow (renderCloud,
    // softRef): no lobe wider than a set share of the cloud, each brightened
    // by the area it gave up, so its light is the same and lies where the
    // stars are. Real particles only; a stand-in is drawn as it was.
    if (frozen) {
      if (uHazeFine.x > 0.0 && gl_Position.w > 1e-20) {
        float capPx = uHazeFine.x * uProj[1][1] / gl_Position.w * (uViewportH * 0.5) * ps;
        float want  = max(min(sz, capPx), sz * uHazeFine.y);
        float k     = want / sz;
        vUnresGain /= k * k;
        sz = want;
      }
      if (uSoftGain.x > 0.0) vUnresGain *= uSoftGain.x;
      // A lobe covers its star's share of the cloud. A lobe is a set size on
      // screen, so where the stars are closer than that they pile into one
      // smooth light, and where they are further apart (the outer disc,
      // between arms) each stood alone as a round dot. So a lobe is at least
      // a few star spacings wide, measured where this star is, with the same
      // light over the larger area. In a flat cloud it grows in the cloud's
      // plane only: as thick as it was, or as the cloud is flat, whichever is
      // more, or the thin edge of a disc would swell into a halo.
      if (uHazeLocal > 0.0 && aSpacing.z > 0.0 && uExplicit == 0 && gl_Position.w > 1e-20) {
        float need = 2.0 * uHazeLocal * aSpacing.z * uProj[1][1] / gl_Position.w * (uViewportH * 0.5) * ps;
        need = min(need, min(8.0 * sz, 0.25 * uViewportH * ps));
        if (need > sz) {
          float flatK = max(sz / need, uWeaveAxis.w);
          vec3  tw = uCloudRot * uWeaveAxis.xyz;
          vec2  ts = vec2(dot(vec3(uViewRot[0][0], uViewRot[1][0], uViewRot[2][0]), tw),
                          dot(vec3(uViewRot[0][1], uViewRot[1][1], uViewRot[2][1]), tw));
          float t2 = clamp(dot(ts, ts), 0.0, 1.0);
          float f  = sqrt(flatK * flatK * t2 + (1.0 - t2));     // its height on screen, against its width
          vUnresGain *= (sz * sz) / (need * need * f);
          // The side of a cloud nearest the camera had stars and no glow: its
          // lobes are spread over far more of the screen than the far side's
          // and each was dimmed by all it had grown. A lobe nearer than the
          // cloud's centre gets light back as the square of how much nearer
          // it is, and never more than the widening took, so no lobe is
          // brighter to the pixel than one that was not widened.
          if (uHazeNear.y > 0.0) {
            float nb = uHazeNear.x / max(gl_Position.w, 1e-20);
            vUnresGain *= mix(1.0, clamp(nb * nb, 1.0, (need * need * f) / (sz * sz)), uHazeNear.y);
          }
          if (f < 0.999 && t2 > 1e-8) { ts = normalize(ts); vDustStr = vec3(ts.x, -ts.y, 1.0 / f); }
          sz = need;
        }
      }
      // Smooth is not spread out. A lobe in a crowded place (an arm, a bar)
      // is brighter and one in a gap dimmer, by how the stars around it
      // stand against the average of their own ring round the centre: the
      // ring's light is the same, moved out of the gaps and into the arms.
      if (uHazeArms != 0.0 && aSpacing.z > 0.0 && uExplicit == 0) vUnresGain *= exp(uHazeArms * aSpacing.y);
    }
    if (uChunkScreenPx > 0.0) sz = min(sz, max(uChunkScreenPx, 1.0));
    gl_PointSize = sz;
  }

  // ── Motion streak ──
  // Where this star was on screen a shutter ago, and a sprite big enough to
  // hold the line between there and here; the fragment shader draws the line.
  // Near stars cross a long way and far ones nowhere, so the streaks fan out
  // from the point being flown at with nothing to say so here.
  if (uCloudPass == 1 && !gLfActive && gl_PointSize > 0.0 && gl_Position.w > 0.0 &&
      dot(uStreakView, uStreakView) > 0.0) {
    vec3 vNow  = viewCentre + viewOffset;
    vec4 cPrev = uProj * vec4(vNow + uStreakView, 1.0);
    // one that was behind the camera a shutter ago: only as far back as still in front
    if (cPrev.w < 0.1 * gl_Position.w) {
      float t = 0.9 * gl_Position.w / max(gl_Position.w - cPrev.w, 1e-30);
      cPrev = mix(gl_Position, cPrev, t);
    }
    vec2 nNow  = gl_Position.xy / gl_Position.w;
    vec2 nPrev = cPrev.xy / cPrev.w;
    float hBuf = uViewportH * ps;
    vec2  toPx = 0.5 * vec2(hBuf * uProj[1][1] / uProj[0][0], hBuf);
    vec2  d    = (nPrev - nNow) * toPx;
    // Measured as a 60 degree view would see it. Zoomed in, a star's travel is
    // magnified with everything else, and far stars that are hardly being
    // passed at all would streak across the frame.
    float len  = length(d) * min(1.0, 1.7320508 / uProj[1][1]);
    d = (len > 0.0) ? d * (len / max(length(d), 1e-30)) : d;
    // Only what is being PASSED streaks. Flying at the speed a galaxy takes,
    // every star in it drifts a few pixels, and streaking that smears the whole
    // field the moment you move. So the first 2% of the frame's height of a
    // star's travel does not count, and the streak grows from nothing past it.
    float dead = 0.02 * hBuf;
    if (len > dead + 0.75) {
      float room = max(min(0.25 * hBuf, uStreakMaxPx) - gl_PointSize, 0.0);
      // Long ones are eased toward the limit, not cut at it: a faster star is
      // always the longer streak, so the field never turns into equal bars.
      float use  = room * (1.0 - exp(-(len - dead) / max(room, 1.0)));
      vec2  dir  = d / len;
      vec2  mid  = nNow + dir * (0.5 * use) / toPx;
      vStreak     = vec4(dir, 0.5 * use, 0.5 * gl_PointSize);
      gl_PointSize = gl_PointSize + use;
      vStreakSize  = gl_PointSize;
      gl_Position.xy = mid * gl_Position.w;
    }
  }

  // ── Lensed sprite footprint ──────────────────────────────────────────────
  // A point sprite has no extent to stretch, so give it the extent its image
  // needs and let the FRAGMENT shader carve the real shape out of it. The
  // footprint is the image of the source disc under the local Jacobian:
  // tangential magnification theta/beta (this is what turns a puff into an arc)
  // and radial magnification dtheta/dbeta, plus the sagitta of the arc's own
  // curvature, since a square sprite has to bound a bent shape.
  //
  // Brightness is NOT touched here. The fragment samples the source profile at
  // each pixel's true source point, so a stretched image covers more pixels at
  // the SAME per-pixel intensity — which is exactly what conserved surface
  // brightness means, and why lensed material looks like the same material.
  // Anything that scaled brightness by magnification here would be the
  // already-rejected uSampleWeight mistake in a new coat.
  if (gLfActive && gl_PointSize > 0.0) {
    // The sizes below mix two pixel units: gl_PointSize is in BUFFER pixels
    // (it carries the supersampling scale ps), uViewportH is the VIEW's height.
    // So the lensed look depends on ps: the source reads ps times larger and
    // the drawn footprint 1/ps as wide. That is how the look was tuned (in the
    // editor, ps = the project's supersampling), and it is why exploration,
    // which renders at a fixed height and scales up (ps ~ 1), drew the same
    // hole with fatter, tangled arcs. lfTune restates every size as if ps were
    // the tuned ratio (1, see main.cpp), so the lens looks the same at any
    // resolution and any supersampling.
    float lfTune  = (uLfTuneScale > 0.0) ? uLfTuneScale / max(ps, 1e-3) : 1.0;
    gPyrThin      = gl_PointSize * min(abs(gLfMuR), 1.0);   // how thin the bent image is across its arc, pixels
    float halfS   = gl_PointSize / max(uViewportH, 1.0) * lfTune;   // UNLENSED half-size, screen space
    float srcAng  = halfS / max(uProj[1][1], 1e-6);         // ... as an angle
    // FINITE-SOURCE LIMIT. The tangential magnification theta/beta diverges as a
    // source approaches the axis, but a source of angular radius R can never be
    // closer to the axis than R, so its stretch is bounded by theta/R. This is
    // the physical reason real lensed images are bright arcs and not infinitely
    // thin infinitely long ones.
    // Without it a 160 px dust puff near the axis asked for a 500 px footprint,
    // hit the fill-rate cap, and then covered its ENTIRE square with source —
    // the hard-edged rectangle across the frame. Capping the pixels without
    // capping the magnification is what turns an arc into a box.
    // AZIMUTHAL EXTENT, EXACTLY — this is what decides how far an arc sweeps.
    // The map is RADIAL: it changes the angle from the hole and preserves the
    // azimuth, so the image spans exactly the azimuth the SOURCE spans, seen
    // from the hole: asin(srcRad/|beta|). A source that overlaps the axis
    // (srcRad >= |beta|) spans all of it — a full Einstein ring, which is what
    // it physically is.
    //
    // It used to come from the finite-source cap on the tangential stretch,
    // mu_t <= theta/srcRad, which makes tangA <= theta and therefore
    // dphi <= 1 RADIAN. That is a hard 57 degree ceiling on the half-sweep of
    // every arc in the scene, whatever the dials say, and it is why arcs did
    // not wrap round the hole: measured, it under-reads the true extent by up
    // to 3.14x, exactly when the source is near the axis and the arc should be
    // longest. The finite-source limit itself is real — it is the reason images
    // are bright arcs and not infinitely thin infinitely long ones — but asin
    // already encodes it, and encodes it correctly.
    float dphi    = (abs(gLfBetaS) > srcAng)
                  ? asin(clamp(srcAng / max(abs(gLfBetaS), 1e-30), 0.0, 1.0))
                  : 3.14159265;
    // A BUDGET ON HOW FAR A SPRITE MAY BE STRETCHED — and it has to be spent by
    // shrinking the SOURCE, never by shrinking the footprint. Sizing the
    // footprint from a capped magnification while the fragment shader still maps
    // pixels through the TRUE one leaves every pixel inside the source disc, so
    // the sprite fills its whole square: dark red rectangles stacked over the
    // hole. Shrinking the source keeps the two consistent — the sprite draws a
    // smaller piece of its puff, correctly stretched, and the profile still runs
    // out exactly at the footprint edge.
    // Both budgets — the stretch limit and the fill-rate limit — are expressed
    // as one largest-allowed footprint, and BOTH are spent by shrinking the
    // source. Clamping gl_PointSize on its own afterwards is what put the boxes
    // back: a clamped footprint with an unclamped source leaves every pixel
    // inside the source disc again.
    // THE HAZE GETS ITS OWN, SMALLER ARC BUDGET.
    // A star core is a small crisp sprite: stretched, it draws the thin bright
    // streak the geodesic shows. The haze lobe is a wide SOFT glow standing in
    // for unresolved stars, and stretching it produces a long soft smear — so as
    // the budget rises the smears lengthen, overlap, and fill the DARK GAPS
    // between the streaks. That is the grey murk: measured as a diff between two
    // budgets, the streaks themselves are unchanged and it is the space between
    // them that brightens. Capping the haze keeps the gaps open, and it is also
    // where the fill cost is, because haze sprites are the big ones.
    float passCap  = (uCloudPass == 0) ? max(uLfHazeArc, 0.001) : 1.0;
    float pxCap    = uViewportH * uLfMaxSprite * passCap;    // largest sprite we will draw
    float maxHalfA = min(uLfMaxMu * srcAng,
                         pxCap / (uProj[1][1] * max(uViewportH, 1.0)));
    // ALWAYS DRAW THE WHOLE SOURCE. The budget below is spent by truncating the
    // IMAGE, never by shrinking the source: shrinking removes matter, and it
    // removed most of the dust from every arc — at the default budget a dust
    // puff was drawn at 42% of its radius, i.e. under a fifth of its area, so
    // the arcs came out blue-white while the geodesic shows them full of dust.
    // Lensing conserves surface brightness; the arc has to read exactly as dark
    // as the unlensed lane, and may only cover more sky.
    float srcUse   = srcAng;
    float radlA    = srcUse * gLfMuR;                        // across the arc
    // Bound the ANNULAR SECTOR, not a straight streak. The sector runs
    // +/- dphi in azimuth about the hole over radii thetaC +/- radlA, and the
    // sprite is centred on the arc at thetaC — so the square has to reach
    // thetaC*(1-cos dphi) back toward the hole and (thetaC+radlA)*sin dphi
    // across. Past a quarter turn the sector wraps the hole and the across term
    // saturates at the full radius. For a short arc this reduces to
    // max(radlA, thetaC*dphi), which is what the old sagitta form gave, so
    // nothing changes for the many sprites the lens barely bends.
    float cd       = cos(min(dphi, 3.14159265));
    float sd       = (dphi >= 1.5707963) ? 1.0 : sin(dphi);
    float dxA      = max(radlA, gLfThetaS * (1.0 - cd) + radlA);
    float dyA      = (gLfThetaS + radlA) * sd;
    float halfA    = max(dxA, dyA);
    // Final consistency: if the sagitta pushed the footprint over budget, shrink
    // the source to match. The image extent falls at least as fast as the source
    // does, so the profile still runs out inside the footprint.
    // Over budget: clip the arc rather than shrink the source. The fade at the
    // footprint edge (cloudFrag) softens the cut so it is not a hard rectangle.
    halfA = min(halfA, maxHalfA);
    // SIZE THE FOOTPRINT FROM THE MAP, NOT FROM THE CENTRE'S JACOBIAN.
    // Everything above estimates the image extent from the magnification at the
    // sprite's centre, and near the shadow that badly UNDERESTIMATES it: the
    // whole square then maps inside the source disc, nothing is discarded, and
    // the sprite draws as a hard-edged rectangle.
    //
    // Measure how much source the footprint actually reaches — radially with the
    // map itself (explicit, no solve), tangentially from the source's own radius
    // — and if it reaches less than the sprite holds, GROW the footprint to
    // cover it. Growing is what keeps the arc's content: shrinking the source
    // instead removes it, and a dust lane's arc came out with barely any dust in
    // it. Lensing conserves surface brightness, so the arc must read exactly as
    // dark as the unlensed lane; it may only cover more sky.
    {
        // ITERATED. One correction capped at 1.6x is not enough: near the
        // shadow the map compresses by orders of magnitude more than that, so
        // the footprint stays SMALLER than the source it is drawing — and a
        // footprint smaller than its own source never reaches the source-disc
        // test, so nothing is discarded and the sprite paints its whole square
        // with a slowly-varying sample. That is the block. The edge fade only
        // softens its border, which is why it reads as a BLURRY rectangle
        // rather than a hard one, and why no amount of extra fading removes it.
        // Four rounds of at most 4x reach 256x, which covers the near-shadow
        // range. Growing is the look-safe direction: it only ever makes an
        // under-covering sprite big enough to carve itself, and leaves every
        // sprite that already covered its source exactly as it was.
        for (int it = 0; it < 4; ++it) {
            float bEdge  = lfBeta(gLfThetaS + halfA, gLfGeom.x, gLfGeom.y, gLfGeom.z);
            float reachR = abs(bEdge - gLfBetaS);
            float reachT = abs(gLfBetaS) * (halfA / max(gLfThetaS, 1e-9));
            float reach  = max(min(reachR, reachT), 1e-30);
            if (reach >= srcUse) break;
            float grown = min(halfA * min(srcUse / reach, 4.0), maxHalfA);
            if (grown <= halfA * 1.0001) break;      // at the budget: cannot grow further
            halfA = grown;
        }
    }
    // Most of a bent image's square is empty: the image is an arc, thin across
    // and long around the hole. Every pixel of it lies between two angles from
    // the hole, those at which the map leaves the source's disc, so a pixel
    // outside them is dropped before the map is worked out for it (cloudFrag).
    // The edges are found with the map itself and then checked outward: if the
    // map turns back anywhere before the square ends, nothing is dropped.
    if (uLfCull != 0 && uLfCount == 1 && halfA * uProj[1][1] * max(uViewportH, 1.0) / lfTune > 12.0) {
      float mB  = 1.25 * srcUse + 4e-6;
      float rch = 1.45 * halfA;
      float mHi = mB, mLo = mB;
      // A source the fragment shader keeps only part of (a glow lobe thin
      // across a flat cloud, a dust puff drawn out into a rod) reaches less
      // far toward the hole and away from it than its disc does: two circles
      // and what lies between them, measured from the hole.
      if (uLfCull != 2 && vDustStr.z > 1.0 && (uCloudPass == 0 || uCloudPass == 3) && gLfHoleN.z < -0.05) {
        vec2  e   = vec2(vDustStr.x, -vDustStr.y);            // the sprite's own y runs down
        vec2  ax  = (uCloudPass == 0) ? vec2(-e.y, e.x) : e;
        float rr  = srcUse / vDustStr.z, hf = srcUse - rr;
        vec2  toS = gLfSrcS / uProj[1][1] - gLfHoleN.xy / -gLfHoleN.z;
        float ls  = length(toS);
        float far = max(length(toS + ax * hf), length(toS - ax * hf)) + rr - ls;
        float nr  = ls - max(length(toS + ax * clamp(dot(-toS, ax), -hf, hf)) - rr, 0.0);
        float mf  = 1.25 * clamp(far, 0.0, srcUse) + 4e-6, mn = 1.25 * clamp(nr, 0.0, srcUse) + 4e-6;
        if (gLfBetaS >= 0.0) { mHi = mf; mLo = mn; } else { mHi = mn; mLo = mf; }
      }
      float hiW = gLfBetaS + mHi, loW = gLfBetaS - mLo;
      float t1  = gLfThetaS + rch;
      if (t1 < 1.4 && lfBeta(t1, gLfGeom.x, gLfGeom.y, gLfGeom.z) > hiW) {
        float a = gLfThetaS, b = t1;
        for (int i = 0; i < 10; ++i) { float m = 0.5 * (a + b); if (lfBeta(m, gLfGeom.x, gLfGeom.y, gLfGeom.z) > hiW) b = m; else a = m; }
        bool ok = true;
        for (int k = 1; k <= 3; ++k) if (!(lfBeta(mix(b, t1, 0.25 * float(k)), gLfGeom.x, gLfGeom.y, gLfGeom.z) > hiW)) ok = false;
        if (ok) vLfSinRange.y = sin(b) * 1.0005 + 1e-7;
      }
      float t2 = max(gLfThetaS - rch, 1e-6);
      if (gLfThetaS < 1.4 && t2 < gLfThetaS && lfBeta(t2, gLfGeom.x, gLfGeom.y, gLfGeom.z) < loW) {
        float a = t2, b = gLfThetaS;
        for (int i = 0; i < 10; ++i) { float m = 0.5 * (a + b); if (lfBeta(m, gLfGeom.x, gLfGeom.y, gLfGeom.z) < loW) a = m; else b = m; }
        bool ok = true;
        for (int k = 1; k <= 3; ++k) if (!(lfBeta(mix(t2, a, 0.25 * float(k)), gLfGeom.x, gLfGeom.y, gLfGeom.z) < loW)) ok = false;
        if (ok) vLfSinRange.x = sin(a) * 0.9995 - 1e-7;
      }
    }
    gl_PointSize   = halfA * uProj[1][1] * max(uViewportH, 1.0) / lfTune;
    halfS          = srcUse * uProj[1][1];                   // what the frag clips against

  vLfSrcRad  = halfS;
    vLfSrcS    = gLfSrcS;
    vLfCenterS = gLfCenterS;
    vLfHalfS   = gl_PointSize / max(uViewportH, 1.0) * lfTune;
    vLfHoleN   = gLfHoleN;
    vLfGeom    = gLfGeom;
    vLfBetaS   = gLfBetaS;
  }
  // Arm Light: a star shines by how crowded its surroundings were measured to
  // be. An arm in a real galaxy is not where the stars are, it is where the
  // bright ones are, so a full disc can still show its arms. A cloud with no
  // crowding to speak of measures 1 everywhere and is not touched.
  vDistGain *= frontW;
  if (knot > 0.0 && uCloudPass == 1) vDistGain *= knot * max(uKnots, 1.0);
  if (uCloudPass == 1 && uHold > 0.0 && uHold < 1.0 && uChunkExtent <= 0.0) vDistGain *= uHold * uHold;   // (star points too, the real stars among them: see the glow)
  if (uGrainCopy > 0) vDistGain *= 0.6;
  // Sharp Points: star brightness is spread very unevenly, a few points
  // several times the rest and larger too. All are lifted a little, since
  // the hard centre they are drawn with (cloudFrag) holds less light.
  // The ones that stand out do so where the stars are crowded, so the
  // bright points gather in clumps along arms and lumps and the points
  // between are faint. None is removed.
  if (uPointSharp > 0.0 && uCloudPass == 1 && uExplicit == 0 && knot <= 0.0) {
    float pw = pow(hash11(id * 7.7 + 1.3), 8.0);
    if (frozen) pw *= mix(0.2, 1.0, smoothstep(-0.1, 0.6, mod(aHashPos.w, 4.0) - 1.0));
    vDistGain    *= mix(1.0, mix(1.3, 12.0, pw), uPointSharp);
    gl_PointSize *= mix(1.0, mix(1.0, 1.7, pw), uPointSharp);
  }
  if (knotPink && knot > 0.0 && uCloudPass == 1) gl_PointSize *= 1.3;   // a pink knot is a small glowing cloud, not a point
  // Core Glow: the middle of a galaxy is a smooth, blown-out gold-white, the
  // old stars of the bulge packed too tight to tell apart.
  bool bulgeChosen = false;
  if (uCoreGlow > 0.0 && uExplicit == 0 && frozen && uCloudPass != 3 && uCloudPass != 4) {
    float cw = (1.0 - smoothstep(0.03, 0.16, length(idPos) / max(uCloudRms, 1e-20))) * uCoreGlow;
    // Mostly colour. The exposure meters the brightest region in the frame,
    // and a core much brighter than it was pulls the whole picture down.
    vUnresGain *= 1.0 + 0.25 * cw;
    // Its glow is also spread wider, the same light over more of the picture.
    // Piled into a point, the middle passed for one bright star and threw
    // rays across the galaxy.
    float lum = max(vColor.r, max(vColor.g, vColor.b));
    vColor = mix(vColor, vec3(1.0, 0.80, 0.52) * lum, min(0.6 * cw, 1.0));
    if (uCloudPass == 0) {
      float wd = 1.0 + 0.9 * min(cw, 1.0);
      // The bulge. The old stars of a galaxy's middle are not a bright dot
      // but a wide soft ball of light that fills its inner third and fades
      // out slowly. One star in four out to there throws a glow several
      // times wider than its own, in the bulge's cream, and carries twice
      // its light: a few big soft sprites, so the cost stays small.
      // It is a ball, not a layer: the part of it on the camera's side of
      // the dust shines over the dust. So its glow is split, some drawn with
      // the rest of the glow and some drawn again after the dust (uBulgeSel
      // 1), and the lanes near the middle show through a veil of light, as
      // they do in a photograph. Seen along a flat cloud's disc the lane is
      // in front of nearly all of it, and little is drawn over.
      float bw = (1.0 - smoothstep(0.10, 0.50, length(idPos) / max(uCloudRms, 1e-20))) * min(uCoreGlow, 1.0);
      if (uDustCopy == 0 && bw > 0.0 && hash11(id * 3.3 + 9.1) < 0.25) {
        bulgeChosen = true;
        vec3  bd    = center + offset;
        float bo    = abs(dot(bd / max(length(bd), 1e-20), uCloudRot * uDustAxis));
        float over  = 0.5 * mix(1.0, mix(0.2, 1.0, smoothstep(0.08, 0.45, bo)), 1.0 - uDustAxisQ);
        wd          = max(wd, mix(1.0, 4.0, bw));
        vUnresGain *= mix(1.0, 3.0, bw) * ((uBulgeSel == 1) ? over : 1.0 - over);
        vColor      = mix(vColor, vec3(1.0, 0.86, 0.64) * lum, 0.6 * bw);
      }
      gl_PointSize *= wd;
      vUnresGain   /= wd * wd;
    }
  }
  if (uCloudPass == 0 && uBulgeSel == 1 && !bulgeChosen) gl_PointSize = 0.0;   // that draw holds the bulge only
  // Populations, for the glow: the smooth light of a galaxy is gold where its
  // old stars are, in the middle, and a cool blue-white out in the disc. Left
  // to the stars' own colours it averaged red and blue ones into mauve. The
  // blue is only for a flat cloud: a round one has no young disc.
  if (uCloudPass == 0 && uPopColour > 0.0 && uExplicit == 0) {
    float outer = smoothstep(0.12, 0.45, length(idPos) / max(uCloudRms, 1e-20));
    vec3  tgt   = mix(vec3(1.0, 0.84, 0.60), vec3(0.80, 0.87, 1.0), outer);
    float amt   = uPopColour * mix(1.0, 1.0 - uDustAxisQ, outer);
    float lum   = max(vColor.r, max(vColor.g, vColor.b));
    vColor = mix(vColor, tgt * lum, clamp(amt, 0.0, 1.0));
  }
  // Glow seen from among the stars. A lobe is a fixed size on screen, which
  // is right while many land on each other: from outside, a whole galaxy's
  // worth pile into one smooth light. Among the stars, or zoomed far in, the
  // near ones are spread across the view and each lobe stands alone as a
  // pale round stain. So a lobe is at least as wide as it takes for the
  // stars at its own depth to overlap, with the same light spread over the
  // larger area. Stars at depth d fill a cone as d^3, so that width goes as
  // (spacing / d)^1.5; far off it is under the lobe's own size and nothing
  // changes, which is every galaxy seen from outside.
  if (uCloudPass == 0 && uHazeGap.x > 0.0 && uHazeGap.y > 0.0 && uExplicit == 0 && uChunkExtent <= 0.0 &&
      gl_PointSize > 0.0 && gl_Position.w > 1e-20) {
    float g    = uHazeGap.x / gl_Position.w;
    float need = uHazeGap.y * 2.0 * g * sqrt(g) * uProj[1][1] * uViewportH * 0.5 * ps;
    // Only from among the cloud's stars (or zoomed in as far): seen whole
    // from outside, the separate puffs of its outer arms are its look.
    need = mix(need, 0.0, smoothstep(0.0, 0.5, uDepthOut));
    if (need > gl_PointSize) {
      float k = gl_PointSize / need;
      vUnresGain  *= k * k;
      // No wider than a quarter of the view; past that it only fades, and one
      // with next to no light left is not drawn at all.
      gl_PointSize = (k * k < 0.003) ? 0.0 : min(need, 0.25 * uViewportH * ps);
    }
  }
  // Join Glow: a copy is fainter than the puff it links, there is none where
  // the cloud is round, and none in the middle, which is smooth already.
  // The puff itself gives up some of its light to them, so the more evenly
  // the glow is spread the less of it sits in separate blobs.
  if (uCloudPass == 0 && uGlowJoin > 0.0) {
    float gj = uGlowJoin * (1.0 - uDustAxisQ) * smoothstep(0.10, 0.30, length(idPos) / max(uCloudRms, 1e-20));
    if (!frozen || uExplicit != 0) gj = 0.0;
    if (uDustCopy > 0) {
      vUnresGain *= gj * 0.61;
      if (gj <= 0.01) gl_PointSize = 0.0;
    } else {
      vUnresGain *= 1.0 - 0.45 * gj;
    }
  } else if (uDustCopy > 0 && uCloudPass == 0) {
    gl_PointSize = 0.0;
  }
  // The glow pyramid: this lobe goes to the copy of the picture where it is
  // uPyr.x to twice that many pixels wide. The split is a little different
  // for every star, so no line where lobes change copy crosses the cloud.
  if (uPyr.x > 0.0 && uCloudPass == 0 && gl_PointSize > 0.0) {
    float sz  = gl_PointSize;
    vec2  px0 = (gl_Position.xy / gl_Position.w * 0.5 + 0.5) * uPyrBase.xy;
    if (gl_Position.w <= 0.0 || any(lessThan(px0 + 0.5 * sz, vec2(0.0))) || any(greaterThan(px0 - 0.5 * sz, uPyrBase.xy))) {
      gl_Position = vec4(2.0, 2.0, 2.0, 1.0); gl_PointSize = 0.0;
    } else {
      vPyrClip   = vec4(0.0, 0.0, uPyrBase.xy);
      float thin = ((gPyrThin > 0.0) ? min(gPyrThin, sz) : sz) / max(vDustStr.z, 1.0);       // a lobe squeezed across a flat cloud's plane: by its thin side
      int   k    = clamp(int(floor(log2(max(thin, 1e-6) / uPyr.x) + 0.5 * (hash11(float(bVertexId) * 4.3 + 2.9) - 0.5))), 0, int(uPyr.y));
      if (k > 0) {
        float zs = clamp(gl_Position.z / gl_Position.w, 0.0, 1.0);
        vec2  lo = vec2(0.5), hi = uPyrBase.xy - 0.5;
        float zo = textureLod(uPyrDepth, clamp(px0, lo, hi) / uPyrBase.zw, 0.0).r;
        zo = max(zo, textureLod(uPyrDepth, clamp(px0 + vec2( 0.3,  0.3) * sz, lo, hi) / uPyrBase.zw, 0.0).r);
        zo = max(zo, textureLod(uPyrDepth, clamp(px0 + vec2(-0.3,  0.3) * sz, lo, hi) / uPyrBase.zw, 0.0).r);
        zo = max(zo, textureLod(uPyrDepth, clamp(px0 + vec2( 0.3, -0.3) * sz, lo, hi) / uPyrBase.zw, 0.0).r);
        zo = max(zo, textureLod(uPyrDepth, clamp(px0 + vec2(-0.3, -0.3) * sz, lo, hi) / uPyrBase.zw, 0.0).r);
        vec4  r  = uPyrRect[2 * (k - 1) + ((zo > 0.0 && zs >= zo) ? 1 : 0)];
        float sc = exp2(-float(k));
        px0          = r.xy + px0 * sc;
        gl_PointSize = sz * sc;
        vPyrClip     = vec4(r.xy, r.xy + r.zw);
        vPyrSc       = 1.0 / sc;
      }
      gl_Position.xy = (px0 / uPyrBase.zw * 2.0 - 1.0) * gl_Position.w;
    }
  }
  if (uArmLight > 0.0 && uExplicit == 0) {
    // The light of an arm sits past the lane on its inner flank, not on it:
    // the flank keeps less of the lift and the body beyond it gets more.
    float al = clamp(1.0 + 1.6 * armRaw * uArmLight * (1.0 - 0.75 * armOuter)
                         * mix(1.3, 0.4, clamp(armEdge * 2.5, 0.0, 1.0)), 0.35, 2.6);
    vDistGain  *= al;
    vUnresGain *= al;
  }
  // Dust swallows the knots it covers. A knot is drawn over the dust by
  // decree, not because it stands in front of it, so each reads how much of
  // this cloud's dust lies at its own spot on screen and dims by that. Beside
  // a lane it keeps all its light; inside one it goes out. A star that really
  // stands in front of the dust is left alone.
  if (uDustMapOn != 0 && uCloudPass == 1 && gl_PointSize > 0.0 && gl_Position.w > 1e-6) {
    vec2  uv = (gl_Position.xy / gl_Position.w * 0.5 + 0.5) * uDustMapScale;
    float dd = textureLod(uDustMap, uv, 0.0).r;
    // 2 = the map is the dust as drawn, what it lets through: red is dimmed
    // by exp(-depth) and nothing else, so the depth is read back from it.
    if (uDustMapOn == 2) dd = -log(max(dd, 1e-5)) / max(uDustStrength * uDustDepth, 1e-6);
    if (!(uFrontSel == 2 && knot <= 0.0))
      vDistGain *= mix(1.0, exp(-uDustHide * dd), 1.0 - uDustAxisQ);
  }
  // A long bent image goes to the list and is drawn as a strip afterwards.
  if (uArcStage == 1 && vLfSrcRad > 0.0 && gl_PointSize * gl_PointSize > uArcMinPx && gl_Position.w > 0.0) {
    ArcFrame f;
    if (arcFrame(gl_PointSize, f) && arcSaves(gl_PointSize, f) > uArcMinPx) {
      int slot = int(atomicAdd(arcCount, 1u));
      if (slot < uArcCap) { arcStore(slot); gl_Position = vec4(2.0, 2.0, 2.0, 1.0); gl_PointSize = 0.0; }
    }
  }
}
