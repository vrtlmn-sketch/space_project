#pragma once
#include <vector>
#include <algorithm>
#include <string>
#include <memory>
#include <future>
#include <cstdint>
#include "renderedObject.h"
#include "mathStructs.h"
#include "renderer.h"
#include "physicsObjectStructure.h"
#include "cloudParticle.h"
#include "octree.h"
#include "frameStore.h"

// Compute method enum
enum class CloudComputeMethod {
  CPU = 0,
  BarnesHutGPU = 1
};

class CloudObject
{
private:
  std::unique_ptr<FrameStore> frameStore;  // lazy-init after particle count is known
  // Particle state captured just before the first simulated frame
  std::vector<ParticleSnapshot> initialSnaps;

  // Helper: ensure frameStore exists with the right record size.
  void ensureFrameStore();

  // ── Barnes-Hut GPU resources ──
  bool   gpuInitialized{false};
  unsigned int bhProgram{0};       // compute shader program (GLuint)
  unsigned int particleSSBO{0};    // SSBO binding 2: particle pos+vel
  unsigned int treeSSBO{0};        // SSBO binding 3: octree nodes
  unsigned int bigBodySSBO{0};     // SSBO binding 4: big bodies

  // Uniform locations
  int locParticleCount{-1};
  int locNodeCount{-1};
  int locBigBodyCount{-1};
  int locG{-1};
  int locDt{-1};
  int locSoftening2{-1};
  int locHaloVFlat{-1}, locHaloRCore{-1};
  int locHaloCount{-1};
  int locSelfHaloOwner{-1}, locHaloMergeStrength{-1};
  int locTheta{-1};
  int locFrameOffset{-1};
  int locBase{-1};

  Octree octree_;

  void initGPU();
  void destroyGPU();
  void uploadParticlesToGPU();
  void readbackParticlesFromGPU();
  void dispatchBarnesHut(const std::vector<PhysicsObjectStructure>& bigBodies, float simSpeed = 1.0f);
  // Dispatch this cloud's particles against an externally-built (shared) octree.
  // simOrigin is the shared sim frame's origin: the SSBO holds CLOUD-LOCAL
  // positions and the shader bridges frames via uFrameOffset.
  void dispatchAgainstTree(unsigned int sharedTree, int nodeCount,
                           unsigned int sharedBigBody, int bigBodyCount,
                           unsigned int sharedHalo, int haloCount,
                           int selfHaloOwner, float haloMergeStrength, float simSpeed,
                           const dvec3& simOrigin,
                           int base = 0, int count = -1, bool readback = true);

  // Turn a chunk-rendered galaxy into a real particle cloud (positions +
  // rotation-curve velocities from its own generator) so physics, picking and
  // the RT path work on it exactly like a hand-made cloud. If simulated data
  // already exists (a demoted galaxy), it is reused — never regenerated.
  void materializeGalaxy();

  // Append a spherical dark-matter halo of heavy, invisible particles that
  // reproduce this cloud's rotation curve (haloVFlat/haloRCore), so the galaxy
  // is bound by REAL mass in the shared octree instead of an analytic term —
  // making galaxy-galaxy attraction and mergers emerge from one force law.
  // No-op if there is no halo, no stars, or DM already exists. They live in the
  // tail of cloudParticles and render only in the debug view (see renderCloud).
  // Drop the dark-matter tail (physics off / rebuilding chunks); regenerated
  // from the halo params next time the cloud simulates.
  void stripDarkMatter();

  // Shared Barnes-Hut resources: one octree spanning every simulated cloud so
  // separate formations gravitate on each other. Built/stepped in lockstep by
  // SimulateSharedForward (below). App-lifetime GPU objects.
  static unsigned int s_sharedTreeSSBO;
  static unsigned int s_sharedBigBodySSBO;
  static unsigned int s_sharedHaloSSBO;
  static Octree       s_sharedOctree;

public:
  // Advance all GPU Barnes-Hut clouds one tick forward, sharing a single octree
  // so formations interact. Call once per frame, before the per-cloud Update().
  // A galaxy's stars and their identities worked out on another thread before
  // it is made real (see GalaxyPrep in cloudObject.cpp). True once they are
  // ready, or where nothing is prepared ahead (it has particles already, or
  // sGalaxyPrepAsync is off); asking is what starts the work.
  static bool sGalaxyPrepAsync;
  static bool GalaxyPrepReady(const CloudObject& c);
  // How many steps everything may take this frame, so a simulating cloud does
  // not stall it (see SimPace in cloudObject.cpp). Call before anything reads
  // renderer.framesThisTick; `allow` false leaves the count as asked.
  static int PaceSim(std::vector<std::unique_ptr<CloudObject>>& clouds, Renderer& renderer,
                     int wanted, bool allow);
  static void SimulateSharedForward(std::vector<std::unique_ptr<CloudObject>>& clouds,
                                    const std::vector<PhysicsObjectStructure>& bigBodies,
                                    Renderer& renderer);

  unsigned int timeframe{};
  unsigned long long editId{0};   // which cloud this is to the edit history; 0 = not seen by it yet
  RenderedObject renderedObject;
  // DOUBLE: a cloud may sit anywhere from 1 AU to universe scale (~1e15 AU),
  // where a float resolves to ~1e8 AU — coarser than an entire galaxy.
  dvec3 position;
  vec3 rotationDeg{0.0f, 0.0f, 0.0f};  // cloud orientation (Euler X/Y/Z degrees)

  // When false, the cloud is not gravity-simulated; its centre + orientation
  // are driven by timeline keyframes instead (animated on playback).
  bool simulatePhysics{true};
  std::vector<CameraKeyframe> keyframes;
  std::string name;            // display name (hierarchy); empty = "Cloud N"
  std::string description;     // free text, shown by the Explore search; edited in the inspector
  bool universeMember{false};  // generated by a universe -> grouped under it
  // Stable id v1 for universe persistence: which Create-Universe press made
  // this galaxy, and its index in that generation. -1 = not universe-made.
  int uniRecord{-1};
  int uniIndex{-1};
  // A CLUSTER a universe galaxy contains (GalaxyCluster): which galaxy and
  // which of its clusters. Such a cloud has uniRecord set and uniIndex -1, so
  // it is neither saved as a plain cloud nor taken for a galaxy; it is rebuilt
  // from the seed whenever its galaxy is near.
  int uniClusterGal{-1};
  int uniClusterKey{-1};
  dvec3 cardPosLast{};        // where it was drawn last frame: a cluster that moves gets no card
  // The temperature it is drawn with: a universe galaxy that has not been
  // given one takes its seeded colour, by the same amount as its seeded look.
  // Nothing about this galaxy has changed since it went into a kept far field
  // (Renderer::farCache), so a frame can pass over it without an Update.
  bool farUnchanged() const {
    const RenderedObject& ro = renderedObject;
    return !simulatePhysics && !nearPromoted && !demoteToChunks && keyframes.empty() &&
           ro.isStarfield && ro.starChunks.size() == 1 && ro.starBudgetOverride == ro.starChunks[0].count &&
           std::min(ro.starChunks[0].count, ro.farBakedCap) == ro.farBakedN &&
           position.x == ro.coordinates.x && position.y == ro.coordinates.y && position.z == ro.coordinates.z &&
           rotationDeg.x == ro.rotationDeg.x && rotationDeg.y == ro.rotationDeg.y && rotationDeg.z == ro.rotationDeg.z &&
           drawTemperature() == ro.cachedTemperature && renderMode == ro.cachedRenderMode && !ro.look.any();
  }
  float drawTemperature() const {
    const RenderedObject& ro = renderedObject;
    if (ro.seedLookAmount > 0.0f && temperature == 4500.f)
      return 4500.f + (ro.seedTemperature - 4500.f) * ro.seedLookAmount;
    return temperature;
  }
  // Set when a galaxy is promoted to particles: turning physics back off
  // rebuilds the cheap chunked render cache FROM THE PARTICLES (which stay —
  // after a simulation they, not the generator recipe, are the truth).
  bool demoteToChunks{false};
  // Close enough that the cheap chunked stand-in is no longer good enough:
  // render it through the ORDINARY cloud pipeline instead — the same path a
  // hand-made cloud uses, so a galaxy up close IS a normal cloud rather than
  // something tuned to resemble one.
  bool nearPromoted{false};
  // True once a physics step has actually moved this cloud's particles. A
  // clean promote->demote round-trip (nothing ever simulated) returns to the
  // recipe instead of freezing the galaxy as data.
  bool simDirty{false};
  // How long this cloud has been simulated, for what rides round it by formula
  // (a galaxy's nebulae and clusters). Follows the playhead back and forth.
  double playedBase{0.0}, playedStepYears{0.0}, playedStart{0.0};
  // Dust that follows the stars as they stand (updateLiveDust).
  double   patternOmega{0.0};        // how fast the cloud turns as a whole, rad/yr about its axis
  double   patternSpeed{0.0};        // rms speed of its particles, AU/yr
  unsigned patternGen{~0u};          // the identity freeze the two, and dustRate, were measured for
  std::vector<float>    dustRest;    // where each star stood when the identities froze (x, y, z)
  std::vector<uint32_t> dustNbr;     // kDustNbr stars that stood around it then; ~0u = none
  size_t   dustCount{0};             // how many of the stars carry dust puffs (the first so many)
  std::vector<float>    anchorCrowd[2];   // per anchor: the crowding measure, and how scattered (0..63)
  std::vector<uint8_t>  anchorRho[2];
  void measureDustPull(const std::vector<CloudParticle>& pts, int k);
  unsigned identitySeen{~0u};        // the freeze identityYears / identityFrame belong to
  double   identityYears{0.0};       // years played when the identities froze
  long     identityFrame{0};
  double   dustPrevYears{0.0};       // ...as of the last look, which is when a freeze since then happened
  long     dustPrevFrame{0};
  long     anchorFrame[2]{-1, -1};   // the recorded frame each dust anchor was taken at
  long     crowdOwed[2]{-1, -1};     // ...and the frame its crowding is still to be measured for
  int      crowdJobAnchor{0};
  long     crowdJobFrame{-1};
  unsigned crowdGen{0};
  std::shared_ptr<std::future<RenderedObject::IdentityPrep>> crowdJob;
  void updateLiveDust();
  bool particlesAtFrame(long frame, std::vector<CloudParticle>& out) const;
  double playedYears() const { return playedBase + (double)timeframe * playedStepYears; }
  float  uniClusterHostR{0.0f};  // its galaxy's radius when it was made or last resized
  dvec3  uniClusterLocal{};      // a cluster's generated place in its galaxy
  int    uniClusterHost{-1};     // and where that galaxy is in the cloud list (checked before use)
  // ── Multi-scale regime (see dynamics.h) — derived every frame, never saved ──
  // Rigid = the cloud's own dynamical time is unresolved at the current step
  // (thousands of internal orbits per frame: phase-mixed), so its particles
  // freeze and the cloud moves as ONE body: centre of mass on a Kepler orbit
  // around its parent (a heavier object or cloud), or coasting if it has none.
  int    dynParent{-1};          // -1 none; >=0 object index; <0 (-2-k) cloud k
  bool   dynRigid{false};
  bool   dynStill{false};        // far too slow to see at this step: not stepped (dynamics.h)
  unsigned int coastHead{0};     // furthest frame reached while rigid or still (no frames are recorded then)
  double dynStepYears{0.0};      // the step it was last carried with
  int    dynSubsteps{1};         // internal integration sub-steps per frame (>=1)
  double dynT{0.0};              // internal dynamical time 2π·median r / median v (yr)
  double dynMu{0.0};
  dvec3  dynRelPos0{}, dynRelVel0{};
  double dynElapsed{0.0};
  dvec3  dynComVel{};            // mean particle velocity, world frame (the cloud's drift)
  dvec3  dynComWorld{};          // centre of mass, world frame
  double dynMass{0.0};           // total particle mass
  int    dynTCounter{0};         // T/COM/mass are O(n): refreshed every few frames
  std::string formationFile;  // empty = procedural generation
  CloudComputeMethod computeMethod{CloudComputeMethod::BarnesHutGPU};
  float barnesHutTheta{0.5f};
  // Materialise the halo as real (invisible) dark-matter particles when this
  // cloud simulates, so it stays bound and can collide/merge with others. On by
  // default for galaxies; turn off for a plain cloud that needs no halo.
  bool  useDarkMatterHalo{true};
  float temperature{4500.f};      // Kelvin — blackbody colour for particles
  int   renderMode{0};            // 0=Points, 1=Nebula
  float nebulaScatterScale{0.4f}; // Beer-Lambert dTau multiplier (nebula mode)
  float particleSizeSpread{0.0f}; // 0=uniform radius, 1=multi-scale mix (clumpiness)
  float scale{1.0f};              // virial scale applied at spawn time (stored for inspector sync)

  void applyVirialScale(float s); // scale positions by s, velocities by 1/sqrt(s)
  // The live cloud made k times as large, as it stands. A universe galaxy keeps
  // its rotation speed (its curve is flat); any other cloud slows with size, the
  // rule its saved scale is loaded by. Clears the recording.
  void Resize(float k);
  void Update(Renderer& renderer, const std::vector<PhysicsObjectStructure>& physicsObjects);

  // Procedural generation constructor (existing)
  CloudObject(const vec3& position, int objectCount, float (*distributionFunc)(float x, float y, float z), const vec3& size);

  // Formation file constructor
  CloudObject(const vec3& position, const std::string& formationPath);

  // Direct particle constructor (procedural generation)
  CloudObject(const vec3& position, std::vector<CloudParticle> particles);

  ~CloudObject();

  void SetShaders(const std::string& vertShaderPath,const std::string& fragShaderPath);
  // Returns the number of live particles (for UI display)
  int particleCount() const { return renderedObject.cloudParticleCount(); }

  // Centroid and bounding radius of the particle cloud (world space)
  // WORLD-space centre and radius, in double. Callers use this to aim the
  // camera, so it must be absolute: returning cloud-LOCAL coordinates (as this
  // once did) sends Locate to the origin for anything not sitting there.
  void boundsEstimate(dvec3& center, double& radius) const;
  mutable double   boundsKept[4]{0, 0, 0, 0};    // boundsEstimate's last answer for a particle cloud: centroid (local) and radius
  mutable unsigned boundsKeptVersion{0};         // the renderedObject.positionsVersion it was worked out at (0 = none)
  mutable size_t   boundsKeptN{0};

  // World-space centre of mass + total mass of the particles. Returns false if
  // the cloud is empty. Lets the cloud pull back on the big bodies (one COM
  // point mass), the reciprocal of big bodies pulling on cloud particles.
  bool gravitySource(vec3& comWorld, float& totalMass) const;

  // Timeline accessors
  unsigned int getTimeframe() const { return timeframe; }
  unsigned int getBufferSize() const { return std::max(frameStore ? static_cast<unsigned int>(frameStore->totalFrames()) : 0u, coastHead); }
  void setTimeframeAndRestore(unsigned int frame);
  void clearRecording();
  void startFromHere();                 // and a reset comes back to here
  // Scale every particle's mass so the cloud's own gravity matches its
  // velocities (GM/r = v^2 at the median radius): a formation that would fly
  // apart or collapse becomes one that holds together under simulation. The
  // ratio v_rms/v_circ it reports is 1 when balanced.
  double virialRatio() const;        // v_median / v_circ(G M_total, r_median); 0 = unknown
  void   virializeMasses();
  void   scaleMasses(float f);
  float  massScale{1.0f};            // what the masses have been multiplied by since they were loaded
  // Fit the halo (haloVFlat, haloRCore) to the particles' own tangential
  // speeds about their angular-momentum axis: binned medians, least squares on
  // v = vFlat·r/(r+rc). Returns false (halo left at 0) if the cloud does not
  // rotate. Runs once at load when the project carries no halo keys.
  bool   fitHaloFromVelocities();
  bool   haloResolved{false};        // set once the halo is known (from file, recipe or fit)
  // Restore the state from before the first simulated frame, then clear
  void resetToInitial();

  // Allow main loop to propagate RAM budget
  void setRamBudget(size_t bytes) { if (frameStore) frameStore->setRamBudget(bytes); }
  size_t ramBytes() const { return frameStore ? frameStore->ramBytes() : 0; }
  size_t recordBytes() const { return frameStore ? frameStore->recordSize() : 0; }
};
