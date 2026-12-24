#pragma once
#include <cstdint>
#include <memory>
#include <vector>
#include "mathStructs.h"
#include "surfaceGen.h"

// Ways the ground view is drawn faster, each of which can be switched while
// running (Quality & Speed -> Ground View) to see what it does.
struct LandFast { bool ground{true}, trees{true}, shadows{true}, sky{true}, hidden{true}, water{true}, cloudLight{true}, follow{true}, air{true}, high{true}; float reliefFar{4.0f}; float groundSize{0.75f}; };
extern LandFast gLandFast;

// A landing site: the ground around one point on a planet, generated from the
// planet's surface recipe and drawn at walking height. See landing.cpp.
constexpr int kLandMtnN = 80;     // the mountain map is this many cells a side

struct LandInputs {
  SurfaceRecipe recipe;
  double   radiusM{1.0e6};
  float    siteSeed[3]{0, 0, 0};                        // the region's own offset into the fine noise
  dvec3    p0{0, 1, 0}, east{1, 0, 0}, north{0, 0, 1};   // site frame in the planet's own space
  // The region the site is in: a point of the planet and its east and south.
  // The ground is laid out in this frame, so every site of a region holds the
  // same ground where they overlap (see landGenFrag.glsl). gO is the site's
  // centre in it, metres.
  dvec3    anchor{0, 1, 0}, aEast{1, 0, 0}, aSouth{0, 0, 1};
  double   gO[2]{0, 0};
  bool     quick{false};          // no erosion: built in about a second, for the ground that follows a flying camera
  bool     follow{false};         // a quick site whose levels each slide with the camera: only the strip that comes into view is made
  double   folEyeM{0.0};          // a following site begun from this high up: only the levels of use from there are made at first (the rest when wanted)
  bool     glade{true};           // a clearing in the forest round the middle: for a place landed on, not for ground flown over
  bool     picSea{false};         // the planet's picture says where the water is, point by point
  bool     hasAir{false};
  bool     ocean{false};          // the landing point is open water (textured planets)
  float    ice{0.0f};
  unsigned planetTex{0};
  // What a pictured planet's picture says, worked out once (PlanetReading):
  // its colour with painted shadows taken out, and in alpha where its seas
  // are (a world with air) or its relief as the picture's light and dark
  // show it (an airless one). Ground, far ground and the CPU all go by it.
  unsigned readTex{0};
  float    picRelief{0.0f};       // how strongly that relief is raised, 0 = none
  // Measured heights (a <picture>_height.r16 beside the planet's picture): two
  // squares of them round the site, hgtN cells a side on the region's lattice,
  // metres above the planet's datum, two floats a cell: the first at the widest
  // level's texel, the second four times finer for the level under it (where
  // the file is that fine; hgtCell2 = 0 where it is not). With them the widest level IS these
  // heights: sea where they are under 0 (a world with air), craters and
  // ranges where the planet has them.
  std::shared_ptr<const std::vector<float>> hgt;
  int      hgtN{0};
  double   hgtCell{1.0};
  double   hgtO[2]{0, 0};         // the first cell's index on the lattice
  double   hgtCell2{0.0};
  double   hgtO2[2]{0, 0};
  float    hgtLam{0.0f};          // nothing wider than this (metres) is made up: the heights have it
  vec3     planetColor{0.5f, 0.45f, 0.4f};
  uint32_t seed{1};
  float    plants{0.0f};          // 0 = nothing grows here
  bool     pictured{false};       // the globe's picture says where it is green
  float    forest{0.0f};          // how wooded the country round the landing point is, 0..1
  float    warmth{0.6f};          // 0 = cold (conifers), 1 = hot (palms)
  float    climate{1.0f};         // how well things grow at this spot, 0..1 (generated planets)
  // Mountains. A pictured planet says where its ranges are (mtnMap, 20 x 20
  // cells of the region's frame, the first at mtnO, each mtnCell metres); a
  // generated one has them in its own height function.
  bool     mtnFromMap{false};
  std::vector<float> mtnMap;
  double   mtnCell{1.0};
  double   mtnO[2]{0, 0};
  bool     snowOn{false};
  float    snowLine{1e9f}, treeLine{1e9f};   // metres, as the ground's heights are measured
  float    lapse{0.0f};           // warmth lost per metre of height
};

struct LandFrame {
  double camSite[3]{0, 0, 0};     // x east, y up (metres above the landing point), z south
  float  view[9]{1,0,0, 0,1,0, 0,0,1};   // local -> view, row-major
  float  fovYRad{0.8f};
  int    targetW{1}, targetH{1};
  unsigned targetFbo{0};
  float  camAltM{2.0f};           // above the planet's sphere, for the air
  vec3   sunDir{0, 1, 0};         // local
  vec3   sunCol{1, 1, 1};         // colour / d^2
  float  fade{1.0f};              // coming down or going up: how much of the picture the sky (air and clouds) is yet
  float  groundFade{1.0f};        // and how much the ground is: it comes in lower down than the sky does
  // High over a world the sky is drawn about the point under the camera, over
  // the globe, with no ground at all (skyOnly) or with ground that is only
  // part of the picture yet.
  bool   skyOnly{false};
  bool   live{false};             // the main view's own frame, one after another: sky may be kept from the last one
  bool   hasSky{false};           // the four below are set
  float  skyView[9]{1,0,0, 0,1,0, 0,0,1};   // (east, up, south) at the point under the camera -> view
  vec3   skySun{0, 1, 0};
  float  skyAltM{2.0f};
  double fr[3][3]{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};   // those axes in the planet's own space
  double radiusM{0.0};            // skyOnly: there is no site to ask
  bool   hasAir{true};
  float  dim{1.0f};               // dusk and night: the ground and air are drawn this much darker, the stars are not
  float  sunSize{0.0093f};        // angular diameter, radians
  vec3   fillDir[3];
  vec3   fillCol[3];
  int    fillCount{0};
  // air
  float  thickM{1.0f}, falloff{4.0f}, intensity{1.0f};
  vec3   scatter{0.175f, 0.41f, 1.0f};
  int    debug{0};
  float cloudCover{0.0f}, cloudWhite{1.0f}, cloudDrift{0.0f}, cloudSoft{0.18f};   // 0 cover = no clouds
  vec3  cloudTint{1, 1, 1};
  // The globe's own cloud deck (its scale, bands, swirl): where it shows cloud
  // from space is where the sky is clouded here.
  bool  cloudGlobe{false};
  float cloudScale{6.0f}, cloudBanded{0.0f}, cloudTurb{0.5f};
  int   blastN{0};                        // blasts moving the deck (cloud_blast.glsl), in the planet's own axes
  float blastA[16]{}, blastB[16]{};
  float timeS{0.0f};          // seconds, for waves and swaying plants
  float cloudTimeS{0.0f};     // seconds of wind: runs faster while time is played fast
  vec3  glintDir[3];          // other worlds bright enough to lay a path on water (local), and their light here
  vec3  glintCol[3];
  int   glintCount{0};
};

class LandingSite {
 public:
  bool   Build(const LandInputs& in);
  bool   Begin(const LandInputs& in);           // start building (or find it already built); then Step until Ready
  bool   Step(double budgetMs);
  bool   Building() const;
  float  Progress() const;                       // 0..1 through the build
  // The same, with the site that is there left standing and drawn until the
  // new one is whole: Step as usual, and Swap once NextReady.
  bool   BeginNext(const LandInputs& in);
  bool   NextReady() const;
  bool   NextIs(const LandInputs& in) const;     // being built, or built and waiting, for these inputs
  bool   Is(const LandInputs& in) const;         // the site that is standing was built for these inputs
  void   CancelNext();
  bool   Swap();
  void   Destroy();
  void   MarkUsed(bool on = true);               // stood on: worth keeping in memory after leaving
  void   Prewarm();                              // what every site needs and no site owns: programs, meshes, tree models
  bool   Ready() const { return ready; }
  float  Height(double x, double z) const;       // metres, from the planet's own level
  double WalkLimit() const;                      // how far from the centre the ground is worth walking
  // Ground that follows the camera (LandInputs::follow): the camera's place in
  // the site, its height over the ground and its speed, once a frame.
  bool   Following() const;
  void   Follow(double x, double z, double eyeM, double speedMS, double dtS, bool advance, double lookX, double lookZ, double lookM);
  double FollowReach() const;                    // how far from its middle a following site is good for
  void   RegionOf(double x, double z, double g[2]) const;    // a site point in the region's frame
  void   SetMountains(const std::vector<float>& map, double cellM, const double o[2]);
  void   Render(const LandFrame& f);             // over whatever is bound in f.targetFbo
  unsigned CoverTex() const;                     // the ground as last drawn: alpha over 0.5 where there is ground or water
  bool     HidesSpace() const;                   // the frame just drawn covered all of space: a full daylight sky and the ground
  unsigned SkyCoverTex() const;                  // the sky as last drawn (alpha = how much of space the air hides), or 0
  const LandInputs& Inputs() const { return in; }
  static double TopHalfExtentM(double radiusM);  // half the width of the widest level

 private:
  struct Impl;
  Impl* impl{nullptr};
  LandInputs in;
  bool ready{false};
  void dropStanding();
};
