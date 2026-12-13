#pragma once
#include <vector>
#include <cstdint>
#include "mathStructs.h"
#include "cloudLook.h"
#include "cloudParticle.h"

// ─────────────────────────────────────────────────────────────────────────────
// Procedural universe generation (see docs/universe.md)
// ─────────────────────────────────────────────────────────────────────────────
// Everything here is a pure function of a seed: the same seed always yields the
// same universe, so nothing needs storing. A galaxy is generated into ONE chunk
// — compact, with its own centre and extent — which makes each galaxy the unit
// the renderer culls and level-of-details, at no extra cost.

enum class GalaxyType { Spiral = 0, Elliptical = 1, Irregular = 2 };

// How a galaxy's stars are distributed. Lengths are fractions of the galaxy's
// radius (or of the disc scale length H where noted), so the same numbers
// describe a dwarf and a giant. Defaults are transcribed from
// templates/formations/generate_milky_way_real.py — the signed-off look — so a
// default-constructed shape IS the milky_way sample.
struct GalaxyShape {
  // Exponential disc scale length H, x radius. 0.146, not 0.06.
  //
  // The old value fitted a radial scale length of 4,762 ly where the real Milky
  // Way is ~8,480 ly (2.6 kpc), so the light sat in the inner 40% of a disc
  // whose truncation radius was already correct. Vertical sigma was right all
  // along (1,096 ly vs ~978), which is why the disc read as too TALL when it
  // was really not wide enough.
  //
  // 0.146 is MEASURED, not derived: H is not the fitted scale length, because
  // the 15% extended component flattens the outer profile. Scaling the old fit
  // arithmetically gave 0.107, which measures 6,543 ly — still 25% short.
  // Sweeping the real generator and fitting over 6-34 kly lands on 0.146.
  float discScale{0.146f};
  float extendedFrac{0.15f};   // stars drawn from the extended outer disc
  float extendedScale{4.5f};   // its scale length, ×H
  float armSpread{0.35f};      // arm gaussian width (radians)
  float armStrength{0.6f};     // chance an off-arm star is pulled onto an arm
  float armWinding{2.5f};      // log-spiral winding rate
  // ── What makes a spiral more than N equal arms ─────────────────────────
  // All off by default: with these at their defaults the generator draws the
  // same stars it always did. The Milky Way is two major arms, two minor ones,
  // wound at about 12 degrees, and the Sun sits in a spur between two of them;
  // equal arms at one strength cannot say any of that.
  int   armMinor{0};           // how many of the arms are minor ones (spread evenly among them)
  float armMinorStrength{0.4f};// a minor arm's pull, x armStrength
  float armPhase{0.0f};        // turns the whole arm pattern (radians)
  bool  armsFromBar{false};    // no arm pattern inside the bar: the arms start at its ends
  float spurFrac{0.0f};        // share of disc stars on spurs: short arm pieces between the arms
  int   spurCount{0};
  float spurLength{0.30f};     // how far one runs outward, in ln(radius)
  float spurWidth{0.03f};      // its blur, x radius
  float spurAtR{0.0f};         // one more spur, through this point of the disc (AU; 0 = none)
  float spurAtTheta{0.0f};     //   and this angle (radians, before inclination and roll)
  float thickness{0.02f};      // disc half-height, ×radius
  float flare{0.5f};           // extra thickness toward the rim
  float clusterFrac{0.18f};    // stars bound into arm-tied knots
  int   clusterCount{60};
  float clusterSpread{0.15f};  // knot radius, ×H
  float vFlat{46.0f};          // flat rotation speed (AU/yr)
  float rCoreFrac{0.0095f};    // rotation-curve rise scale, ×radius
  float velScatter{0.5f};      // random velocity scatter (AU/yr)

  // ── Bulge ────────────────────────────────────────────────────────────────
  // The central spheroid. There was none: the spiral path was a flat disc all
  // the way to r = 0, with the same sigma_z at the centre as at the rim. A
  // bulge is most of what makes a spiral read as a galaxy rather than a disc,
  // and the Milky Way's holds roughly 15-20% of the stellar mass.
  float bulgeFrac{0.15f};      // share of stars in the bulge
  float bulgeRadius{0.055f};   // effective radius, x disc radius (~2.7 kly at MW scale)
  float bulgeFlat{0.65f};      // z squash; the MW's bulge is boxy, not spherical
  float bulgeSersic{2.2f};     // r = Rb * u^sersic — steeper = more concentrated

  // ── Bar ──────────────────────────────────────────────────────────────────
  // The Milky Way is an SBbc and roughly a third of spirals are barred, so a
  // generator with no bar can never produce our galaxy. NOTE: this is a static
  // feature. A real bar is held together by orbital resonances we do not model,
  // so a barred galaxy left simulating will smear its bar away.
  float barFrac{0.0f};         // share of stars in the bar (0 = unbarred)
  float barLength{0.25f};      // semi-major axis, x disc radius
  float barWidth{0.30f};       // b/a of the bar
  float barAngle{0.0f};        // orientation in the disc plane (radians)

  // ── Elliptical / irregular ───────────────────────────────────────────────
  // These used to be hard-coded literals, so every elliptical in a universe was
  // the same galaxy at a different orientation, and every irregular was the
  // same 5-fold pinwheel at exactly 72 degrees.
  float ellipB{0.70f};         // b/a  — with c/a spans the E0-E7 sequence
  float ellipC{0.55f};         // c/a
  float ellipSersic{2.2f};     // r = R * u^sersic
  int   irrLumps{5};           // star-forming knots in an irregular
  float irrSpread{0.12f};      // their blur, x radius
};

struct GalaxyDesc {
  dvec3       position{};        // universe-space centre (AU)
  float       radius{1.0f};      // disc/effective radius (AU)
  GalaxyType  type{GalaxyType::Spiral};
  uint32_t    seed{0};
  float       inclination{0.0f}; // radians
  float       roll{0.0f};        // radians
  int         arms{2};
  GalaxyShape shape{};
};

// One thing a galaxy CONTAINS, beyond its stars: the central black hole, or a
// nebula somewhere in the disc. Like GalaxyDesc this is a descriptor, derived
// on demand from the galaxy's own seed and never stored — a universe stays a
// few bytes however much is inside it.
//
// Position is GALAXY-LOCAL. It is turned into a world position only when the
// thing is materialised, and only for galaxies close enough to matter: at
// 46 Gly a double's ULP is 0.5 AU, so an absolute position out there is
// quantised to about half an AU. That is invisible for a black hole (its own
// horizon is smaller) or a nebula (light-years across), and it is why this
// slice covers those two and not planets — a planet 1 AU from its star would
// be placed 50% wrong and would jump as it orbits. Planets need per-object
// local frames first (docs/universe.md, "Technical constraints").
struct GalaxyContent {
  enum class Kind { BlackHole, Nebula, Star, Planet };
  Kind     kind{Kind::BlackHole};
  // `origin` is the LOCAL FRAME's origin in galaxy-local AU, `offset` the exact
  // position inside it. A star and its planets share one origin, so their
  // separations survive at any distance: the origin absorbs the half-AU
  // quantisation of a double out at 46 Gly, and the offset — a small number —
  // stays exact. A black hole sits at the galaxy's centre with no offset.
  dvec3    origin{};
  dvec3    offset{};
  double   mass{0.0};         // solar masses
  float    radius{0.0f};      // AU: Schwarzschild radius, nebula volume, or body radius
  float    temperature{0.0f}; // K (stars)
  vec3     color{0.55f, 0.25f, 0.15f};
  uint32_t seed{0};
  // Identity, stable for the life of the universe — a slot is matched to its
  // content by this, and an edit is remembered against it. Recipe contents
  // (the hole, the nebulae) are numbered from 0; a system's bodies are keyed
  // by the STARFIELD STAR they belong to, which is what makes them the stars
  // you can actually see rather than arbitrary spots in the disc.
  int      key{0};
  int      starIndex{-1};     // index into the galaxy's own star field, -1 if not a system body
  int      orbitIndex{-1};    // 0-based orbit; named b, c, d... as exoplanets are
  // ── Variety (UniverseParams::variety > 0 only) ──
  float    variety{0.0f};     // the universe's setting, carried so the LOOK can be derived from `seed`
  bool     irregular{false};  // a lumpy small body, not a sphere
  bool     companion{false};  // the system's second sun (or hole)
  int      moonOf{-1};        // orbitIndex of the planet this is a moon of, -1 = none
  int      slot{-1};          // position in the star's key block for bodies that are not plain planets
  // ── Motion (filled by SetSystemMotion) ──
  dvec3    velocity{};        // AU/yr, in the system's own frame
  double   orbitYears{0.0};   // period of its orbit round its parent; 0 = it does not orbit (the system's primary)
  double   paceYears{0.0};    // the time scale worth watching it at: its own orbit, or for the primary its nearest planet's
};

// The speeds that put a generated system in orbit: every body on a circular
// orbit round its parent (a moon round its planet, everything else round the
// primary, counting the companion's mass for what lies outside it), in the
// plane its generated position already lies in, and the whole system at rest
// as a whole. From there it is simulated like any other bodies. `sys` from
// `first` on must be ONE system, as GenerateStarSystem appends it.
void SetSystemMotion(std::vector<GalaxyContent>& sys, size_t first);

// Key layout. A galaxy has at most a few thousand recipe contents and up to
// millions of stars, so systems start well above the recipe range and each
// star owns a small block: the star itself, then its planets.
inline constexpr int kUniRecipeKeys   = 1 << 12;   // hole + nebulae live below this
inline constexpr int kUniOrbitsPerStar = 32;       // star + up to 31 planets
inline int UniStarKey(int starIndex)             { return kUniRecipeKeys + starIndex * kUniOrbitsPerStar; }
inline int UniPlanetKey(int starIndex, int orbit) { return UniStarKey(starIndex) + 1 + orbit; }

// A CLUSTER: a small cloud a galaxy contains, beyond its own stars. The same
// kind of object a galaxy is, with its own shape and its own look, which is
// what lets one cloud type stand for very different things: a knot of stars, a
// glowing nebula, a patch of dust that blots out what is behind it, or the
// ring of matter round an oversized black hole. Like every other content it
// is a descriptor derived from the galaxy's seed, never stored.
// (The volumetric Nebula objects are separate and still generated.)
struct GalaxyCluster {
  enum class Kind { Ring, Stars, BrightNebula, DarkNebula };
  Kind     kind{Kind::Stars};
  int      key{0};            // stable within its galaxy: 0 = the ring, 1.. = the rest
  dvec3    origin{};          // galaxy-local AU
  float    radius{1.0f};      // AU
  float    holeRadius{0.0f};  // the hole a ring circles (drawn radius, AU)
  uint32_t seed{0};
  int      particles{2000};
  float    temperature{4500.0f};
  CloudLook look;             // every setting given: a cluster does not follow the project
};

struct UniverseParams {
  uint32_t seed{82947291u};
  float    radiusGly{46.0f};     // extent of the generated volume
  int      galaxyCount{2000};
  int      starsPerGalaxy{15000};
  float    clustering{1.0f};     // 0 = uniform, 1 = cosmic-web-ish clumping
  float    popSpiral{0.58f}, popElliptical{0.27f}, popIrregular{0.15f};
  // ── What a galaxy contains besides stars ──
  bool     centralBlackHoles{true};   // a supermassive hole at each galaxy's centre
  int      nebulaePerGalaxy{2};       // 0 = none
  int      planetsPerSystem{4};       // 0 = stars have no planets
  // How far generation strays from "a star and some bare planets". 0 = exactly
  // that (and exactly what a universe saved before this existed loads as).
  // ~0.3 = plausible: air, clouds, rings, moons, asteroids, binaries, the odd
  // stellar black hole. 1 = anything goes.
  float    variety{0.0f};
  // Clusters a galaxy contains (see GalaxyCluster), besides the ring an
  // oversized hole gets. 0 = none, which is also what an old file loads as.
  int      clustersPerGalaxy{0};
  // Baked volume resolution for a GENERATED nebula. The default 96 is meant
  // for a nebula you fly into; out here they are tens of pixels across, and
  // 96^3 RGBA16F is 7.1 MB of VRAM EACH — 42 of them is ~300 MB. 48 is 0.9 MB.
  int      nebulaVolumeRes{48};
  // How many generated bodies may be REAL objects at once. They live in a pool
  // that is allocated once and recycled in place, so this is a hard memory
  // bound: a PhysicsObject carries a 32x32 sphere, ~192 KB, so 64 is ~12 MB.
  // Materialising one black hole per galaxy instead would be ~700 MB.
  int      liveObjectBudget{256};
};

// Galaxy positions + types for a universe seed. Cheap: descriptors only.
void GenerateUniverseGalaxies(const UniverseParams& p, std::vector<GalaxyDesc>& out);

// What ONE galaxy contains, from its own seed. Cheap and pure: call it per
// galaxy whenever needed rather than storing the result.
void GenerateGalaxyContents(const GalaxyDesc& g, const UniverseParams& p,
                           std::vector<GalaxyContent>& out);

// The system around ONE of a galaxy's own stars: the star itself plus its
// planets, appended to `out`. `starLocal` is that star's position in
// galaxy-local AU, straight out of the star field, so what you fly at is what
// materialises. Deterministic from the galaxy seed and the star's index — the
// star generator's prefix property guarantees star i is the same star at any
// level of detail, so a system does not change identity as the LOD climbs.
void GenerateStarSystem(const GalaxyDesc& g, int starIndex, const dvec3& starLocal,
                        int planetsPerSystem, std::vector<GalaxyContent>& out,
                        float variety = 0.0f);

// The clusters ONE galaxy contains, and the particles of one of them (in the
// cluster's own frame, already turned to the galaxy's plane). Both pure and
// cheap; nothing is kept.
// Where something that goes round a galaxy on its own (a nebula, a cluster) is
// after the galaxy has been simulated for `years`: a circular orbit at the
// galaxy's rotation speed for its radius, turning the way the stars do, in the
// plane its generated place lies in. `local` and the result are galaxy-local.
// years = 0, or a place at the centre, returns it unchanged.
dvec3 GalaxyOrbitAt(const GalaxyDesc& g, const dvec3& local, double years);

void GenerateGalaxyClusters(const GalaxyDesc& g, const UniverseParams& p,
                            std::vector<GalaxyCluster>& out);
void GenerateClusterParticles(const GalaxyDesc& g, const GalaxyCluster& c,
                              std::vector<CloudParticle>& out);

// A look for a whole galaxy, from its seed: every dial the cloud creator's
// Random button rolls, in the same ranges. `amount` (0..1) is how far THIS
// galaxy strays; the caller scales it by the universe's Variety and blends the
// look toward it from the project's own, so at Variety 0 nothing changes.
CloudLook GalaxyLookFromSeed(uint32_t seed, float& amount, float& temperature);

// How many stars ONE galaxy has, by its size: starsPerGalaxy is what the
// middle galaxy of a universe gets (27 000 ly in radius), a dwarf has 0.4 of
// it and a giant (80 000 ly and up) three times it. Brightness here is points
// drawn, so a dwarf is also fainter; what a giant's extra stars buy is set
// where the galaxy is made (softRef, lightCount).
int GalaxyStarCount(const GalaxyDesc& d, int starsPerGalaxy);

// Star positions for ONE galaxy, in galaxy-local AU. Deterministic in desc.seed,
// and a proper PREFIX: the first N stars are identical at any count, which is
// what lets the LOD ladder rebuild a galaxy denser without re-rolling it.
// velOut (optional) receives matching rotation-curve velocities in AU/yr; it is
// drawn from a separate RNG stream so requesting it cannot shift positions.
void GenerateGalaxyStars(const GalaxyDesc& d, int starCount, std::vector<vec3>& out,
                         std::vector<vec3>* velOut = nullptr);
