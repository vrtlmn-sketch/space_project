#pragma once
#include <functional>
#include <cstdlib>
#include <vector>
#include <cmath>
#include <algorithm>
#include "mathStructs.h"
#include "rayTracerObject.h"
#include "physicsObjectStructure.h"
#include "cloudParticle.h"
#include "universeGen.h"
#include "cloudLook.h"


enum class MeshType{
  sphere,
  plane,
  line,
  cloud,
  grid
};

// R = Rz·Ry·Rx (row-major) from Euler degrees, in double — the shared cloud
// rotation convention, precision-safe for chunk centres at universe scale.
void EulerDegToMat3d(const vec3& deg, double R[9]);

// ── Floating camera origin ───────────────────────────────────────────────────
// A double at 2.6e15 AU has an ULP of 0.5 AU: a camera stored as ONE absolute
// double cannot move in smaller steps there (visible stepping/jitter near
// galaxies, blocky gizmos). The camera position is therefore split into
// anchor + local: `cameraTranslate` carries only the SMALL local part at full
// precision, and this anchor holds the large part. Every world→camera
// difference must be computed as (pos - anchor) + cameraTranslate — pos-anchor
// is exact for anything near the camera. The Renderer owns the value; it is
// mirrored here so RenderedObject code can reach it without signature churn.
extern double gCamAnchor[3];
// Row-major view rotation in DOUBLE, mirroring the Renderer's float camMatrix.
// At extreme zoom the float view rotation applied to a huge camera-relative
// centre (~1e8..1e12 AU) loses ~10 AU to cancellation, and as the orientation
// interpolates on playback that error wanders — the deep-zoom "random offset
// per frame". Objects use this to compute the view-space centre in double on
// the CPU (see RenderedObject::uploadViewCentre), passing only the small,
// precise transverse part to the shader. Set by the Renderer each time the
// camera matrix is finalised.
extern double gViewRotD[9];
// The sky picture (Renderer::Sky): how renderCloud treats its small soft
// layers. 0 = drawn as always; 1 = ONLY they are drawn, and each is handed to
// gSkyStore instead of being laid over the scene; 2 = they are not drawn but
// filled by gSkyFill from pictures made earlier. Layers: 0 glow and gas,
// 1 dust, 2 the gas drawn over the dust.
// PERF=1: where a frame goes. PerfMark charges the time since the last mark
// to a name; PerfScope times a block inside that (shown indented). Each one
// waits for the GPU to finish, so the numbers are whole costs, not just the
// time taken to hand the work over. Averages are printed every 60 frames.
extern bool gPerf;
void PerfMark(const char* name);
void PerfFrame();
struct PerfCpu { const char* name; double t0; explicit PerfCpu(const char* n); ~PerfCpu(); };   // the same without waiting for the GPU
struct PerfScope { const char* name; double t0; explicit PerfScope(const char* n); ~PerfScope(); };
extern int gSkyMode;
extern int gSkyPart, gSkyParts;   // a sky tile is made over gSkyParts frames: this one draws share gSkyPart of the sprites
extern std::function<void(int layer, int w, int h)> gSkyStore;
extern std::function<void(int layer, int w, int h)> gSkyFill;
extern bool   gSoftTimeOn;   // this pass: time the soft layers on the GPU (the main live view)
extern double gSoftMs;       // what they cost in the last frame read back, ms
void SoftTimeFrameEnd();
extern bool gSkySeed;
extern double gSkySeedCam[3];
extern bool gSoftTurnRest;
extern int  gCardGlowPart, gCardGlowParts;
extern bool gCardGlowOnly;
extern bool gCloudSoftOnly;   // glow, gas and dust and no star points (a cluster card's pictures)
extern bool gCloudPointsOnly; // star points and none of the soft layers (a cluster whose card holds those)
extern bool gCloudDustOnly;   // with gSkyMode 2: the layers filled from the sky picture are the first whole picture of an in-turns run
extern bool gSkyBakeBroken;   // a tile being made over several frames lost what its earlier shares drew

// Black-hole occlusion cull for the cloud pass (set by the renderer when a hole is
// lensing): particles behind the hole and inside its silhouette are discarded, so
// the galaxy sorts around the hole instead of drawing over it.
// Depth-continuous lensing shell: the image remap treats its sources as at
// infinity, which is only honest for matter FAR behind the hole. The two-pass
// split therefore sits at gLensBHSplitDist (~4x the hole distance); everything
// nearer draws as particles with the depth-correct displacement
// thetaE^2(d) = thetaE^2(inf) * (d-D)/d — zero in front, growing smoothly
// behind, meeting the remap's strength at the split. Matter whose primary
// image would form inside the photon sphere (gLensBHShadowR) is swallowed.
extern float  gLensSizeRefRel[3], gLensSizeRefFy, gLensSizeRefH;   // shadow (photon-capture) radius, aspect-corrected NDC
// Cosmetic single-image thin-lens bend of the FRONT particles (front pass only),
// so they agree with the lensed background. The realism comes from the baked cube.

// ── Forward lens (src/shaders/lens_forward.glsl, src/lensForward.cpp) ────────
// The state the per-source lens map needs. Every one of these is derived from
// the holes alone — there is deliberately nothing here describing the SCENE (no
// disc plane, no dominant cloud, no split distance), which is what makes the map
// behave the same in a flat galaxy, a spherical one, two colliding ones, or
// empty space.
extern int    gLfCount;          // resolvable holes; 0 = the map is skipped entirely
extern float  gSoftScaleL, gSoftPuffMin, gSoftEdgeMin;
extern bool   gSoftFade;
extern bool   gSoftDustFresh;   // dust is drawn whole every frame, never in turns
extern double gSoftDustMs;      // its part of gSoftMs
extern int    gSoftTurns;        // soft layers in turns: how many frames a cloud's glow and dust are spread over (1 = all every frame)
extern long   gSoftTurnFrame;    // counts frames for it
extern double gLfNearestAll;     // distance to the nearest hole worth bending for, in view or not (0 = none)
extern double gLfAllKey;         // changes when any such hole moves or is added or taken away
extern float  gLfHoleDirV[4 * 3];// unit camera->hole, VIEW axes  (for the image geometry)
extern float  gLfHoleDirW[4 * 3];// unit camera->hole, WORLD axes (for the per-particle delta)
extern float  gLfHoleDist[4];    // Dl, AU
extern float  gLfHoleRs[4];      // rs, AU
extern double gLfHoleRelD[4][3]; // camera-relative hole position, DOUBLE — delta0 is computed
                                 // from this per object, because (axial distance - Dl) in
                                 // float32 at 1e6 AU leaves nothing of the near-hole term
extern float  gLfFy;             // uProj[1][1]: screen space is tan-space times this
extern float  gLfPxPerRad;       // pixels per radian: the "too small to matter" gate
extern float  gLfMaxMu;          // stretch cap (fill-rate guard)
extern float  gLfMaxSprite;      // largest lensed sprite, fraction of viewport height
extern float  gLfTuneScale;      // the buffer-to-view pixel ratio the lens look was tuned at (see cloudVert)
// Render height the sprite sizes are calibrated at (0 = absolute pixels, the
// old behaviour). Global for the same reason gLf* are: every cloud draw needs
// it and it is a property of the FRAME, not of an object.
extern float  gSpriteRefHeight;
extern float  gStreakView[3];      // star streaks: the camera's travel over the shutter, view space, AU (zero = off)
extern float  gLfHazeArc;        // haze pass's share of the arc budget
extern unsigned gLfLutTex;       // RG32F deflection table, built by lensfwd::DeflectionLutRG()

// Uploads the whole lens block for `program`, including this object's own
// delta0 for each hole, computed in double from its camera-relative centre.
// Starfield chunks call it again per chunk with the CHUNK's centre, because
// that is what the vertex shader offsets from.
void uploadLensForwardUniforms(unsigned program, double cx, double cy, double cz);

extern float  gFarGalaxyStops; // Distant Galaxies (stops): extra light for a galaxy too small to resolve
extern float  gLightHold;       // Hold Look With Distance: a cloud small in the view keeps the light to the pixel it has close (0 = off)
extern float  gNearGalaxyStops; // Nearby Galaxies (stops): a universe galaxy that is a small disc, not a dot and not yet large
extern float  gNearGalaxyViewH;
extern float  gRealStarStops;  // Real Stars (stops): extra apparent brightness for hosted real stars
extern double gGalaxyVoid;   // 0 inside a galaxy, 1 out in the open (see NearGalaxyLift)

class RenderedObject {
  friend class CloudObject;  // CloudObject needs direct access for GPU readback
public:
  // Adaptive clip planes, set once per frame by the renderer. True-scale
  // planets need a tiny near plane up close; the galactic backdrop needs a
  // huge far plane. Depth precision concentrates near the near plane, and
  // nothing overlaps at galactic distance, so the extreme ratio is safe.
  static float sZNear;
  static float sZFar;
private:
  int horizontalSubdivisions{};
  int verticalSubdivisions{};
  int Polycount{};
  float radius{};
  float diameter{};
  float verticalStep{};
  int bufferSize{};
  bool hasBeenRendered{};
  GLuint vertexShader{};
  GLuint fragmentShader{};
  GLuint program{};//shader program — SHARED, cached per shader-file pair
  unsigned int cameraTranslateUniform{};
  unsigned int pointCountUniform{};
  unsigned int objectCoordinateUniform{};
  unsigned int objectCountUniform{};
  unsigned int viewRotUniform{};
  unsigned int resolutionUniform{};
  unsigned int temperatureUniform{};
  unsigned int renderModeUniform{};
  // adaptive grid uniforms (gridVert/gridShader)
  unsigned int gridScaleUniform{};
  unsigned int gridAlphaUniform{};
  unsigned int gridExtentUniform{};
  // per-object-type lighting uniforms (planet shader)
  unsigned int lightCountUniform{};
  unsigned int lightPositionsUniform{};
  unsigned int lightColorsUniform{};
  unsigned int planetColorUniform{};
  unsigned int hasTextureUniform{};
  unsigned int textureSamplerUniform{};

  // texture
  GLuint textureID{0};
  bool   hasTexture{false};
  // normal map (tangent-space; perturbs the lit normal in the raster shader)
  GLuint normalMapID{0};
  bool   hasNormalMap{false};
  unsigned int normalMapUniform{};
  unsigned int hasNormalMapUniform{};
  unsigned int normalStrengthUniform{};
  // night-lights map (emissive on the planet's dark side)
  GLuint nightMapID{0};
  bool   hasNightMap{false};
  unsigned int nightMapUniform{};
  unsigned int hasNightMapUniform{};
  unsigned int nightStrengthUniform{};
  unsigned int realisticUniform{};   // uRealistic: 0 = nav look, 1 = HDR PBR (Cinematic Performant)

  //rendering stuff
  unsigned int vao{};
  unsigned int vbo{};
  unsigned int relVbo{};                 // cloud: per-frame camera-relative positions (large-world precision)
  unsigned int rimVbo{};                 // cloud: per-particle world-lit rim factor (attribute 2)
  size_t rimVboCount{0};                 // floats currently stored in rimVbo (must be >= bufferSize before a draw)
  std::vector<float> rimFactors{};       // CPU-side rim factors (regenerated periodically)
  std::vector<float> dustLightRGB{};     // per-particle transmitted starlight (3 floats each)
  std::vector<float> dustLightDir{};     // per-particle unit direction TOWARD the light
  unsigned long long dustLightKey{0};    // light-params fingerprint → relight only when stale
  unsigned long long dustPlaceKey{0};    // placement fingerprint → rebuild lane/grid only when stale
  std::vector<float> dustLaneCache{};    // per-particle lane value (placement stage)
  std::vector<float> dustGridCache{};    // 48^3 optical-density grid (placement stage)
  std::vector<float> lightGridCache{};   // 48^3 RGB starlight field (the 3D 'light texture')
  float dustBakeLo[3]{0,0,0}, dustBakeExt[3]{1,1,1}, dustBakeCore[3]{0,0,0};
  float dustBakeInv{1.0f}, dustBakeCellW{1.0f}, dustBakeR0{1.0f}, dustBakeLightInv{1.0f};
  int  dustLightCounter{0};              // periodic refresh while the sim moves particles
  // Rim factors re-bake when positions CHANGED (cloudGpuDirty), never on a
  // clock: the old every-30-draws throttle held the dust edge lighting for 30
  // frames then jumped it, twice a second, all through a physics run. A static
  // cloud still bakes exactly once. Under motion each star's factor is blended
  // toward the new bake over a few frames, so a star crossing a grid cell
  // (nearest-cell lookup, hard f^3) fades instead of popping. Converges to the
  // same value it used to hold, so the still look is unchanged.
  static constexpr float kRimBlend = 1.0f / 6.0f;
  std::vector<float> rimTargets{};       // last bake's exact values; blending continues toward them after motion stops
  bool rimConverged{true};
  bool cloudGpuDirty{true};              // positions changed → re-upload (else the VBO is static)
  unsigned positionsVersion{1};          // counts those re-uploads: what was worked out from the points holds while this is unchanged and cloudGpuDirty is false
  // True once setupRender has cached this object's uniform locations for the
  // current program. hasBeenRendered alone is NOT that: BuildGalaxyStarfield
  // sets it true, so a galaxy the LOD ladder rebuilt BEFORE its first draw
  // skipped setupRender entirely — all cached locations stayed 0 and its
  // uploadTemperature/uploadRenderMode wrote to the wrong uniform forever.
  bool uniformsCached{false};
  // Cloud-local bounding radius (max |p|), refreshed on every VBO upload. Used
  // to cap the haze lobe by the cloud's own projected size — the same fix the
  // chunk path got — so a distant float cloud stops rendering as a bloated ball.
  float cloudBoundRadius{0.0f};
  // 2x RMS radius, same measure boundsEstimate uses, refreshed alongside it.
  float cloudRmsRadius{0.0f};

  // A star's IDENTITY — colour, magnitude, resolved/haze, hot/gas, its dust
  // lane sample — is hashed from a position. Hashing the LIVE position re-rolls
  // every moving star each physics step (a hash is not noise: a 0.1%-of-radius
  // move wraps it completely), which is the flicker. So the particle path
  // hashes on a FROZEN copy of the position and a frozen scale, both captured
  // when the particle SET is defined (load / generate / promote) and never
  // touched by a physics step or a timeline restore. Static scenes are
  // bit-identical: frozen == live whenever nothing has moved.
  // Chunked starfields keep hashing on aLocal — their stars never move and a
  // star must keep its colour across LOD rungs, which a position hash gives.
  unsigned int hashVbo{0};
  bool         hashDirty{true};      // particle set redefined → recapture
public:
  float cloudBound() const { return cloudBoundRadius; }   // furthest particle from the cloud's origin
  int          collisionPart{-1};    // which of the two colliding planets (collision.cpp); -1 = neither
  unsigned int collisionSteps{0};    // the recorded step it is shown at
  bool  drawnOnce()  const { return hasBeenRendered; }
  struct IdentityPrep { std::vector<float> ident; std::vector<float> spacing; float structure{1.0f}; float rms{0.0f}; float axis[4]{0, 0, 1, 1}; };
private:
  // Dust once the stars have moved (cloudVert, uDustLive). Two ANCHORS, each
  // a per-star measurement taken at a set frame: xyz = how the star's
  // neighbours have been drawn out, w = its crowding and how scattered they
  // are. CloudObject::updateLiveDust owns the schedule and the numbers; this
  // holds the buffers.
  unsigned int anchorVbo[2]{0, 0};
  std::vector<float> anchorBuf[2];   // CPU copy, only once a cloud has been stepped
  bool         anchorSend[2]{false, false};
  float        anchorStruct[2]{1.0f, 1.0f};
  std::vector<float> frozenCrowd;    // the frozen identity's crowding, to start an anchor from
  unsigned     identityGen{0};       // counts the freezes
  bool         movedSinceFreeze{false};
  bool         rescaled{false};      // the points sent next differ in size only
  bool         dustLive{false};
  float        dustMix{0.0f};        // share of the second anchor
  float        dustWide{1.8f};       // how much wider a patch whose stars have scattered is drawn
  float        dustLong{2.5f};       // how many times longer than wide a puff drawn out by the rotation may get
  float        frozenStructure{1.0f};
  bool         identSmooth{false};   // buildFrozenIdentity reads its plane grids between cells (anchors only)
  float        hashScale{0.0f};      // frozen ownDustInfluence for the hash + dust lane

  unsigned int ssboParticles{};
  unsigned int ssboObjects{};

  std::vector<float> UVObjectMeshBuffer{};
  // Free-object mesh cached at unit bounding radius (pos3+normal3+uv2 stride);
  // rescaled into UVObjectMeshBuffer by SetFreeMeshRadius without reparsing.
  std::vector<float> freeUnitBuffer{};
  bool freeMesh{false};
  bool bvhDue{false};                // a mesh made from a radius map: its tree is built when the ray tracer first asks (5 to 8 ms, and the plain view never reads it)
  // BVH over the UNIT mesh, built once on load. bvhTris is triangle-reordered
  // to match leaf ranges; the shader transforms the ray into unit space.
  std::vector<RtTri>   bvhTris{};
  std::vector<BVHNode> bvhNodes{};
  void BuildBVH();
  std::vector<vec3>  linePoints{};
  std::vector<CloudParticle> cloudParticles;
  std::vector<PhysicsObjectStructure> gridPoints;
public:
  // ── Starfield: millions of stars, drawn as culled chunks ───────────────────
  // Positions live in the VBO as int16 RELATIVE TO THEIR CHUNK, so 8M stars fit
  // in 49 MB and stay precise. Each chunk is culled and level-of-detailed on
  // its own, which is what keeps the drawn count near the budget.
  struct StarChunk {
    dvec3 center;    // cloud-local centre (AU) — DOUBLE: at universe scale a
                     // float resolves to ~1e8 AU, coarser than a whole galaxy
    float extent;    // half-size the int16s are normalised against
    int   first;     // first vertex in the shared VBO
    int   count;     // stars in this chunk
    int   drawn{0};  // decided per frame by the LOD budget
  };
  std::vector<StarChunk> starChunks{};
  bool  isStarfield{false};
  int   starBudget{80000};   // max points drawn per frame across all chunks
  // ── Dynamic star density ──
  // A generated galaxy is a pure function of its seed, so a dense version can be
  // regenerated on demand instead of stored. Keeping the descriptor is what makes
  // that possible; it used to be discarded once the stars were built.
  GalaxyDesc galaxyDesc{};
  bool  isGalaxy{false};       // built by BuildGalaxyStarfield, so regenerable
  float galaxyChunkExtent{0.0f};   // its stand-in's half-size, remembered while it is real particles (the promotion choice)
  // A galaxy HAS galaxyFullStars stars — that is what the user asked for and what
  // the UI reports. galaxyStarCount is only how many are currently built: an LOD
  // stand-in, never larger than full, chosen from screen coverage alone. The user
  // never sets it.
  int   galaxyFullStars{0};
  int   galaxyStarCount{0};
  // >0 overrides the renderer's global star budget for this object alone. A
  // galaxy regenerated at 300k stars would otherwise still draw only 80k.
  int   starBudgetOverride{0};
  int   lastDrawnStars{0};   // reported in the UI
  int   lastVisibleChunks{0};
  void  LoadStarfield(const std::string& indexPath);
  // Build a starfield in memory from a procedural universe seed. One chunk per
  // galaxy: compact, so each galaxy becomes the culling and LOD unit for free.
  void  BuildProceduralUniverse(const struct UniverseParams& p);
  // One galaxy as its own starfield, in galaxy-LOCAL coordinates. The owning
  // cloud carries the (double) universe position, so chunk centres stay small
  // and float-safe no matter how far out the galaxy sits.
  void  BuildGalaxyStarfield(const struct GalaxyDesc& d, int starCount);
  // Rebuild the chunked render cache FROM cloudParticles (identical int16
  // single-chunk layout). Used when a promoted/simulated galaxy demotes: the
  // particles stay — they are the object's identity — this only swaps the
  // render representation back to the cheap culled/budgeted one.
  void  BuildStarfieldFromParticles();
  // Everything that is a length made k times as long, every star staying who
  // it is; speeds by vk.
  void  Rescale(float k, float vk);
  // Delete the cloud's VAO/VBO/rim/SSBO set so the next builder (setupRender
  // or BuildStarfieldFromParticles) recreates a clean, layout-consistent one.
  void  releaseCloudGlObjects();
  void  drawStarfieldChunks(const float viewRot[9], float fovDeg, int fbWidth, int fbHeight,
                            const double cameraTranslate[3]);
  // ── Far galaxies: skipped when off screen, batched when tiny ───────────────
  // A universe is thousands of single-chunk galaxies, nearly all of them either
  // off screen or a pixel or two across. Each used to pay for a full renderCloud
  // (uniform uploads, four passes, four draw calls) to draw eight points or
  // nothing. probeFarGalaxy decides per galaxy, BEFORE any GL work:
  //   Skipped — far away and outside the view by more than the largest sprite
  //             could reach, so no pass could have put a pixel on screen.
  //   Batched — on screen but small enough to draw from its first
  //             kFarBatchStars stars: its points and per-galaxy values are
  //             appended to the caller's batch, which renderFarGalaxyBatch
  //             draws in one call per pass (same points, same shader).
  //   Normal  — everything else, including every galaxy you are near.
  static constexpr int kFarBatchStars = 64;
  struct FarGalaxyRecord { float c0[4], r0[4], r1[4], r2[4], v0[4], d0[4], d1[4], l0[4]; };
  struct FarGalaxyVert   { short x, y, z; unsigned short vid; unsigned int gal; };
  enum class FarGalaxyResult { Normal, Skipped, Batched };
  struct FarBake { double cx, cy, cz; float r; int n, cap; };   // see the kept far field, below
  FarGalaxyResult probeFarGalaxy(const float viewRot[9], float fovDeg, int fbWidth, int fbHeight,
                                 const double cameraTranslate[3], float farFalloff,
                                 float dustInfluenceFallback, float spriteReach,
                                 bool allowSkip, bool allowBatch,
                                 std::vector<FarGalaxyRecord>& recs,
                                 std::vector<FarGalaxyVert>& verts,
                                 FarBake* bake = nullptr);
  // ── The far field, kept between frames (Renderer::farCache) ───────────────
  // With `bake` given, probeFarGalaxy takes the galaxy as if the camera were
  // looking straight at it, whether or not it is in view, and reports where
  // it is: its record and points then stay good until the camera has moved a
  // real share of the way to it. Each frame only the camera-relative parts
  // of the records are redone (updateFarCacheRecords).
  static void updateFarCacheRecords(std::vector<FarGalaxyRecord>& recs, const std::vector<dvec3>& centres,
                                    const double cameraTranslate[3]);
  int          farEntry[2]{0, 0};   // and its place in it
  unsigned int farGen[2]{0, 0};     // the bake of each kept far field this galaxy is in (0 = none)
  int          farBakedN{0}, farBakedCap{0};   // the points it went in with, and the most its size allowed
  bool         cardWantsReal{false}; // asks to be real particles for a frame so its card can be drawn (main: the promotion pass)
  bool         cardHold{false};      // with cardWantsReal: a redraw of its card is part way through, it goes first
  bool         cardSplit{false};     // set by its cloud: a cluster inside a galaxy, whose card is laid on in the two phases
  bool         cardDustDue{false};   // its split card's light is down: the dust part goes on in the dust loop
  bool         cardRealShown{false}; // its card is what is on screen: the stand-in under it need not be refined
  float        cardMix[2]{-1.0f, -1.0f};   // per live view: how much of what shows is the card (0 = the live galaxy), eased across the switch
  unsigned long long cardMixAt[2]{0, 0};   // the frame it was last stepped
  float        cardLiveGain{1.0f};   // this frame: the live galaxy's light and dust, the rest being its card fading out or in
  bool         skySeed{false};      // ...and this frame they start an in-turns run (gSkySeed)
  bool         skyShow{false};      // this frame its soft layers come from the sky picture (set in the light phase, read in the dust phase)
  bool         cardOk{false};       // set by its cloud: nothing but the camera changes how it looks
  bool         farFreezable{false}; // set by its cloud: nothing moves it between frames
  // Called on any one batched galaxy (they share the program and every
  // scene-wide setting). drawLight / drawDust mirror the two cloud phases.
  void  renderFarGalaxyBatch(const std::vector<FarGalaxyRecord>& recs,
                             const std::vector<FarGalaxyVert>& verts,
                             const double cameraTranslate[3], const float viewRot[9],
                             float fovDeg, int fbWidth, int fbHeight,
                             bool nav = false, int cacheSlot = -1, bool uploadVerts = true,
                             const std::vector<int>* firsts = nullptr, const std::vector<int>* counts = nullptr);
  void  uploadDustInfluenceOnly(float influence);
  void  cacheAppearance(float kelvin, int mode) { cachedTemperature = kelvin; cachedRenderMode = mode; }
  std::vector<short> farPrefix;      // the chunk's first stars (int16 xyz), kept for the batch
  bool  cloudFarHandled{false};      // skipped or batched this pass: no light, no dust draw of its own
  MeshType meshType{MeshType::sphere};
  dvec3 coordinates;  // world position (double: galactic coords need it)
  vec3  rotationDeg{0.0f, 0.0f, 0.0f};  // object orientation (Euler X/Y/Z degrees)
  int  rtTexLayer{-1};  // layer in the RT diffuse texture array (-1 = untextured)
  int  rtNormalLayer{-1}; // layer in the RT normal-map texture array (-1 = none)
  int  rtNightLayer{-1};  // layer in the RT night-lights texture array (-1 = none)
  float normalStrength{1.0f};  // normal-map relief scale (forwarded to the shader)
  float nightStrength{1.6f};   // night-lights emissive brightness (forwarded to the shader)
  bool  realisticShading{false}; // set per-draw by the Renderer for the Cinematic Performant pass
  // Which passes a renderCloud call draws in the realistic path. Light (haze,
  // gas, cores) is additive and dust is multiplicative, so with every cloud's
  // light drawn before any cloud's dust the result is a sum then a product —
  // independent of cloud order. Drawing each cloud's dust right after its own
  // light made the image depend on the far-to-near sort, and two colliding
  // clouds crossing their equidistance plane swapped that order in one frame:
  // a whole cloud's dust started (or stopped) darkening the other's light. The
  // nav path ignores the phase (draws once, on Light).
  enum class CloudDrawPhase { All, Light, Dust };
  CloudDrawPhase cloudDrawPhase{CloudDrawPhase::All};
  bool  cloudLightDrawn{false};  // set by the Light phase, consumed by the Dust phase: dust only where light was drawn this pass
  float cinePixelScale{1.0f};    // point-size scale so sprites keep apparent size under SSAA
  float cineHazeStrength{6.83f}; // unresolved-star haze brightness (RT Star Haze → Brightness)
  float cineHazeSpread{32.4f};   // unresolved-star haze spread (RT Star Haze → Spread)
  float cineResolvedCut{0.6f};   // brightness cutoff: only brighter stars draw as sharp cores
  float cineGasStrength{0.5f};   // glowing-gas emission brightness (0 = off)
  float cineStarSize{1.0f};      // artistic scale on resolved star-core sprites
  float cineDepth{0.0f};         // distance falloff exponent for this cloud's light (0 = off)
  float cineDepthRef{1.0f};      // distance at which that falloff starts (see Renderer::DepthRef)
  float weaveAxis[4]{0.0f, 0.0f, 1.0f, 1.0f};   // spin axis and c/a as they were when the identities froze
  float cineStarsFront{0.0f};    // Stars in Front look (see renderCloud, after the dust)
  float cineArmBias{0.0f};       // Follow Arms look (cloudVert: aHashPos.w)
  float cineKnots{0.0f};         // Star Knots look
  float cineGrain{0.0f};         // Star Grain look
  float cineGlowJoin{0.0f};      // Join Glow look
  float cineDustFlat{0.0f}, cineDustTear{0.0f}, cinePointSharp{0.0f};   // Flat Dust, Torn Edges, Sharp Points
  mutable float dustStructure{1.0f};   // how much of its patchy dust a cloud keeps (buildFrozenIdentity)
  // How far apart the stars are around each star (the radius that holds one,
  // from the same counts the crowding is measured on): a glow lobe is drawn
  // at least a few of these wide, so where stars are few the glow is a sheet
  // and not separate dots (cloudVert, uHazeLocal). Attribute 9.
  mutable std::vector<float> identSpacing;   // three a star: the spacing the dust goes by, how crowded its place is against a wide patch round it (a logarithm, about 0 round each ring; the glow is lit by it), and the spacing the glow goes by, from a grid that holds the whole cloud
  unsigned int spaceVbo{0};
  float rimViewShare{0.0f};   // the cloud's radius over the view's height at its last draw (renderCloud): the lit-body edge light fades out with it
  float glowJoinNow() const;
  float cineLaneJoin{0.0f};      // Join Lanes look
  float cineLaneThin{0.0f};      // Thin Lanes look
  float cineCoreGlow{0.0f};      // Core Glow look
  float cineArmLight{0.0f};      // Arm Light look
  float cineDustWeave{0.0f};     // Filaments look: dust carved from one shared pattern (cloudFrag)
  float cineDepthOut{0.0f};      // 0 with the camera among this cloud's stars, 1 just outside it, 2 far from it
  int   hostCloud{-1};
  // Real stars this cloud draws as its own this frame: 10 floats each, camera-
  // relative position, cloud-local position, then temperature, magnitude, fade.
  std::vector<float> hostedStars{};
  bool hostedByCloud{false};     // a star object: its far dot is drawn by its host cloud instead
  void drawHostedStars();
  float cineBlazeMax{16.0f};     // cap on a near star's brightness gain (see cloudVert, vDistGain)
  float cineFarFalloff{0.08f};   // far-field light compression (see FarFieldDim)
  // A universe galaxy: the typical gap between galaxies in its universe (AU).
  // One nearer than this is drawn as bright as a far galaxy can be, and a
  // little larger; further ones fall back to FarFieldDim. 0 = not in a universe.
  double farRefDist{0.0};
  // A real galaxy's surface brightness against a large spiral's (galaxyCatalog.h):
  // multiplies its light wherever it is drawn, stand-in or whole. 1 = as it was.
  float  ownLight{1.0f};
  bool   realGalaxy{false};       // from the catalogue: its far dot goes by how large it looks (RealDotLight)
  float cineStarFieldGain{0.008661f}; // star field brightness vs planets (2^-6.851; see cloudFrag)
  CloudLook look;                     // this cloud's own values, where it has been set apart from the project
  // A universe galaxy's look from its seed (GalaxyLookFromSeed): drawn blended
  // toward it from the project's by seedLookAmount, unless `look` has the
  // setting. Never saved: it comes back from the seed.
  CloudLook seedLook;
  float     seedLookAmount{0.0f};
  float     seedTemperature{4500.0f};
  bool      farBatched{false};        // drawn in the far-galaxy batch this frame: the batch has one look, the project's
  // What a generated galaxy starts from in place of the project's values
  // (main.cpp, where a universe spawns its galaxies). Never saved.
  CloudLook baseLook;
  bool      hasOwnLook() const { return look.any() || seedLookAmount > 0.0f || baseLook.any(); }
  // Procedural cloud layer params (shared packing, both views):
  // P0 = (coverage, scale, bandedness, turbulence); P1 = (softness, altitude,
  // whiteness, driftPhase). coverage 0 = clouds off.
  vec4 rtCloudP0{0.0f, 6.0f, 0.0f, 0.5f};
  float skyBand{0.0f};      // a world with air that can be landed on: its radius as drawn (AU). High over it the ground view draws its sky
  float cloudShow{1.0f};    // how much of the flat cloud layer the globe itself draws (Renderer::LandSkyShare)
  vec4 rtCloudP1{0.18f, 0.02f, 1.0f, 0.0f};
  // ── This object's rings, resolved to world units for the frame ──
  // Filled per-frame by PhysicsObject::Update, in the same camera-relative world
  // frame the vertex positions use. ONE resolve feeds two consumers: the raster
  // surface shader (which reads it as the shadow the rings cast on the planet)
  // and the raytracer's ring SSBO. Empty for everything that has no rings.
  //
  // The raster count is uploaded even when it is 0 — shader programs are SHARED
  // between objects, so a stale uRingCount would shadow the next planet drawn
  // with someone else's rings.
  struct ResolvedRing {
    float rot[9];   // world -> ring local, row-major
    vec4  geom;     // inner, outer (world units), opacity, edge softness
    vec4  shape;    // eccentricity, ecc angle (radians), max path, warp
    vec4  center;   // xyz = centre offset in ring-LOCAL space, w = vertical falloff
    vec4  prof0;    // ringlet strength, gap count, gap width, gap depth
    vec4  prof1;    // zone contrast, ringlet detail, seed, planet radius
    vec3  colorInner{1.0f, 1.0f, 1.0f};
    vec3  colorOuter{1.0f, 1.0f, 1.0f};
  };
  std::vector<ResolvedRing> resolvedRings;
  // Craters left by impacts (collision::Dress fills them each frame, the planet
  // shader draws them: impact_crater.glsl). A: centre in the body's own axes,
  // its angular radius so far; B: depth / diameter, rim height, melt and
  // ejecta heat (K); C: complex, seed, unused, unused.
  int   craterN{0};
  float craterA[16]{}, craterB[16]{}, craterC[16]{}, craterD[16]{};   // D: scorched radius (rad), fires' heat (K)
  float craterE[16]{}, craterF[16]{}, craterG[16]{}, craterH[16]{};   // what a large one does to the whole planet (impact_crater.glsl)
  // Blasts moving its cloud deck (cloud_blast.glsl), in its own axes: ground
  // zero and the front's angle; push, pulse length, hole, condensation ring.
  int   blastN{0};
  float blastA[16]{}, blastB[16]{};

  // Atmosphere params forwarded to the RT object structs (radius 0 = none)
  float rtAtmoRadius{0.0f};
  float rtAtmoFalloff{4.0f};
  float rtAtmoIntensity{1.0f};
  vec3  rtAtmoScatter{0.175f, 0.41f, 1.0f};
  // Adaptive grid state (mesh has unit cells; scaled at draw time)
  float gridScale{1.0f};    // world size of one lattice cell
  float gridAlpha{1.0f};    // level cross-fade
  float gridExtent{10.0f};  // half-size of the lattice in world units
  float cachedTemperature{0.f};          // set by uploadTemperature(), used by renderCloudRaytraced()
  int   cachedRenderMode{0};            // set by uploadRenderMode(), used by renderCloudRaytraced()
  float cachedNebulaScatterScale{0.4f}; // set by uploadNebulaScatterScale(), used by renderCloudRaytraced()
  float cachedParticleSizeSpread{0.0f}; // set by uploadParticleSizeSpread(), used by renderCloudRaytraced()

  // Proxy grid for procedural rings: a unit annulus parameterised by
  // (radial 0..1, azimuth). ringVert builds the actual ring from it, so ONE
  // mesh serves every ring on the planet.
  void GenerateRingMesh(int radialSegments = 12, int azimuthSegments = 192);
  void renderRing(const double cameraTranslate[3], const float viewRot[9], float fovDeg,
                  int fbWidth, int fbHeight,
                  float planetRadius, const struct PlanetRing& ring, bool realistic);

  void setupRender();
  void transformPerspectiveMesh(GLuint program, const double cameraTranslate[3], const float viewRot[9],
                                float fovDeg = 45.f,
                                int fbWidth = 800, int fbHeight = 600);
  // Compute the view-space centre (gViewRotD × camera-relative centre) in DOUBLE
  // and upload it as uViewCentre/uHasViewCentre. ONLY engaged below a small FOV:
  // at a normal FOV the shader's float path is byte-identical to the baseline, so
  // this changes nothing there and only kicks in for the deep-zoom case it fixes.
  void uploadViewCentre(GLuint program, double cx, double cy, double cz, float fovDeg);
  void uploadStarLighting(const std::vector<vec3>& positions,
                          const std::vector<vec3>& colors);
  void applyStarLighting();   // re-send this object's lights to the (shared) program, before a lit draw
  void uploadPlanetColor(const vec3& color);
  // mirrorU: flip the image left to right as it loads. The sphere's texture
  // coordinates run east-to-LEFT seen from outside, so an ordinary map (east to
  // the right) came out mirrored: Earth with Asia where America should be. A
  // planet's maps are loaded mirrored to undo that; a model's are not, since
  // it brings its own coordinates. (A normal map also has its sideways tilt
  // reversed, or its bumps would be lit from the wrong side.)
  bool loadTexture(const std::string& path, bool mirrorU = false);
  bool loadTextureHDR(const std::string& path);
  void clearTexture();
  bool textureLoaded() const { return hasTexture; }
  bool loadNormalMap(const std::string& path, bool mirrorU = false);
  void clearNormalMap();
  bool normalMapLoaded() const { return hasNormalMap; }
  bool loadNightMap(const std::string& path, bool mirrorU = false);
  void clearNightMap();
  bool nightMapLoaded() const { return hasNightMap; }
  GLuint textureHandle() const { return textureID; }
  GLuint normalMapHandle() const { return normalMapID; }
  GLuint nightMapHandle() const { return nightMapID; }
  float sphereRadius() const { return radius; }
  // The lights last handed to this object, kept camera-relative exactly as the
  // shader received them. The far impostor (Renderer::DrawObjectImpostor) has
  // to reproduce the surface shader's own 1/dist^2 term to stay flux-continuous
  // with it, so it must read the SAME numbers, not recompute them.
  std::vector<vec3> litPositions;
  std::vector<vec3> litColors;
  // Bodies between this one and its strongest light that may shade it (main.cpp):
  // camera-relative centre and radius, and that light's radius.
  std::vector<vec4> litOcc;
  float litSunR = 0.0f;
  // Area-weighted average of the surface texture, or {0,0,0} if untextured.
  // The impostor's albedo: a textured planet's own `color` is normally the
  // spawn default, because the shader never reads it.
  vec3 meanColor{0.0f, 0.0f, 0.0f};
  bool hasMeanColor() const { return meanColor.x > 0.0f || meanColor.y > 0.0f || meanColor.z > 0.0f; }
  bool  shadersReady() const { return program != 0; }
  void uploadTemperature(float kelvin);
  void uploadRenderMode(int mode);
  void uploadDustParams(float strength, float reddening, float darkest, float settle,
                        float popColour, float lumSpread, float lumPivot, float lumPivotH, float coverage,
                        float clumpScale, float influence, float contrast);
  void uploadNebulaScatterScale(float scale);
  void uploadParticleSizeSpread(float spread);
  void uploadResolution(int w, int h);
  void renderMesh(const double cameraTranslate[3], const float viewRot[9], float fovDeg = 45.f, int fbWidth = 800, int fbHeight = 600);
  void renderLine(const double cameraTranslate[3], const float viewRot[9], float fovDeg = 45.f, int fbWidth = 800, int fbHeight = 600);
  void renderCloud(const double cameraTranslate[3], const float viewRot[9], float fovDeg = 45.f, int fbWidth = 800, int fbHeight = 600);
  // World-space rim factors (one per particle): max(0, dot(cloud-surface
  // normal, dir-to-light)) from a 48-cell density-grid gradient. Feeds the
  // density map's G channel so screen-space rims light 3D-correctly.
  void setCloudPlacementUniforms(const double cameraTranslate[3]);
  void uploadCloudFrameUniforms(const double cameraTranslate[3], int fbHeight);
  void updateCloudRimFactors();
  void uploadRimFactors();
  // Per-particle in-scatter light (Option A): starlight reaching each dust
  // particle from the galactic core, self-shadowed by the dust between them.
  void dropDustLight() {
    if (dustLaneCache.empty() && dustLightRGB.empty()) return;
    std::vector<float>().swap(dustLaneCache);  std::vector<float>().swap(dustGridCache);
    std::vector<float>().swap(lightGridCache); dustLightRGB.clear(); dustLightDir.clear();
  }
  void updateCloudDustLight(float dustInfluence, float dustClumpScale,
                            float dustCoverage, float dustContrast, float dustReddening,
                            float skinDepth, float skinContrast);
  // Draw ONLY the dust pass, additively, writing raw density — the screen-space
  // rim-light map. Reuses this frame's cloud program/VBO state; vpH = density
  // target height so sprite sizes match the smaller buffer.
  void renderCloudDustDensity(const double cameraTranslate[3], const float viewRot[9],
                              float fovDeg, int fbWidth, int fbHeight, float sizeK = 1.0f);
  void renderGrid(const double cameraTranslate[3], const float viewRot[9], float fovDeg = 45.f, int fbWidth = 800, int fbHeight = 600);
  void renderSkybox(const double cameraTranslate[3], const float viewRot[9], float fovDeg, int fbWidth, int fbHeight, float exposure);
  // Air of a planet coming apart (collision.cpp): `other` is the other planet's
  // middle from this one's, `hit` where they touched, `since` sim time since.
  struct AirShock { float on{0}; vec3 other{}; float otherR{0}; vec3 hit{}; float since{-1}, rate{1}, hard{1}, hotGain{1}, hotSqueeze{0}, blow{1};
                    float shape[6]{1, 1, 1, 0, 0, 0};       // a planet collision: its stretch (xx yy zz xy xz yz)
                    // An impact of a small body, where 0 / -1 mean a planet: how thick the plasma
                    // round it is, how hot (in place of `hard`), how far from the crater the blast stays hot (radians)
                    float band{0}, plasma{-1}, scale{0}, front{0};      // front: how strong the squeezed band at an impact's blast front is
                    float impG[4]{}, impH[4]{}, impK[4]{}, impS[4]{}; }; // a large impact over the whole planet (atmosphereFrag uImpG/H/K/S)
  void renderAtmosphere(const double cameraTranslate[3], const float viewRot[9], float fovDeg, int fbWidth, int fbHeight,
                        float planetRadius, float atmoRadius, float falloff, float intensity, vec3 scatter, float show = 1.0f,
                        const AirShock* shock = nullptr);
  void renderMeshRaytraced(const double cameraTranslate[3], std::vector<RayTracerObject>& raytracerObjectList,
                           float mass = 1.0f, float temperature = 0.0f, float objectType = 0.0f,
                           vec3 color = {0.55f, 0.25f, 0.15f},
                           std::vector<RtTri>* triOut = nullptr,
                           std::vector<BVHNode>* nodeOut = nullptr);

void renderPlane(const double cameraTranslate[3], const std::vector<RayTracerObject>& rayTracedObjectList,
                 const float viewRot[9], float fovDeg = 45.f,
                 int fbWidth = 800, int fbHeight = 600);
void UpdateCloudPhysics(const std::vector<PhysicsObjectStructure>& bigBodies, float simSpeed = 1.0f);


  void setupShaders(const std::string& vertPath, const std::string& fragPath);

  void GenerateMeshSphere(float radius,
                    int horizontalSubdivisions, int verticalSubdivisions);

  // Load a Wavefront OBJ as this object's mesh (free object). Positions are
  // centered and normalized to a unit bounding radius, then scaled by `radius`.
  // Returns false if the file can't be parsed (caller should fall back).
  bool LoadMeshFromOBJ(const std::string& path, float radius);
  // ── Procedural surfaces (surfaceGen.cpp) ──
  // Take ownership of two freshly baked textures as this object's colour map
  // and normal map, exactly as if they had been loaded from files.
  void adoptBakedTextures(GLuint albedo, GLuint normal, vec3 mean);
  // Build a small body's mesh: a sphere whose radius follows `radiusMap` (an
  // equirectangular grid of radius factors, row 0 = north pole), stretched by
  // `axes`, normalised to a unit bounding radius and scaled to `radius`. It is
  // a free mesh from then on (BVH for the raytracer, UVs matching the bake).
  void BuildMeshFromRadiusMap(const std::vector<float>& radiusMap, int mapW, int mapH,
                              vec3 axes, float radius);
  // Rescale an already-loaded free mesh to a new bounding radius.
  void SetFreeMeshRadius(float radius);
  bool isFreeMesh() const { return freeMesh; }
  void GenerateMeshPlane(float width, float height);
void GenerateMeshCloud(int objectCount , float (*distributionFunction)(float x, float y, float z),const vec3& size);
void GenerateMeshGrid(float cellSize, int radius, bool showX = true, bool showY = true, bool showZ = true);

  // Max cloud particles sent to the RT SSBO (each is looped per-pixel, so this
  // trades density for GPU cost). Runtime-tunable from Rendering Settings.
  static int rtCloudPointCap;
  // dust*: the raster's dust-field parameters — each emitted point carries its
  // dustLane value (color.x) so RT places dust on the SAME particles the raster does.
  void renderCloudRaytraced(const double cameraTranslate[3], std::vector<RayTracerObject>& raytracerObjectList,
                            float dustInfluence = 0.0f, float dustClumpScale = 0.0f,
                            float dustCoverage = 0.0f, float dustContrast = 1.0f);
  void renderMeshRaytracedDoppler(const double cameraTranslate[3], std::vector<RayTracerObjectDoppler>& list,
                                  vec3 velocity, float mass = 1.0f, float temperature = 0.0f, float objectType = 0.0f,
                                  vec3 color = {0.55f, 0.25f, 0.15f},
                                  std::vector<RtTri>* triOut = nullptr,
                                  std::vector<BVHNode>* nodeOut = nullptr);
  void renderCloudRaytracedDoppler(const double cameraTranslate[3], std::vector<RayTracerObjectDoppler>& list,
                                   float dustInfluence = 0.0f, float dustClumpScale = 0.0f,
                                   float dustCoverage = 0.0f, float dustContrast = 1.0f);
  void GenerateMeshLine(vec3&& origin);
  void AddPointToLine(const vec3& point);
  void TrimLinePoints(size_t maxPoints);

  int  cloudParticleCount() const { return isStarfield ? bufferSize : (int)cloudParticles.size(); }
  // How many particles physics can actually step. cloudParticleCount() above
  // reports GPU stars for a chunked starfield whose cloudParticles is empty —
  // treating that as "has particles" is what crashed the physics path.
  int  simulatableParticleCount() const { return (int)cloudParticles.size(); }
  // World scale this cloud's per-star hashes (colour, magnitude, dust lanes)
  // are measured in. It MUST come from the cloud's own structure: a single
  // global taken from clouds[0] meant one small object could set the scale for
  // every galaxy in the scene, collapsing `aLocal / uDustInfluence` past float
  // precision so every star hashed identically — uniform colour, no resolved
  // stars, just haze. `fallback` keeps the old value when a cloud has no
  // measurable extent yet.
  float ownDustInfluence(float fallback) const {
    float scale = 0.0f;
    if (isStarfield && !starChunks.empty()) scale = starChunks[starChunks.size()/2].extent;
    else if (cloudRmsRadius > 0.0f)         scale = cloudRmsRadius;
    if (scale <= 0.0f) return fallback;
    return std::max(scale * 0.04f, 1e-6f);
  }
  // ── Nebula volume (ObjectType::Nebula, nebulaFrag.glsl): set by
  //    PhysicsObject::SyncNebulaToRender. renderMesh ray-marches when set. ──
  // ── Per-object local frame ───────────────────────────────────────────────
  // `coordinates` is the FRAME ORIGIN and this is an exact small offset inside
  // it; the true position is their sum. Zero for everything the user makes, so
  // that path is unchanged.
  //
  // It exists because one absolute double cannot hold a planet at cosmological
  // distance: at 46 Gly a double's step is 0.5 AU — 75 million km — so a planet
  // orbiting at 1 AU would have two positions in its whole orbit. Splitting it
  // means the system's ORIGIN carries the half-AU error (the entire system sits
  // half an AU from where the seed said, which nothing can tell) while the
  // planet's position inside it stays exact. Same trick gCamAnchor already uses
  // on the camera, one level down.
  //
  // Every world->camera difference for a framed object is therefore
  // (coordinates - gCamAnchor) + cameraTranslate + localOffset.
  dvec3 localOffset{0.0, 0.0, 0.0};
  dvec3 truePosition() const {
    return dvec3{coordinates.x + localOffset.x,
                 coordinates.y + localOffset.y,
                 coordinates.z + localOffset.z};
  }

  // A free slot in the universe content pool: drawn by nothing. Checked in
  // Renderer::DrawPhysicsObject, which is the ONE funnel every raster and RT
  // site already goes through — guarding the eighteen loops over
  // physicsObjects individually is how rimOccluders and the cloud dust phase
  // rotted.
  bool  inert{false};
  // Procedural star surface (star_common.glsl). p0.y = 0 means off, and the
  // star shader then takes exactly the path it always did. p0.w is filled in
  // per draw with the star's apparent radius in PIXELS, which is what gates
  // how many noise layers run.
  vec4  starP0{0.0f, 0.0f, 0.0f, 0.0f};
  vec4  starP1{0.0f, 0.0f, 0.0f, 0.0f};
  float starTime{0.0f};
  bool  isNebulaVolume{false};
  float nebEmission{1.0f}, nebExcitation{0.25f}, nebDust{0.6f}, nebDetail{1.0f}, nebDensity{1.0f};
  int   nebPalette{1}, nebSteps{40};
  float nebSeed{7.0f};
  vec3  nebFront{0.0f, 0.0f, 1.0f};   // the open side of the bubble (local, unit)
  int   nebLightCount{0};
  vec4  nebLights[4]{};                // local, in units of the radius; w = luminosity
  vec3  nebLightCol[4]{};
  // The baked field (nebulaBake.glsl): RGBA16F N^3, rebaked only when the SHAPE
  // changes (nebBakeDirty). Extent = box half-size in radius units (<= 1 so the
  // sphere mesh still encloses it). Source = an optional particle-density
  // texture splatted from a cloud, in the same box mapping.
  unsigned int nebVolumeTex{0};
  int          nebVolumeN{0};
  int          nebVolumeWant{96};
  bool         nebBakeDirty{true};
  vec3         nebExtent{1.0f, 1.0f, 1.0f};
  unsigned int nebSourceTex{0};
  bool         nebHasSource{false};
  void         releaseNebulaGlObjects();

  // ── Dark-matter halo (see docs/CLAUDE.md "halo") ──
  // A declared field, not sampled mass: the centripetal acceleration that
  // keeps a circular orbit at v_c(r) = haloVFlat · r / (r + haloRCore), toward
  // the cloud's LOCAL origin (spherical, so orientation is irrelevant). Every
  // force path — GPU tree, CPU integrator, big bodies — adds the SAME term
  // from these SAME two numbers. 0 = no halo. Generated galaxies take them
  // from their recipe; formations fit them from their velocities at load.
  float haloVFlat{0.0f};   // AU/yr
  float haloRCore{0.0f};   // AU
  static float HaloVCirc(float vFlat, float rCore, float r) {
    return (r > 0.0f && vFlat > 0.0f) ? vFlat * r / (r + rCore) : 0.0f;
  }

  // ── Volumetric dust (opt-in per cloud, persisted in CloudData) ──
  // The dust becomes a real 3D medium: particle mass splatted into a small R16F
  // volume (the envelope), multiplied at sample time by the SAME lane field the
  // sprites use (dust_common.glsl). Consumed by the per-star transmission in
  // cloudVert, the screen extinction march, the rim-density march, and (next)
  // the black-hole geodesic march. Chunked starfields never use it — sprites
  // stay their far-field stand-in.
  // Set on the dominant lensed hole each frame: the lens paints its shadow, so
  // its horizon mesh must not draw in the raster path — the mesh's screen disc
  // is protected by the lens's foreground-solid gate and pasted UN-lensed over
  // the front pass (the "dark puck" at the band waist).
  bool         lensSkipMesh{false};
  bool      landedHide{false};         // the camera is standing on this body: its globe is not drawn
  float        lensMeshScale{1.0f};   // silhouette drawn at the SHADOW radius (2.598 rs), not the horizon
  // Splat density × LANE into the volume (lane evaluated per particle on the
  // CPU — the 5 AU lane field is hopelessly undersampled by any march, and the
  // sprite system never resolved it either: it sampled at particles and drew
  // ~30 AU billboards, which is exactly what a lane-weighted splat reproduces).
  float dustLaneScale() const { return hashScale; }  // frozen lane scale, for the march
  // Plummer softening^2 for this cloud's gravity: a quarter of the mean
  // inter-particle spacing, floored at the historic constant 0.001 AU^2 so a
  // small formation simulates exactly as it always did.
  bool  positionsDirty() const { return cloudGpuDirty; }   // its points changed since they were last sent to the GPU
  float rmsRadius() const { return 0.5f * cloudRmsRadius; }   // cloudRmsRadius is 2x RMS
  // The cloud's own principal-axis shape, for the dust layer (see
  // measureDustShape). dustFlatten = 1 and dustScaleH = 0 mean 'no preferred
  // plane' and make the shader term the identity — which is what a sphere
  // measures, so spherical clouds are untouched.
  void  buildFrozenIdentity(std::vector<float>& out) const;
  void  measureDustShape(double cx, double cy, double cz, size_t np);
  void  measureCloudExtent();
  static void PrepareIdentity(const std::vector<CloudParticle>& pts, IdentityPrep& out, bool smooth = false);
  IdentityPrep prepared;     // taken by the first draw if it is of these particles
  static void RimTargets(const std::vector<float>& positions, std::vector<float>& out);
  std::vector<float> preparedRim;   // the rim bake's result for these particles, if it was made ahead
  void LoadCloudPrepared(std::vector<CloudParticle>&& particles, std::vector<float>&& positions);   // LoadCloudFromFormation, handed both
  float dustAxis[3]{0.0f, 0.0f, 1.0f};
  float dustFlatten{1.0f};   // 1 = isotropic; lower = dust sits closer to the plane
  float dustScaleH{0.0f};    // dust layer scale height, world units; 0 = off
  float dustAxisQ{1.0f};     // measured c/a of the star distribution
  // Dark-matter halo particles (see cloudObject.cpp: generateDarkMatter). They
  // live in the TAIL of cloudParticles [starCount, size); they gravitate through
  // the shared octree like everything else, but are drawn only in the debug/nav
  // view (gray) and never in the pretty/RT views. count 0 = analytic halo (old
  // behaviour). Softening for the (heavy, sparse) DM is stored separately so a
  // close DM pass cannot fling anything; 0 until DM is generated.
  // ── More particles than the soft passes draw ───────────────────────────
  // softRef > 0 says the particles are in no order (a generator's own draws),
  // so any first part of them is the same cloud, thinner. A cloud with MORE
  // than softRef particles then draws its dust and gas from the first softRef
  // only, which is what they cost and look like today, and its glow from as
  // many as its lobes have shrunk to pay for (renderCloud). Star points are
  // drawn from all of them. lightCount is the number of particles its glow is
  // worth in light, whatever the number drawn (0 = its own count).
  int   softRef{0};
  int   lightCount{0};
  int   dmParticleCount{0};
  float dmSoftening2{0.0f};
  int   starCount() const { return (int)cloudParticles.size() - dmParticleCount; }
  float softening2() const {
    // SOFT2=<value> freezes the softening for an A/B. It is normally DERIVED
    // from cloudRmsRadius, which the render path measures from the live
    // particles every frame — so a contracting cloud softens less, which makes
    // it contract faster. This gate is how that feedback is tested.
    static const float envSoft2 = []{
      const char* e = std::getenv("SOFT2");
      return e ? (float)atof(e) : -1.0f;
    }();
    if (envSoft2 >= 0.0f) return envSoft2;
    // Star-based spacing (unchanged for a cloud with no DM: dmParticleCount 0 →
    // nStars == size, so this is bit-identical to before).
    const double nStars = std::max(1.0, (double)(cloudParticles.size() - dmParticleCount));
    const double rms = 0.5 * (double)cloudRmsRadius;         // cloudRmsRadius is 2x RMS
    const double eps = 0.25 * rms / std::cbrt(nStars);
    double s2 = std::max(0.001, eps * eps);
    if (dmParticleCount > 0 && (double)dmSoftening2 > s2) s2 = (double)dmSoftening2;
    return (float)s2;
  }
  const std::vector<CloudParticle>& particles() const { return cloudParticles; }
  // Cloud particle positions (galaxy-local xyz triples) — read-only access for
  // viewport picking/outline (projected hull), which lives in the Renderer.
  const std::vector<float>& cloudLocalPositions() const { return UVObjectMeshBuffer; }

  // Cloud particle snapshot for timeline recording (pos + vel)
  std::vector<ParticleSnapshot> getParticleSnapshots() const;
  void setParticleSnapshots(const std::vector<ParticleSnapshot>& snapshots);

  // Load cloud particles from a pre-built vector (formation files)
  void LoadCloudFromFormation(const std::vector<CloudParticle>& particles);

void perspective(float fovyRadians, float aspect, float zNear, float zFar, float out[16]);

void UploadSSBOParticles(const std::vector<vec4>& points);
void UploadSSBOObjects(const std::vector<RayTracerObject>& objects);

};
