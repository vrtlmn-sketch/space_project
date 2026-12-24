#pragma once
#include <cstring>
#include <vector>
#include <string>
#include <cmath>
#include <algorithm>
#include "renderedObject.h"
#include "mathStructs.h"
#include "renderer.h"
#include "physicsObjectStructure.h"
#include "frameStore.h"
#include "surfaceGen.h"

// The kind of body. Drives shader selection, the RT object-type code, and which
// inspector/spawn settings apply. FreeModel renders a user OBJ mesh (lit, like a
// planet surface) — it has no atmosphere, texture, or event horizon.
// Nebula = a VOLUME, not a mesh and not particles: its sphere is only the
// bounds a ray-march runs inside (nebulaFrag.glsl). It never enters the RT
// object list (RT would hit its bounding sphere as a solid).
// SmallBody = an irregular moon or asteroid: a procedural surface that also
// shapes real geometry (surfaceGen.h). Lit like a planet, drawn and raytraced as
// a free mesh, and never has an atmosphere, clouds, rings or liquid.
enum class ObjectType { Planet, Star, BlackHole, FreeModel, Nebula, SmallBody };

// RT object-type code handed to the compute shaders (0=planet, 1=star,
// 3=black hole, 5=free mesh). Single source of truth for the mapping.
inline float RtObjectType(ObjectType t) {
  switch (t) {
    case ObjectType::Star:      return 1.0f;
    case ObjectType::BlackHole: return 3.0f;
    case ObjectType::FreeModel: return 5.0f;
    case ObjectType::SmallBody: return 5.0f;   // a generated mesh goes down the free-mesh path
    case ObjectType::Nebula:    return 6.0f;   // never pushed to RT; the code exists so nothing maps it to a planet
    default:                    return 0.0f; // Planet
  }
}

// Display label for a type (inspector, spawn, hierarchy).
inline const char* TypeLabel(ObjectType t) {
  switch (t) {
    case ObjectType::Star:      return "Star";
    case ObjectType::BlackHole: return "Black Hole";
    case ObjectType::FreeModel: return "Free Model";
    case ObjectType::Nebula:    return "Nebula";
    case ObjectType::SmallBody: return "Small Body";
    default:                    return "Planet";
  }
}

// Assign the rasterized shader for a type (FreeModel is lit like a planet).
void ApplyShaderForType(RenderedObject& ro, ObjectType t);

// One procedural ring around a planet. A planet holds a LIST of these, so a
// system can be layered out of several — every parameter is per-ring, including
// the plane, so two rings need not be coplanar.
//
// Radii, thickness and centre offset are in PLANET RADII, not AU: that way a
// ring keeps its proportions when visualRadius is edited or size exaggeration
// is switched on. Saturn's real rings run 1.11 to 2.27.
// Defaults describe a Saturn-like system in ONE ring: C-through-A extent, a
// handful of procedural divisions, warm inner / pale outer, and an optical
// depth around 1 (Saturn's B ring sits near there, the C ring near 0.1). A new
// ring should already look like a ring.
struct PlanetRing {
  bool  enabled{true};
  std::string name;                        // "" = "Ring N"
  float innerRadius{1.24f};
  float outerRadius{2.27f};
  vec3  orientation{26.7f, 0.0f, 0.0f};    // mean plane, Euler X/Y/Z degrees
  float tilt{0.0f};                        // extra tilt about the ring's own X axis
  float warp{0.0f};                        // out-of-plane bend, growing outward
  float thickness{0.008f};                 // sets where edge-on thickening stops
  float verticalFalloff{1.0f};             // 0 = none, 1 = physical, >1 = exaggerated
  float edgeSoftness{0.02f};               // fade width as a fraction of the ring
  // Optical depth at normal incidence. 1 is about Saturn's dense B ring; the
  // whole radial profile is a MULTIPLIER on this, so pushing it far past 1
  // saturates every gap and ringlet to a flat sheet.
  float opacity{1.0f};
  // ── Radial structure (see rings_common.glsl) ──
  float banding{0.50f};                    // ringlet strength (kept: old key name)
  float gapCount{4.0f};                    // hard divisions, Cassini-style
  float gapWidth{0.035f};
  float gapDepth{0.90f};
  float zoneContrast{0.85f};               // broad dense/thin zones
  float detail{1.0f};                      // ringlet frequency scale
  float seed{3.0f};                        // dials a different ring system
  vec3  color{0.74f, 0.66f, 0.53f};        // inner edge
  vec3  colorOuter{0.80f, 0.76f, 0.70f};   // outer edge
  float eccentricity{0.0f};
  float eccentricityAngle{0.0f};           // degrees
  vec3  centerOffset{0.0f, 0.0f, 0.0f};
};

// Ring uniforms are fixed-size arrays in the surface shader, so the list is
// capped. Keep this in step with MAX_RINGS in defaultFrag.glsl.
inline constexpr int kMaxPlanetRings = 8;

class PhysicsObject
{
private:
  FrameStore frameStore{2 * sizeof(dvec3) + 2 * sizeof(double)};      // position (first: positionAtFrame), velocity, how far it and its weather had turned
  // State captured just before the first simulated frame (frames only store
  // positions, so velocity must be kept separately for a true reset)
  dvec3 initialPosition{};
  dvec3 initialVelocity{};
  double initialSpin{0.0}, initialPhase{0.0};
  bool initialCaptured{false};
  bool initialKept{false};      // the recording was dropped, its beginning was not
  // Showing an earlier frame, the body has that frame's velocity, so it can
  // carry on from there; the newest one is kept for when playback catches up.
  bool  rewound{false};
  dvec3 headVelocity{}, rewoundVelocity{};
  void  pushFrame();
  void  restoreFrame(unsigned int f);
public:
  unsigned int timeframe{};
  unsigned int shownSteps{0};   // steps taken to reach the state shown
  bool  simulateCollision{true};
  float atmosphereGrow{1.0f};      // the air shell's mesh is this much larger (a planet coming apart: its air may be drawn out)   // comes apart when it meets another that has it (collision.h)
  float innerHeat{-1.0f};           // how molten under its crust, 0..1; -1 = by its size and density (collision::InnerHeat)
  float airDensity{-1.0f};          // kg/m^3 of its air at the ground, for what falls through it (impact.cpp); -1 = the Earth's
  dvec3 collCom{}, collComVel{};    // in a collision: the pair's centre of mass, at the newest step
  int   absorbedInto{-1};           // a small body that struck this one (index), from step absorbedStep on
  unsigned int absorbedStep{0};
  // What an impact on this body looks like this frame (collision::Dress): its
  // air, and the light of its fireball (AU from the body, colour x light
  // against the Sun's).
  struct ImpactAirState { bool on{false}; vec3 other{}; float otherR{0}; vec3 hit{}; float since{-1}, rate{1}, hard{1}, band{0}, plasma{-1}, scale{0}, front{0};
                          float impG[4]{}, impH[4]{}, impK[4]{}, impS[4]{}; } impactAir;   // a large impact's whole-planet terms, own site (impS) and clock; impK[2]: how strong
  dvec3 impactLightOff{}; vec3 impactLightCol{};
  unsigned long long editId{0};   // which body this is to the edit history; 0 = not seen by it yet
  std::string name{"Object"};
  std::string description;   // free text, shown by the Explore search; edited in the inspector
  ObjectType shaderType{ObjectType::Planet};

  RenderedObject renderedObject;
  PhysicsObjectStructure data;

  float temperature{0.0f}; // Kelvin — 0 for planets; e.g. 5778 for Sun
  vec3  rotationDeg{0.0f, 0.0f, 0.0f}; // object orientation (Euler X/Y/Z degrees)
  float rotationPeriodH{0.0f};         // hours for one turn about its own pole (local Y); 0 = none, positive = eastward, negative = backwards
  double spinRad{0.0};                 // how far it has turned, whole turns counted; advances with simulated time, recorded with each step
  // One that is not simulated has no recording: it is turned by what the
  // playhead moved, at the last rate it played at.
  double spinStep{0.0}, phaseStep{0.0};
  unsigned int spinHead{0};

  // Exact offset inside this body's local frame; data.position is the frame
  // ORIGIN and the true position is their sum. Zero for user objects. See
  // RenderedObject::localOffset for why a planet needs this at all.
  dvec3 localOffset{0.0, 0.0, 0.0};
  dvec3 truePosition() const {
    return dvec3{data.position.x + localOffset.x,
                 data.position.y + localOffset.y,
                 data.position.z + localOffset.z};
  }

  // ── Universe-generated content (see UpdateUniverseContents in main.cpp) ──
  // These live in a POOL that is allocated once and recycled IN PLACE as you
  // fly, never erased. That is deliberate and mirrors how a galaxy promotes:
  // CloudObject swaps its representation in place and the clouds vector never
  // changes size. Erasing instead would leak GL handles (deleteObject releases
  // none) and shift every later index under selectedIdx, hoverIdx, dynParent
  // and friends. A slot with uniRecord >= 0 is generated, not the user's; one
  // that is generated and not active is a free slot that every pass skips.
  int   uniRecord{-1};        // universe record that owns it; -1 = a user object
  int   uniGalaxy{-1};        // generation index of the galaxy it belongs to
  int   uniContent{-1};       // which of that galaxy's contents it is
  // Where the pool PUT this body. If the live position differs, the user moved
  // it, and that is recorded as an edit against the body's stable key so it
  // survives the content being regenerated. Catches every move path — gizmo,
  // inspector, bring-to-me — without any of them having to know about it.
  dvec3 uniPlacedOrigin{};
  dvec3 uniPlacedOffset{};
  float uniPlacedRadius{0.0f};
  std::string uniPlacedName, uniPlacedDesc;   // the name and description it was given by the pool, for the same check
  bool  uniActive{false};
  // Generated bodies are simulated in their OWN system's frame: data.position
  // is the frame's origin (out at 1e15 AU a double steps by half an AU) and the
  // exact place inside it, localOffset, is what the physics moves. Bodies only
  // feel others of the same group: one generated system, or 0 = the user's own.
  long long uniGroup{0};
  int       dynReflexParent{-1};   // the parent holding this body's share of their common motion while it is analytic (dynamics.cpp)
  dvec3&       physPos()       { return isUniverseSlot() ? localOffset : data.position; }
  const dvec3& physPos() const { return isUniverseSlot() ? localOffset : data.position; }
  // A real star put in for its place in the sky: its mass is a stand-in (1e-9),
  // so it moves with everything else and pulls on nothing.
  bool         catalogueStar() const { return shaderType == ObjectType::Star && data.mass < 1e-8; }
  long long    physGroup() const { return isUniverseSlot() ? uniGroup : 0; }
  // The physics moved it inside its frame, not the user: the pool's "was this
  // dragged" check must not take that for an edit.
  void physMoved(const dvec3& before) {
    if (!isUniverseSlot()) return;
    if (uniPlacedOffset.x == before.x && uniPlacedOffset.y == before.y && uniPlacedOffset.z == before.z) uniPlacedOffset = localOffset;
    renderedObject.localOffset = localOffset;
  }
  // One of the user's bodies whose place is split into origin + offset ("Bring
  // to me" does that, for exactness far out). Gravity only knows origins, so
  // the offset is folded back in whenever the body is simulated, and for any
  // body where doing so loses nothing it could show: rounding under a
  // thousandth of its own radius. Returns true if it folded.
  bool foldUserOffset() {
    if (isUniverseSlot()) return false;
    if (localOffset.x == 0.0 && localOffset.y == 0.0 && localOffset.z == 0.0) return false;
    const dvec3 t = truePosition();
    const double big = std::max(std::fabs(t.x), std::max(std::fabs(t.y), std::fabs(t.z)));
    if (!simulatePhysics && big * 2.3e-16 > 1e-3 * (double)visualRadius) return false;
    data.position = t;
    localOffset = dvec3{0.0, 0.0, 0.0};
    renderedObject.coordinates = data.position;
    renderedObject.localOffset = localOffset;
    return true;
  }
  bool   playHold{false};     // not stepped this frame: play is about a galaxy this body is not in
  double uniPaceYears{0.0};   // a generated body's own time scale (its orbit), for the pace of play; 0 = none
  bool  isUniverseSlot() const { return uniRecord >= 0; }
  // A free universe slot, or a small body that has hit a larger one and is part
  // of it from the recorded step `absorbedStep` on (collision.cpp, Impact).
  bool  inertSlot()      const { return (uniRecord >= 0 && !uniActive) || (absorbedInto >= 0 && shownSteps >= absorbedStep); }

  // When false, the body is not gravity-simulated; its transform is driven by
  // timeline keyframes instead (position + rotationDeg animated on playback).
  bool  simulatePhysics{true};
  std::vector<CameraKeyframe> keyframes;

  // ── Multi-scale regime (see dynamics.h) — derived every frame, never saved ──
  // Parent = the heavier body whose gravity dominates here (index into the
  // physics objects, or ~k for cloud k), with hysteresis. Analytic = this
  // body's orbit around its parent is unresolved at the current step, so it
  // rides the parent on a Kepler orbit from the epoch state instead of being
  // integrated (Euler at a few steps per orbit ejects it). Numeric bodies skip
  // gravity from their analytic satellites: an impulse from a planet whose
  // orbit is unresolved is garbage that would fling the star.
  int    dynParent{-1};          // -1 none; >=0 object index; <0 (-2-k) cloud k
  bool   dynAnalytic{false};
  double dynT{0.0};              // dynamical time around the parent (yr); 0 = none
  double dynMu{0.0};             // G(M_parent + m) at epoch
  dvec3  dynRelPos0{}, dynRelVel0{};   // state relative to the parent at epoch
  double dynElapsed{0.0};        // years since epoch
  dvec3  dynParentPos{};         // parent position when the parent is a cloud (static within a tick)
  bool   dynIsSatelliteOf(int objIdx, const std::vector<PhysicsObject>& objs) const;
  // Recorded position at frame f (false if not recorded) — lets an analytic
  // satellite follow its parent's own sub-steps within a tick.
  bool   positionAtFrame(unsigned int f, dvec3& out) const {
    const void* p = frameStore.get(f);
    if (!p) return false;
    std::memcpy(&out, p, sizeof(dvec3));
    return true;
  }

  // Free object: path to a user OBJ mesh. Empty = normal sphere-mesh object.
  std::string meshPath{};
  float schwarzschildRadius{0.05f}; // event horizon radius (editable, default = 2*G*250)
  std::string texturePath{};    // path to optional surface texture (empty = none)
  // Procedural surface (planets optionally, small bodies always). When enabled
  // it replaces the texture and normal map above; Renderer::UpdateProceduralSurfaces
  // rebakes whenever the recipe's hash differs from what is on the GPU.
  SurfaceRecipe surface{};
  uint64_t surfaceBakedHash{0};  // 0 = nothing baked
  int      surfaceBakedRes{0};
  std::string normalMapPath{};  // path to optional tangent-space normal map (empty = none)
  std::string nightMapPath{};   // path to optional night-lights map (empty = none)
  float normalMapStrength{1.0f}; // normal-map relief scale (shader applies a 4x)
  float nightMapStrength{1.6f};  // emissive brightness of the night-lights map

  // ---- Atmosphere (planets only) ----
  bool  atmosphereEnabled{false};
  float atmosphereHeight{0.06f};    // shell thickness as fraction of planet radius (real Earth ~1-2%)
  float atmosphereFalloff{4.0f};    // altitude density exponent
  float atmosphereIntensity{1.0f};
  vec3  atmosphereScatter{0.175f, 0.41f, 1.0f}; // Rayleigh-like per-channel ratio
  RenderedObject atmosphereObject;
  // Procedural cloud layer (photoreal deck painted on the sphere; both views)
  bool  cloudsEnabled{false};
  float cloudCoverage{0.45f};   // how much of the sky is cloud (1 = full deck)
  float cloudScale{6.0f};       // feature size (higher = smaller cells)
  float cloudBanded{0.0f};      // 0 = cumulus fields (Earth) … 1 = gas-giant bands
  float cloudTurbulence{0.5f};  // domain-warp swirl amount
  float cloudSoftness{0.18f};   // edge softness of the deck
  float cloudAltitude{0.02f};   // deck height (terminator offset, shadows)
  float cloudWhiteness{1.0f};   // 1 = white clouds; 0 = tinted by planet colour (bands)
  float cloudDrift{0.0f};       // drift speed (0 = static → RT stays cacheable)
  double cloudPhase{0.0};       // how far the clouds have drifted; advances with simulated time, recorded like spinRad

  // ---- Procedural surface (stars only) ----
  // Granulation, convection and a slow evolution, drawn in the RASTER view
  // only: RayTracerObject is a fixed 96 bytes with every spare lane already
  // taken, and a time-varying uniform would make rtDirty's memcmp differ every
  // frame and re-render the raytracer continuously. Contrast 0 = off, and the
  // star shader then takes exactly the path it always did.
  struct StarSurface {
    float contrast{1.0f};     // 0 = off
    float scale{55.0f};       // granules across the star (higher = finer)
    float evolve{0.05f};      // how fast the pattern churns
    float spots{0.35f};       // darker, cooler patches in the quiet regions
    float warp{1.0f};         // domain warp on the convection layer
  } starSurface;

  // ---- Procedural rings (planets only) ----
  // One shared proxy mesh drawn once per ring; every ring's geometry is built
  // from its own uniforms in ringVert, so adding a ring costs a draw call and
  // no memory.
  std::vector<PlanetRing> rings;

  // ---- Nebula (ObjectType::Nebula) ----
  // A recipe: everything below is deterministic from the seed and the knobs;
  // visualRadius is the volume's radius (AU). See nebulaFrag.glsl.
  struct NebulaParams {
    unsigned seed{7};
    int      palette{1};        // 0 natural (H-alpha pink, OIII teal), 1 Hubble (SII red, H-alpha green, OIII blue)
    float    emission{1.0f};    // overall brightness
    float    excitation{0.25f}; // reach of the ionising light, x radius
    float    dust{0.6f};        // dark-lane strength
    float    detail{1.0f};      // fine turbulence scale
    float    density{1.0f};     // how much gas
    int      lights{3};         // embedded hot stars (1..4)
    int      steps{40};         // march steps in the realistic view
    float    extent[3]{1.0f, 1.0f, 1.0f};   // box half-size, x radius (each <= 1)
    int      volumeRes{96};     // baked volume N^3
    int      sourceCloud{-1};   // -1 = recipe; else the cloud whose particles define the shape
    bool     sourceDirty{true}; // re-splat the source cloud (runtime)
  } nebula;
  void SyncNebulaToRender();    // push params + seeded lights into renderedObject; marks a rebake when the SHAPE changed
  unsigned long long nebulaShapeKey{0};
  RenderedObject ringMesh;
  void EnsureRingMesh();
  bool hasVisibleRings() const {
    for (const auto& r : rings)
      if (r.enabled && r.outerRadius > r.innerRadius) return true;
    return false;
  }

  // Visual size, decoupled from mass (mass only drives gravity).
  // Defaults to the old mass-derived formula at construction.
  float visualRadius{0.0f};

  float renderRadius() const { return visualRadius; }
  // Real-ish default radius in AU: 1 M☉ → solar radius (0.00465 AU),
  // Earth mass (3e-6 M☉) → ~Earth radius (4.3e-5 AU)
  static float defaultRadiusForMass(double m) {
    return (float)(0.00465 * std::pow(std::max(m, 1e-12), 0.4));
  }
  void  EnsureAtmosphere(float sizeExag = 1.0f); // (re)build shell mesh + shaders

  void SetVelocity(const vec3& velocity);
  // draw = false steps the body without drawing it; DrawOnly then draws it.
  // The split exists for the exploration camera lock: every body has to have
  // moved before the camera is carried along, and only then may any be drawn.
  void Update(const std::vector<PhysicsObject>& physicsObjetcs,
              const std::vector<PhysicsObjectStructure>& cloudSources,
              Renderer& renderer, bool draw = true);
  void DrawOnly(Renderer& renderer);
  PhysicsObject(const dvec3& velocity, const dvec3& position, double mass,
                const std::string& name = "Object",
                ObjectType shaderType = ObjectType::Planet,
                float temperature = 0.0f);

  // Timeline accessors
  unsigned int getTimeframe() const { return timeframe; }
  unsigned int getBufferSize() const { return static_cast<unsigned int>(frameStore.totalFrames()); }
  void setTimeframeAndRestore(unsigned int frame);
  void clearRecording();
  void clearKeepingStart() { const bool k = initialCaptured; clearRecording(); initialKept = k; }
  void startFromHere() { clearRecording(); initialCaptured = initialKept = false; spinHead = 0; }   // and a reset comes back to here
  // Restore the state from before the first simulated frame, then clear
  void resetToInitial();
  void poseSpin();

  // Allow main loop to propagate RAM budget
  void setRamBudget(size_t bytes) { frameStore.setRamBudget(bytes); }
  size_t ramBytes() const { return frameStore.ramBytes(); }
  size_t recordBytes() const { return frameStore.recordSize(); }
};
