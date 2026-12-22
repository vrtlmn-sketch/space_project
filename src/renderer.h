#pragma once
#include <array>
#include <map>
#include <cstdlib>
#include <cstdio>
#include <cmath>
#include <chrono>
#include <glad/gl.h>
#include <GLFW/glfw3.h>
#include <iostream>
#include <vector>
#include <memory>
#include <fstream>
#include <string>
#include <functional>
#include <unordered_set>
#include <unordered_map>
#include <cstring>

#include "renderedObject.h"
#include "mathStructs.h"
#include "vimEditor.h"
#include "rayTracerObject.h"

// Forward declarations to avoid circular include (physicsObject.h includes renderer.h)
class PhysicsObject;
class GridObject;
class CloudObject;
class LineObject;
struct ImVec4;
struct ImVec2;
struct ImFont;

// ---- Keypoint on the timeline ----
struct Keypoint {
  unsigned int frame{};
  std::string  label{"Key"};
};

// ---- Camera keyframe on the timeline ----
struct CameraKeyframe {
  unsigned int frame{};
  double pos[3]{};
  float rotation{};
  float pitch{};
  float roll{};
  float zoom{45.0f};
  // The camera orientation as a MATRIX (row-major 3x3), stored directly so
  // playback restores the exact aim. The Euler mirror above round-trips through
  // matrix→angles→matrix, which loses enough precision that at extreme zoom the
  // aim drifts to a different spot in the galaxy and misses. mValid=false on old
  // keyframes/projects → fall back to the Euler angles.
  float m[9]{1,0,0,0,1,0,0,0,1};
  bool  mValid{false};
  // How the path passes THROUGH this key. 0 = come to rest and turn (the
  // original linear playback), 1 = full Catmull-Rom tangent, so the camera flies
  // through with continuous velocity. Scales this key's spline tangent only, so
  // one sharp key in a run of smooth ones behaves exactly as you'd expect.
  float smooth{1.0f};
  // A camera key placed beside something that moves belongs to it: the camera's
  // place is kept relative to it, so the path goes along with it. `pos` and `m`
  // above stay the place in the scene it was captured at, used when the thing
  // is not there. Placed low over its ground it turns with it too (`grounded`:
  // `rel` and `relM` are then along the body's own axes).
  int         tie{0};              // 0 the scene, 1 a body, 2 a cloud
  std::string tieName;
  int         tieNth{0};           // which of those with that name
  unsigned long long tieId{0};     // its editId while the project is open; not saved
  double      rel[3]{};            // the camera from it, AU
  bool        grounded{false};
  float       relM[9]{1,0,0,0,1,0,0,0,1};
};

// One evaluated keyframe state — same channels as CameraKeyframe, minus frame.
struct KeyframePose {
  double pos[3]{};
  float rotation{}, pitch{}, roll{}, zoom{};
  float m[9]{1,0,0,0,1,0,0,0,1};   // orientation matrix (row-major); used when mValid
  bool  mValid{false};
  // DOUBLE interpolated orientation — the nlerp kept in double so the deep-zoom
  // CPU view transform stays smooth on playback (the float m jitters at 2.7e-5°).
  double md[9]{1,0,0,0,1,0,0,0,1};
  bool   mdValid{false};
};

// ---- Spawn form state ----
struct SpawnFormState {
  char   name[64]   = "Object";
  double mass       = 3.0e-6;  // solar masses (default: Earth mass)
  float  posX       = 0.0f, posY = 0.0f, posZ = -3.0f;   // AU
  float  velX       = 0.0f, velY = 0.0f, velZ =  0.0f;   // AU/yr
  int    shaderType = 0;   // 0=Planet, 1=Star, 2=BlackHole, 3=Camera
  float  temperature = 5778.0f; // Kelvin (meaningful for stars)
  char   meshPath[256] = "";    // free object: OBJ mesh path (empty = none)
  float  visualRadius  = 0.01f; // free object: mesh bounding radius (AU)
  // Spawn in front of the camera, framed by the object's size, instead of at
  // the position fields. On by default: a true-scale planet dropped at a fixed
  // coordinate is invisible, and after visiting a universe the camera is ~1e15
  // AU from the origin. Ghost-drag placement clears this (it IS a placement).
  bool   placeInFront  = true;
  // Procedural surface: -1 = none (plain colour, textures added later), else a
  // preset from surfaceGen.h. A Small Body (shaderType 5) always has one.
  int    surfacePreset = -1;
  int    surfaceSeed   = 1;
  // Nebula (shaderType 4)
  float  nebulaRadiusLy = 6.0f;
  int    nebulaSeed     = 7;
  int    nebulaPalette  = 1;
};

// ---- Universe spawner (see docs/universe.md) --------------------------------
// A universe is a container that GENERATES its contents from a seed, optionally
// anchored to real astronomical data. The single axis that matters is how much
// of it is empirically grounded; everything else refines that.
struct UniverseFormState {
  char  name[64]      = "Universe";
  int   preset        = 0;      // 0=Observable, 1=Home, 2=Sandbox, 3=Deep field, 4=Custom
  float empirical     = 0.35f;  // 0 = fully procedural, 1 = fully data-driven
  bool  homeSurroundings = true;// pin the real Milky Way + Solar System

  // ── Real source ──
  int   datasetPreset = 0;      // best available / Gaia / extragalactic / nearby / custom
  bool  srcStars = true, srcGalaxies = true, srcExoplanets = true;
  bool  srcNebulae = true, srcBlackHoles = true, srcClusters = true;
  int   unknownData   = 0;      // leave / infer / procedurally complete
  int   measurement   = 0;      // best estimate / sample / show uncertainty
  int   epoch         = 0;      // current observational data

  // ── Procedural ──
  unsigned int seed   = 82947291u;
  int   generator     = 0;      // cosmological / artistic / uniform / clustered / custom
  float radiusGly     = 46.0f;
  float cosmicWeb = 1.0f, clustering = 1.0f, voidSize = 1.0f, galaxyDensity = 1.0f;
  float popSpiral = 0.58f, popElliptical = 0.27f, popIrregular = 0.15f;
  bool  centralBlackHoles = true;   // a supermassive hole at each galaxy's centre
  int   nebulaePerGalaxy  = 2;
  int   planetsPerSystem  = 4;
  float variety           = 0.3f;   // 0 = plain stars and bare planets, 1 = anything goes
  int   clustersPerGalaxy = 3;      // small clouds inside each galaxy: star clusters, glowing and dark nebulae
  int   nebulaVolumeRes   = 48;    // baked volume per generated nebula (VRAM)
  int   liveObjectBudget  = 256;    // generated bodies that may be real objects at once
  int   physicalModel = 0;      // realistic / relaxed / custom laws
  int   depthGalaxies = 0, depthPlanets = 1, depthSurfaces = 2;

  // ── Mixing ──
  int   mixMode       = 0;      // preserve observed / spatial / statistical / progressive
  float scaleSolar = 1.0f, scaleNearby = 1.0f, scaleMilkyWay = 0.8f;
  float scaleLocalGroup = 0.6f, scaleNearbyGal = 0.4f, scaleLSS = 0.2f, scaleDistant = 0.0f;
  float typeStars = 1.0f, typeExo = 1.0f, typeGalaxies = 0.8f;
  float typeNebulae = 0.2f, typeBlackHoles = 0.5f, typeDarkMatter = 0.0f;
};

// ---- Spawned camera object (viewpoint you can frame, keyframe and record) ----
struct SceneCamera {
  std::string name{"Camera"};
  dvec3 position{0.0, 0.0, -3.0};       // AU
  vec3  rotationDeg{0.0f, 0.0f, 0.0f};  // pitch(x), yaw(y), roll(z) degrees
  float fov{45.0f};                     // field of view in degrees (= zoom)
  std::vector<CameraKeyframe> keyframes; // this camera's own timeline lane
};

struct GridFormState {
  bool  visible{true};
  float cellSize{1.0f};
  int   radius{10};
  bool  showX{true};
  bool  showY{true};
  bool  showZ{true};
  bool  adaptive{true};
};

struct CloudFormState {
  bool  enabled     = false;
  int   count       = 2000;
  float sizeX       = 3.f, sizeY = 3.f, sizeZ = 3.f;
  int   distribution = 0; // 0=Sinusoidal
  std::string formationFile = "milky_way_5k.json"; // empty = procedural
  int   computeMethod = 1; // 0=CPU, 1=Barnes-Hut GPU (default)
  float theta       = 0.5f; // Barnes-Hut opening angle
  bool  useDarkMatterHalo = true; // materialise halo as real DM particles
  float temperature = 4500.f; // Kelvin — blackbody colour for particles
  int   renderMode  = 0; // 0=Points, 1=Nebula (soft glow)
  float nebulaScatterScale = 0.4f;
  float particleSizeSpread = 0.0f;
  float scale = 1.0f;
};

// ---- Callbacks from Renderer back to main ----
// One thing a universe galaxy contains, whether or not it is loaded as a real
// object right now. Generated bodies are described by the seed and only a few
// are ever real (the pool), so the Scene list, the searches and the inspector
// speak of them through this.
struct UniListed {
  int   rec{-1}, gal{-1}, key{-1};
  int   kind{0};                 // 1 hole, 2 star, 3 planet, 4 nebula
  std::string name, description;
  bool  named{false};            // someone gave it its name or description
  dvec3 origin{}, offset{};      // where it is (frame origin + exact offset)
  float radius{0.0f};
  int   obj{-1};                 // its index in the objects while it is loaded, else -1
};

// What a search means for generated bodies: "812-7421" is galaxy 812, star
// 7421; a lone number is a galaxy's; "-7421" is that star in any galaxy.
inline void ParseUniQuery(const char* q, int& gal, int& star) {
  gal = star = -1;
  auto num = [](const char* d, const char** end) {
    long v = 0; while (*d >= '0' && *d <= '9' && v < 100000000L) v = v * 10 + (*d++ - '0');
    *end = d; return (int)v; };
  const char* d = q;
  while (*d && !(*d >= '0' && *d <= '9')) ++d;
  if (!*d) return;
  const bool lead = d > q && d[-1] == '-';
  const char* e; const int a = num(d, &e);
  if (lead) { star = a; return; }
  gal = a;
  if (*e == '-' && e[1] >= '0' && e[1] <= '9') star = num(e + 1, &e);
}

struct SceneCallbacks {
  std::function<void(const SpawnFormState&)>              spawnPhysicsObject;
  std::function<void(const GridFormState&)>               applyGrid;
  std::function<void(const CloudFormState&)>              applyCloud;
  std::function<void(const UniverseFormState&)>           createUniverse;
  std::function<void(int index)>                          deleteObject;
  std::function<void(int cloudIdx)>                       deleteCloud;
  std::function<void(int cloudIdx, const CloudFormState&)> respawnCloud;
  std::function<void()>                                   saveProject;
  std::function<void(const std::string& path)>            loadProject;
  std::function<void()>                                   newProject;
  std::function<void(const std::string& path)>            loadSpheremap;
  std::function<void()>                                   clearSimulation;
};

class EditHistory;

class Renderer{
  friend class EditHistory;
private:
  float cameraSpeed{.03f};
  float cameraRotationSpeed{.02f};
  GLFWwindow* window{nullptr};
  bool  initialised{false};

  // Keyboard edge-detection flags
  bool flipKeyPressed{false};
  bool modeKeyPressed{false};   // E = switch between Creative and Exploration
  bool recordKeyPressed{false};
  bool viewportKeyPressed{false};
  bool quitButtonPressed{false};
  bool pauseButtonPressed{false};
  bool reverseButtonPressed{false};
  bool spawnPanelKeyPressed{false};
  bool scenePanelKeyPressed{false};
  bool rtToggleKeyPressed{false};
  bool captureKeyPressed{false};
  bool clearCaptureKeyPressed{false};
  bool recStartKeyPressed{false};
  bool recStopKeyPressed{false};

  void move(vec3&& moveVector);
  void rotateCamera(float dyaw, float dpitch, float droll);
  void syncEulerFromMatrix();   // extract rotation/pitch/roll from camMatrix

  // Internal camera orientation matrix (row-major 3x3)
  // Represents the view rotation: V = Rx(pitch) * Ry(yaw) * Rz(roll)
  float camMatrix[9] = { 1,0,0, 0,1,0, 0,0,1 };

  // Ghost drag
  bool    ghostDragActive{false};
  float   ghostX{0}, ghostY{0}, ghostZ{-3};
  double  lastMouseX{0}, lastMouseY{0};

  // Right-mouse look (drag to rotate the view, like the arrow keys)
  bool    rightLookActive{false};
  bool    viewportHovered{false};  // mouse over the 3D scene this frame

  // Hover quick-menu state (viewport QoL: Locate / Physics / Inspector)
  int    hoverIdx{-1};        // same encoding as selectedIdx: >=0 planet, <=-2 cloud
  double hoverStartTime{0.0}; // when the current target began being hovered
  double hoverLastSeen{0.0};  // grace timer: menu survives the trip to its fixed spot
  float  hoverRowY{0.0f};     // hovered hierarchy row's screen Y (menu tracks it)
  int    ctxMenuIdx{-1};      // the menu pinned by a right click in the viewport (same ids as hoverIdx)
  float  ctxMenuPos[2]{0.0f, 0.0f};
  bool   ctxMenuFresh{false}, ctxMenuClosedByClick{false};
  float  scenePanelPos[2]{0, 0};   // hierarchy panel rect (menu anchors beside it)
  float  scenePanelSize[2]{0, 0};

  // Gizmo state
  int  gizmoDragAxis{-1};  // -1=none, 0=X, 1=Y, 2=Z, 3=centre ball (size)
  bool gizmoDragging{false};
  float gizmoSizeBy{1.0f}; // what the size has been multiplied by in this drag
  int  gizmoDragKind{0};   // active drag: 0 = move, 1 = rotate
  bool GizmoSizing() const { return gizmoDragging && gizmoDragKind == 0 && gizmoDragAxis == 3; }
  bool showMoveGizmo{true};    // arrows (move) visible
  bool showRotateGizmo{true};  // rings (rotate) visible

  // Scene render dimensions and screen-space image offset.
  // Set each frame so WorldToScreen works correctly from DrawUI in both
  // fullscreen and editor-viewport modes.
  // Screen-space rim-lit dust (raster view): clouds drawn this frame + the
  // half-res density target the tonemap samples for edge lighting.
  std::vector<RenderedObject*> rimClouds;
  // Far galaxies gathered during the cloud light loop, drawn together at the
  // start of the dust loop (see TryFarGalaxy / FlushFarGalaxies).
  std::vector<RenderedObject::FarGalaxyRecord> farGalaxyRecs;
  std::vector<RenderedObject::FarGalaxyVert>   farGalaxyVerts;
  RenderedObject* farGalaxyRep{nullptr};
public:
  void HarnessTurn(float dyaw, float dpitch) { rotateCamera(dyaw, dpitch, 0.0f); }   // --compare only (CAM_TURN)
  // ── The far field, kept between frames ─────────────────────────────────────
  // A universe's far galaxies were tested, sorted and packed into the batch
  // again every frame, in both views, though from one frame to the next
  // nothing about them changes but the camera's turn. Each live view (0 the
  // main one, 1 the Cinematic View's) keeps its batch: the points stay on the
  // GPU, the records are kept, and a frame only redoes each record's
  // camera-relative position. A galaxy in the kept batch is passed over
  // before any of its own per-frame work (FarFrozen).
  // It is rebuilt when the camera has moved kFarCacheMove of the way to the
  // nearest galaxy in it (their sizes and brightness follow distance), when
  // the view's size or zoom changes, while anything in the UI is being
  // dragged, and when a galaxy in it changes or goes. FAR_CACHE=0 turns it off.
  struct FarCache {
    unsigned int gen{0};
    bool valid{false}, baking{false}, dirty{false}, vertsFresh{false}, drawn{false};
    float zoom{0}; int w{0}, h{0}; bool realistic{false}; int lensCount{0}; float farStops{0};
    double camPos[3]{0, 0, 0}, nearest{0};
    int seen{0};
    std::vector<RenderedObject::FarGalaxyRecord> recs;
    std::vector<RenderedObject::FarGalaxyVert>   verts;
    std::vector<dvec3> centres;
    std::vector<float> radii;
    std::vector<int>   first, count;           // each galaxy's run of points in verts
    std::vector<int>   drawFirst, drawCount;   // the runs in view this frame
    RenderedObject* rep{nullptr};      // any galaxy of it met THIS frame; never kept across frames
  };
  static constexpr double kFarCacheMove = 1e-3;
  FarCache farCache[2];
  int      farCacheSlot{-1};
  void FarCacheBeginPass(int slot);    // main: before a live view's cloud loop
  void FarCacheEndPass();              // and after its dust loop
  void FlushFarGalaxies();
  bool FarKept(const RenderedObject& ro) const;   // in this view's kept batch
  bool FarFrozen(RenderedObject& ro);  // the same, and counts it as met this frame: nothing else to do for it
  void FarFrozenDustTail(RenderedObject& ro);
  EditHistory* history{nullptr};       // undo and redo; owned by main()
  bool UiPoked();                      // a control is held or was just let go, or a button or key went down or up this frame
  bool FarCacheHolds(int slot) const;  // a pass of this view begun now would reuse its kept field
  // Galaxies main has put to sleep (CloudSleep in main.cpp): all counted as
  // met in one go, and the places in the list of those in view come back.
  void FarCacheMeetAsleep(const std::vector<int>& entries, std::vector<int>& inView);
  void FarCacheNoteInView(RenderedObject& ro, int entry);
  // A sleeping galaxy as the scene scale needs it: where, and how big.
  struct FarBody { dvec3 pos, off; float ext; };
  // ── Galaxy cards: a mid-sized galaxy drawn once and shown as a picture ─────
  // A generated galaxy too big for the far batch and still well short of
  // filling the view is twenty draws over its stars every frame for a picture
  // that only changes when the camera has gone some way round or toward it.
  // It is drawn ONCE through the ordinary pipeline, looking straight at it,
  // into two small pictures (on black and on white: the first is its light as
  // its own dust leaves it, their difference is what its dust lets through),
  // and each frame those are laid on a card standing in space where the galaxy
  // is: what is behind is multiplied by the one and the other is added.
  // Redrawn when the camera is 12% nearer or further, has gone 3 degrees
  // round it, or anything it was drawn with changes; two redraws a frame at
  // most. It is always drawn from the REAL galaxy: a stand-in is made real
  // for one frame for it (cardWantsReal), so every galaxy in this size range
  // shows its real look while only its picture is kept. Live views only.
  // GALAXY_CARDS=0 turns it off.
  struct GalaxyCard {
    // Two faces: the one in use and the one before it, which the new one
    // fades in over (kCardFadeFrames) so a redraw is never a jump.
    struct Face {
      GLuint light{0}, white{0}, over{0}; int w{0}, h{0};   // over: a cluster's light drawn after its dust (split)
      bool ok{false};
      float gain{1.0f};            // the star-field gain it was drawn with; shown at today's by a multiply
      double dist{0}, dir[3]{0, 0, 0}, right[3]{0, 0, 0}, up[3]{0, 0, 0}, hx{0}, hy{0};
    };
    Face face[2];
    int  cur{0};
    unsigned long long fadeFrom{0};
    bool valid{false};
    bool split{false};             // a cluster inside a galaxy: light, dust and the light over the dust kept apart and laid on in the two phases
    dvec3 pos{}; unsigned seed{0};
    double sizeK{0};               // pixels per unit of angle it was drawn at (view height, zoom and distance in one)
    float pixScale{0};
    float temp{0}; vec3 rot{}; unsigned epoch{0};
    float farStops{0}, nearStops{0};
    unsigned long long used{0};
    // A redraw made over several frames while the camera moves (GalaxyCardBake).
    int   parts{0}, step{0}, bakeTo{0};   // glow parts of the redraw in hand (0 = none), the step due, the face it goes to
    bool  lit{false};
    bool  first{false};                   // the one in hand is a first card, made in steps because its galaxy is not on screen yet
    float bakeFace[9]{};
    double bakeT[3]{0, 0, 0}, bakeAnchor[3]{0, 0, 0};   // the camera it is drawn from
    double bakeD{0}, bakeTanV{0};
    int   bakeW{0}, bakeH{0}, bakeFbW{0}, bakeFbH{0};
    float bakeZoom{0}, bakeGain{0}, bakePix{0};
    unsigned bakeEpoch{0};
  };
  const RenderedObject* cardStaging{nullptr};   // the galaxy whose card is being redrawn in steps: one at a time
  unsigned long long cardStagingSeen{0}, cardStageFrame{0};
  static constexpr int kCardFadeFrames = 14;
  std::unordered_map<const RenderedObject*, GalaxyCard> galaxyCards[2];
  unsigned galaxyCardEpoch{0};
  int  galaxyCardBakes{0};
  // One-off drawing jobs (a planet's surface, a galaxy's picture) cost 20 to
  // 150 ms each and a frame could hold three of them. While the camera is
  // moving or turning they take turns, one kind a frame, and a picture bakes
  // one at a time; still, they run as before. BAKE_TURNS=0 = always as before.
  bool   camMoving{false};
  double camWasPos[3]{0, 0, 0};
  float  camWasRot[9]{0, 0, 0, 0, 0, 0, 0, 0, 0};
  float  camWasZoom{0.0f};
  bool   skyKeepPass{false};        // set round the main live view's DrawSkybox: its deep sky may be kept between frames
  float  softTargetMs{15.5f};       // the frame time the controller aims for
  int    softTurnsNow{1};           // this frame: how many frames the soft cloud layers are spread over (NoteCameraMotion)
  float  softScaleNow{1.0f};        // this frame's share of full size for the soft cloud layers (NoteCameraMotion)
  int    sceneLiveHold{0};          // frames left in which the picture counts as changing because a simulating cloud took a step
  void   NoteSceneStepped() { sceneLiveHold = 45; }
  // Works out the black hole lens for the camera as it stands (main.cpp sets it each frame).
  // all = every hole, whichever way the camera looks: the sky picture's tiles look their own way.
  std::function<void(int, bool)> lensFrameFn;
  float  softPassScale{1.0f};       // what this pass's clouds were drawn with; read and reset by its post pass
  float  softMotionMin{0.45f};      // Motion Detail: the least that share may be while the camera moves (1 = always full size)
  // The moving picture set by hand (Quality & Speed -> Moving Picture). On, the sizes and turns below are used as they
  // are whenever the camera moves, and nothing changes them by itself.
  bool   softManual{true};
  bool   softAlways{true};          // the same sizes with the camera still, and no sky picture: one picture, moving or not
  bool   softFade{true};            // a share of glow or dust drawn again comes in over the turns, not at once
  bool   softDustFresh{false};       // dust: every puff drawn every frame, at its own place (off = kept over the turns)
  float  softDustSize{0.85f};        // the dust picture's share of its still size
  float  softGlowSize{0.7f};        // the glow and gas pictures' share of theirs
  int    softGlowTurns{4};          // frames the glow and gas (and kept dust) are spread over
  float  softPuffMin{3.0f};         // the least width of a dust puff in the moving picture, in its pixels (0 = any)
  float  softEdgeMin{0.75f};        // the least width, each way, of the step across a lane's edge (0 = any)
  float  softScaleLNow{1.0f};       // this frame's share for glow and gas
  void   NoteCameraMotion();                       // once a frame, before anything draws
  bool   OneOffTurn(int kind) const { return !camMoving || (int)(aeFrameCounter & 1u) == kind; }   // 0 surfaces, 1 pictures
  bool galaxyCardBaking{false};
  bool cardAhead{true};             // cards of galaxies out of view are made while the camera is still (main.cpp sets it: not in a capture)
  bool cardAheadOnly{false};        // GalaxyCardState is asked about a galaxy out of view: make its card ahead, draw nothing
  int  GalaxyCardState(RenderedObject& ro);   // 0 the ordinary draw, 1 its card is down, 2 call GalaxyCardBake after its uploads
  void GalaxyCardBake(RenderedObject& ro);
private:
  bool LensWeak(const RenderedObject& ro, const double c[3], double shown[3]) const;
  bool DrawGalaxyCard(const GalaxyCard& gc, const double c[3], int what = 0);
  bool DrawCardFace(const GalaxyCard::Face& f, const double c[3], float weight, int what);
  float cardWeightMul{1.0f};   // a card fading into or out of its live galaxy: its share
  float StepCardMix(RenderedObject& ro, float target);
  bool  ShowCardMixed(RenderedObject& ro, GalaxyCard& g, const double c[3]);

  // ── The sky picture ────────────────────────────────────────────────────────
  // The glow, gas and dust of the cloud the camera is in (or close beside) are
  // where a frame's pixels go, and from a camera that is not travelling
  // through the cloud they do not change: beside a planet the galaxy is a
  // backdrop. So they are drawn ONCE, as tiles looking out in fixed
  // directions from where the camera is, and each frame the small soft layers
  // renderCloud would have drawn are filled from the tiles instead (gSkyMode).
  // Star points, real stars and everything else are drawn live as always.
  // A tile is the ordinary view turned to its direction, so every size in it
  // is what the real frame has; each pixel takes the tile it is nearest the
  // middle of. Tiles are made one a frame while the camera holds still, for
  // the view first and then round it; turning inside what is made is free.
  // Dropped when the camera has moved far enough for the cloud to shift, on a
  // zoom or size change (drawn live until it settles), and on any edit.
  // Main view only. SKY_PICTURE=0 = off.
  struct SkyTile {
    GLuint tex[3]{0, 0, 0};
    bool   ok{false};
    int    cell{-1};
    float  f[3]{0, 0, 0}, r[3]{0, 0, 0}, u[3]{0, 0, 0};
    float  face[9]{};           // the view it is drawn with (cell -2: the camera's own when it was begun)
    float  gain{1.0f};
    unsigned long long used{0};
  };
  static constexpr int kSkyTiles = 16;
  struct Sky {
    const RenderedObject* owner{nullptr};
    unsigned long long ownerSeen{0}, noTryUntil{0};
    double lensKey{0.0};        // gLfAllKey when the tiles were made: a hole that moves makes them wrong
    double reach{0.0};
    SkyTile tiles[kSkyTiles];
    std::vector<std::array<float, 3>> grid;
    float zoom{0.0f}, pixScale{0.0f}; int fbW{0}, fbH{0};
    unsigned epoch{0}; float temp{0.0f}; vec3 rot{}; dvec3 pos{}; size_t count{0};
    double cam[3]{0, 0, 0}, hold[3]{0, 0, 0};
    int    still{0};
    int    rotStill{0}; float rotWas[9]{};          // frames since the camera last turned
    int    turnDrawn{0}, turnDrawnRot{0};          // frames that drew a share of the soft layers since the camera last moved / last turned
    bool   bakedLast{false};                        // the last frame drew a share of a tile
    unsigned long long restAt{0};                   // the last frame that drew no new turn (gSoftTurnRest)
    bool   dropNext{false};                         // the tiles were shown once more to start an in-turns run: drop them now
    unsigned long long pendingAt{0}, shownAt{0};    // frames on which tiles were on the way / shown (NoteCameraMotion: the hold)
    int    gridParts{8}; float bakeCost{0.0f};      // frames a tile of the grid is made over; the longest frame while the last was made
    int    bakeTile{-1}, bakePart{0}, bakeParts{1};   // the tile being made, a share of its sprites a frame
    int    show[kSkyTiles]; int nShow{0};
  };
  Sky  sky;
  bool skyBaking{false};
  SkyTile* skyBakeTile{nullptr};
  bool skyBakeGot[3]{false, false, false};
  void SkyBeforeLight(RenderedObject& ro);
  void SkyBakeTile(RenderedObject& ro, SkyTile& t, int cell, int part, int parts);
  // Whether a black hole in the view bends any of this cloud's picture by a
  // share of a pixel. One that none does is drawn with no lens at all.
  bool LensTouches(const RenderedObject& ro) const;
  void SkyFillLayer(int layer);
  void SkyDrop();
  void FarCacheNote(FarCache& fc, RenderedObject& ro, int idx);
  bool FarEntryInView(const FarCache& fc, int idx) const;
  void PrepCloudLook(RenderedObject& ro);
  // Solid bodies drawn this frame, whose screen discs cancel the dust glow.
  // Camera-relative and in DOUBLE: an absolute world float quantises to ~1e8 AU
  // out in a universe, which would put the disc nowhere near the planet.
  struct RimOccluder { dvec3 rel; float radius; bool reflects{false}; float holeR{0.0f}; };   // reflects: a body lit by a star, not a light itself; holeR: a black hole, the radius its shadow is drawn at
  std::vector<RimOccluder> rimOccluders;
  // Outer pass's lists, parked while a record/snap pass builds its own.
  std::vector<RenderedObject*> recSavedRimClouds;
  std::vector<RimOccluder>     recSavedRimOccluders;
  // ONE definition of what counts as an occluder — the push used to live only in
  // Renderer::Draw, which planets never reach, so it never actually ran.
  void AddRimOccluder(const RenderedObject& ro, bool reflects = false, bool hole = false);
  GLuint dustDensFBO{0}, dustDensTex{0};
  int    dustDensW{0}, dustDensH{0};

  int   sceneRenderW{0}, sceneRenderH{0};
  float sceneImageOffX{0.0f}, sceneImageOffY{0.0f};

  bool WorldToScreen(dvec3 world, float& sx, float& sy);
  // Same projection, for positions already differenced against the camera.
  bool RelToScreen(dvec3 rel, float& sx, float& sy);
  // World -> camera-relative, in double (anchor + local; see renderedObject.h).
  // Build overlay geometry from THIS, never from absolute world coordinates.
  dvec3 CameraRelative(const dvec3& p) const {
    return dvec3{ (p.x - gCamAnchor[0]) + cameraTranslate[0],
                  (p.y - gCamAnchor[1]) + cameraTranslate[1],
                  (p.z - gCamAnchor[2]) + cameraTranslate[2] };
  }
  // A framed body: frame ORIGIN differenced first, exact offset added after.
  // NEVER collapse the two into one absolute position and pass that here —
  // `origin + offset` rounds to the nearest 0.5 AU at 2e15, which is thousands
  // of times a planet's own radius. That is what PhysicsObject::truePosition()
  // does, so it is for display only, never for geometry.
  dvec3 CameraRelative(const dvec3& origin, const dvec3& offset) const {
    return dvec3{ (origin.x - gCamAnchor[0]) + cameraTranslate[0] + offset.x,
                  (origin.y - gCamAnchor[1]) + cameraTranslate[1] + offset.y,
                  (origin.z - gCamAnchor[2]) + cameraTranslate[2] + offset.z };
  }
  void DrawGizmoAndPick(std::vector<PhysicsObject>& physicsObjects,
                        std::vector<std::unique_ptr<CloudObject>>& clouds);
  void DrawObjectHighlight(PhysicsObject& obj, bool frame = false);
  // Projected convex hull of a cloud's particles (screen space, subsampled).
  // Powers both the shape outline and exact click-picking. CPU-only, ~400 pts.
  std::vector<ImVec2> CloudScreenHull(CloudObject& c);
  // A planet in pieces (collision): the outline of its matter on screen, a few
  // pixels out from it, and its middle and size for the name. False when whole.
  bool   PiecesOutline(const PhysicsObject& obj, std::vector<ImVec2>& out, float& cx, float& cy, float& rad, float pad);
  void DrawCloudHighlight(CloudObject& c);
  int  highlightMode{0};  // 0 = what is selected, 2 = nothing (the Hide All button)

  // UI internal state
  bool         showSpawnPanel{false};
  bool         showScenePanel{false};
  bool         showProjectPanel{false};
  bool         showSpawnPopup{false};     // the "Spawn New" popout
  int          spawnPage{0};              // 0 the four buttons, 1 the object form, 2 the camera form
  bool         showQuitDialog{false};
  bool         quitConfirmed{false};
  bool         escKeyPressed{false};
  char         loadPathBuf[256]  = "";
  char         keypointLabelBuf[64] = "Key";
  CloudFormState cloudForm{};
  int            spawnTab{0};  // 0=Physics, 1=Cloud
  int            selectedIdx{-1}; // -1=none, -(2+i)=clouds[i]

  // Dock layout
  bool           dockLayoutInitialized{false};

  // Framebuffer size
  int fbWidth{}, fbHeight{};

  // ── RT texture array state (diffuse + normal maps, one layer per object) ──
  GLuint rtPlanetTexArray{0};
  std::vector<std::string> rtTexArraySignature;
  GLuint rtNormalTexArray{0};
  std::vector<std::string> rtNormalArraySignature;
  GLuint rtNightTexArray{0};
  std::vector<std::string> rtNightArraySignature;

  // ── Compute shader raytracer ──
  GLuint rtComputeProgram{0};
  GLuint rtOutputTex{0};
  int    rtTexWidth{0}, rtTexHeight{0};  // current output texture dimensions
  GLuint rtSSBO{0};                      // SSBO for raytracer objects (compute shader)
  GLuint rtTriSSBO{0};                   // SSBO (binding 4) for free-object triangles
  GLuint rtNodeSSBO{0};                  // SSBO (binding 5) for free-object BVH nodes
  GLuint rtRingSSBO{0};                  // SSBO (binding 6) for planetary rings

  // Compute shader uniform locations (simple raytracer)
  GLint rtLocObjectCount{-1};
  GLint rtLocProj{-1};
  GLint rtLocCamera{-1};
  GLint rtLocViewRot{-1};
  GLint rtLocResolution{-1};
  GLint rtLocMaxBounces{-1};

  // ── Geodesic compute shader raytracer ──
  GLuint geodesicComputeProgram{0};

  // Geodesic shader uniform locations
  GLint geoLocObjectCount{-1};
  GLint geoLocProj{-1};
  GLint geoLocCamera{-1};
  GLint geoLocViewRot{-1};
  GLint geoLocResolution{-1};
  GLint geoLocMaxBounces{-1};
  GLint geoLocMaxSteps{-1};
  GLint geoLocBHPos{-1};
  GLint geoLocBHRS{-1};

  // ── Acyclic geodesic compute shader raytracer ──
  GLuint acyclicComputeProgram{0};

  // Acyclic shader uniform locations
  GLint acyLocObjectCount{-1};
  GLint acyLocProj{-1};
  GLint acyLocCamera{-1};
  GLint acyLocViewRot{-1};
  GLint acyLocResolution{-1};
  GLint acyLocMaxBounces{-1};
  GLint acyLocMaxSteps{-1};
  GLint acyLocBHPos{-1};
  GLint acyLocBHRS{-1};

  // ── Doppler compute shader variants ──
  GLuint rtDopplerComputeProgram{0};
  GLuint geodesicDopplerComputeProgram{0};
  GLuint acyclicDopplerComputeProgram{0};

  // Simple Doppler uniform locations
  GLint rtdLocObjectCount{-1}, rtdLocProj{-1}, rtdLocCamera{-1};
  GLint rtdLocViewRot{-1}, rtdLocResolution{-1}, rtdLocMaxBounces{-1};
  GLint rtdLocVelScale{-1}, rtdLocBrightStr{-1}, rtdLocColorStr{-1};

  // Geodesic Doppler uniform locations
  GLint gdLocObjectCount{-1}, gdLocProj{-1}, gdLocCamera{-1};
  GLint gdLocViewRot{-1}, gdLocResolution{-1}, gdLocMaxBounces{-1};
  GLint gdLocMaxSteps{-1}, gdLocBHPos{-1}, gdLocBHRS{-1};
  GLint gdLocVelScale{-1}, gdLocBrightStr{-1}, gdLocColorStr{-1};

  // Acyclic Doppler uniform locations
  GLint adLocObjectCount{-1}, adLocProj{-1}, adLocCamera{-1};
  GLint adLocViewRot{-1}, adLocResolution{-1}, adLocMaxBounces{-1};
  GLint adLocMaxSteps{-1}, adLocBHPos{-1}, adLocBHRS{-1};
  GLint adLocVelScale{-1}, adLocBrightStr{-1}, adLocColorStr{-1};

  // Nebula detail uniform locations (one per program)
  GLint rtLocNebulaDetail{-1};
  GLint geoLocNebulaDetail{-1};
  GLint acyLocNebulaDetail{-1};
  GLint rtdLocNebulaDetail{-1};
  GLint gdLocNebulaDetail{-1};
  GLint adLocNebulaDetail{-1};

  // Doppler SSBO (separate from rtSSBO — uses RayTracerObjectDoppler struct)
  GLuint rtDopplerSSBO{0};

  // ── Blit shader (fullscreen quad to display compute output) ──
  GLuint blitProgram{0};
  GLuint blitVAO{0}, blitVBO{0};
  // Volumetric dust march (dustVolFrag.glsl): mode 0 = extinction over the
  // scene (runs inside Draw, BEFORE the cloud's light), mode 1 = rim density
  // into the half-res RG16F map (replaces renderCloudDustDensity per cloud).
  GLint  blitLocTexture{-1};

  // ── HDR post-process (RT views): bloom + ACES tonemap ──
  GLuint bloomPrefilterProgram{0}, bloomBlurProgram{0}, tonemapProgram{0};
  GLuint spikeProgram{0};        // diffraction-spike streak pass
  GLuint spikeSourceProgram{0};  // point-source isolation (pre-streak)
  GLint  bloomPreLocTex{-1}, bloomPreLocThreshold{-1};
  GLint  bloomBlurLocTex{-1}, bloomBlurLocDir{-1};
  GLint  tmLocScene{-1}, tmLocBloom{-1}, tmLocExposure{-1}, tmLocBloomStr{-1};
  GLint  tmLocSpike{-1}, tmLocSpikeStr{-1};
  GLint  tmLocAeExposure{-1}, tmLocAuto{-1};
  // Auto exposure meter: an exact whole-frame mean luminance, reduced to 1x1 by
  // aeMeterFrag in RunAeMeter. One RG32F texture per level (R mean, G count).
  GLuint aeMeterProgram{0}, aeMeterFBO{0};
  GLint  aeMtLocTex{-1}, aeMtLocFirst{-1}, aeMtLocSrcSize{-1}, aeMtLocHiMode{-1}, aeMtLocHiPower{-1};
  // The exposure itself, computed once per frame from the finished meter
  // (aeExposureFrag) into a 1x1 R32F texture read by the tonemap AND the spikes.
  GLuint aeExposureProgram{0}, aeExposureFBO{0}, aeExposureTex{0};
  GLint  aeExLocMeter{-1}, aeExLocExposure{-1}, aeExLocLimit{-1}, aeExLocHiLimit{-1};
  GLint  aeExLocFloor{-1}, aeExLocCeil{-1}, aeExLocHiPower{-1};
  std::vector<GLuint> aeMeterTex;
  std::vector<int>    aeMeterW, aeMeterH;
  int    aeMeterSrcW{0}, aeMeterSrcH{0};
  // Meters srcHDR and returns the exposure texture the tonemap and spikes should
  // read (0 = unavailable): a smoothed value for Live and Record, this image's own
  // instant value for Snap.
  GLuint RunAeMeter(GLuint srcHDR, int role);
  // Who is calling the post chain, set by each caller around RunPostProcess.
  //   Live    the cinematic view / live raytracer: eases by wall-clock time, and
  //           advances at most once per frame
  //   Record  a recording frame: eases by VIDEO time (1/fps per recorded frame),
  //           from its own image, in its own state
  //   Snap    a still or the harness: this image's exposure, instantly — a still
  //           must not freeze a transition half way, and the harness must stay
  //           repeatable, which wall-clock smoothing would not be
  enum AePostRole : int { AePostLive = 0, AePostRecord = 1, AePostSnap = 2 };
  int    aePostRole{AePostLive};
  struct AeSmoothState {
    GLuint tex[2]{0, 0};           // ping-pong 1x1 R32F: tex[idx] is the current exposure
    int    idx{0};
    bool   valid{false};           // false = next step jumps straight to the target
    unsigned long long advancedFrame{~0ull};
  };
  AeSmoothState aeLiveSmooth, aeRecSmooth;
  // The live exposure, read back for the exploration labels (they hide what the
  // exposure has turned black). One pixel through a pair of pixel buffers, so
  // the value is a frame old and reading it never waits on the GPU. -1 = not
  // known yet.
  GLuint aeReadPbo[2]{0, 0};
  int    aeReadIdx{0};
  bool   aeReadPrimed{false};
  float  exposureShownCpu{-1.0f};
  unsigned long long aeFrameCounter{0};   // bumped in EndFrame
  // How much further than a frame of stars auto exposure may rise this frame,
  // because a dimly sunlit body is in view (see NoteLitBodyForExposure).
  float aeBodyLift{1.0f};
  // The same lift, eased (EndFrame), as the star field is drawn with it.
  float aeBodyLiftShown{1.0f};
  // The star field's brightness against planets, as drawn: the Star Field vs
  // Planets setting, less the lift a dim body in view is being given. The lift
  // is meant for the BODY. Stars, nebulae and the sky are drawn that much
  // dimmer and the raised exposure brings them straight back, so they keep the
  // look they always had; without this they blew out behind the body, or (in
  // front of the Milky Way) held the exposure down and left Pluto black.
  float StarScaleGain() const { return std::pow(2.0f, starFieldStops) / (rayTracerView ? 1.0f : aeBodyLiftShown); }
  void  NoteLitBodyForExposure(const RenderedObject& ro);
  std::chrono::steady_clock::time_point aeLiveLastTime{};
  GLuint aeSmoothProgram{0}, aeSmoothFBO{0};
  GLint  aeSmLocTarget{-1}, aeSmLocPrev{-1}, aeSmLocMaxStep{-1}, aeSmLocReset{-1};
  GLint tmLocDustDens{-1};
  GLint tmLocEdgeLight{-1};
  GLint tmLocTexelD{-1};
  GLint  spkLocTex{-1}, spkLocTexel{-1}, spkLocDir{-1}, spkLocStride{-1}, spkLocTaps{-1};
  GLint  spkLocDecayPerTexel{-1}, spkLocLength{-1}, spkLocChroma{-1};
  // ── Nebula volumes: bake compute + reduced-resolution march pass ──
  GLuint nebulaBakeProgram{0};      // nebulaBake.glsl (compute)
  GLuint nebulaCompositeProgram{0}; // nebulaCompositeFrag.glsl (blitVert)
  GLint  nebCompLocTex{-1};
  // ── Far object impostors (see DrawObjectImpostor) ──
  GLuint impostorProgram{0};        // impostorVert.glsl + impostorFrag.glsl
  GLuint impostorVao{0};            // attribute-less; core profile still needs one bound
  GLint  impLocNdc{-1}, impLocPointPx{-1}, impLocColor{-1}, impLocDepthOnly{-1};
  bool   impostorInitFailed{false}; // compile failed once — do not retry every frame
  // The far dots of a live pass, kept and drawn together (two draws, not two
  // for every dot). Captures draw each dot as it comes.
  GLuint impostorBatchProgram{0}, impostorBatchVao{0}, impostorBatchVbo{0};
  GLint  impBatchLocDepthOnly{-1};
  bool   impostorBatchOn{false}, impostorBatchFailed{false};
  std::vector<float> impostorBatch;   // ndc xyz, size in pixels, colour rgb for each dot
public:
  void BeginImpostorBatch();
  void FlushImpostorBatch();
private:
  GLuint nebFBO{0}, nebColorTex{0}, nebDepthRBO{0};
  int    nebFboW{0}, nebFboH{0};
  unsigned nebFboDepthFmt{0};   // matches the SOURCE it blits scene depth from
  bool   nebPassActive{false};
  GLint  nebSavedFBO{0}, nebSavedVp[4]{0,0,0,0};
  int    nebulaQuality{2};          // resolution divisor of the nebula pass (1..4)
  void   EnsureNebulaTarget(int w, int h);
  void   BakeNebulaVolume(RenderedObject& ro);
  void   SplatNebulaSource(RenderedObject& ro, const std::vector<CloudParticle>& pts, const vec3& cloudRotDeg);
  GLuint spikeAccumProgram{0};   // adds one finished streak into the accumulator
  GLint  spkAccLocStreak{-1}, spkAccLocSource{-1}, spkAccLocScale{-1};
  GLuint spikeTmp[2]{0, 0};      // ping-pong for the per-direction ladder
  GLint  spkSrcLocTex{-1};
  GLuint bloomFBO{0}, bloomTex[3]{0, 0, 0};
  int    bloomTexW{0}, bloomTexH{0};
  GLuint recLdrTex{0}, recLdrFBO{0};      // 8-bit tonemapped target for recording readback
  int    recLdrW{0}, recLdrH{0};
  void   InitPostProcess();
  void   EnsureBloomTargets(int w, int h);
  void   EnsureRecLdr(int w, int h);
  void   RunPostProcess(GLuint srcHDR, int srcW, int srcH); // composites into the bound FBO

  void InitComputeShader();
  void EnsureRtOutputTex(int w, int h);
  void DestroyComputeResources();

  // ── Video recording ──
  FILE*  ffmpegPipe{nullptr};
  bool   recording{false};
  int    recordedFrames{0};
  int    recordFps{30};                  // user-selectable: 24, 30, 60
  char   recordPathBuf[256] = "output.mp4";
  std::vector<uint8_t> pixelBuffer;

  // ── Image export ──
  char   imagePathBuf[256] = "screenshot.bmp";
  void   CaptureImage();
  bool   showImgSavedDialog{false};         // show "Saved" dialog
  char   imgSavedPath[256]{};

  // Recording resolution
  int    recordResPreset{6};             // index into resolution presets (default = 1080p)
  int    recordWidth{1920};
  int    recordHeight{1080};

  // Live raytracer resolution (0 = Native/framebuffer, otherwise a fixed resolution)
  int    rtLiveResPreset{1};             // index into rtLivePresets (default = 80p)
  int    rtLiveWidth{142};               // 0 = use framebuffer size
  int    rtLiveHeight{80};

  // Live rasterizer resolution for the Cinematic Performant view. The preset
  // HEIGHT is the quality knob and the WIDTH follows the target's aspect (same
  // rule the raytracer uses), so a fixed 16:9 buffer can never stretch the image.
  int    rasterLiveResPreset{0};         // index into rasterPresets (default = Viewport)
  int    rasterLiveWidth{0};             // 0 = follow the target size (Viewport)
  int    rasterLiveHeight{0};

  // Raytracer quality settings
  int    rtMaxBounces{1};                // reflection bounces (0 = no reflections)
  int    rtMaxSteps{256};                // geodesic integration steps per ray

  // Dirty-flag: skip raytracer dispatch when nothing changed
  double rtLastCamera[3]{};
  float  rtLastViewRot[9]{1,0,0, 0,1,0, 0,0,1};
  float  rtLastZoom{};
  int    rtLastBounces{-1};
  int    rtLastWidth{};
  int    rtLastHeight{};
  size_t rtLastObjectCount{};
  // Rings for the RT pass. One list per object list, so a ring's owner index
  // means the same object in both. Built in Draw, cleared in EndFrame.
  std::vector<RtRing>                 rtRings;
  std::vector<RtRing>                 rtDopplerRings;
  std::vector<RtRing>                 rtLastRings;          // snapshot for memcmp + CaptureImage
  std::vector<RtRing>                 rtLastDopplerRings;
  std::vector<RayTracerObject>        rtLastObjects;        // snapshot for memcmp
  std::vector<RayTracerObjectDoppler> rtLastDopplerObjects; // Doppler snapshot for CaptureImage
  std::vector<RtTri>                  rtLastTriangles;      // triangle snapshot for recording
  std::vector<BVHNode>                rtLastNodes;          // BVH node snapshot for recording
  bool   rtDirty{true};                                     // force first frame

  // Separate output texture for recording (avoids resizing the display texture)
  GLuint recOutputTex{0};
  int    recTexWidth{0}, recTexHeight{0};
  int    recFrameStripY{-1};  // current strip row during multi-frame recording (-1 = idle)
  void   EnsureRecOutputTex(int w, int h);
  void   DestroyRecOutputTex();

  void CaptureFrame(int w, int h);

  // ── PiP (Picture-in-Picture) secondary view FBO ──
  GLuint pipFBO{0};
  GLuint pipColorTex{0};
public:
  bool pipVisible = true;   // the Cinematic View window showed its contents last frame
private:
  GLuint pipDepthRBO{0};
  int    pipWidth{0}, pipHeight{0};

  void   EnsurePipFBO(int w, int h);
  void   DestroyPipFBO();

  // ── Inspector planet preview (sphere + texture, rendered to small FBO) ──
  GLuint previewFBO{0};
  GLuint previewColorTex{0};
  GLuint previewDepthRBO{0};
  RenderedObject previewSphere;            // mesh/shaders set up lazily (needs GL context)
  bool           previewInit{false};
  std::string    previewTexPath{"\x01uninit"};  // sentinel forces first texture sync
  RenderedObject previewMesh;              // free-object OBJ preview (lazily loaded)
  bool           previewMeshReady{false};  // shaders set up
  std::string    previewMeshPath{"\x01uninit"}; // last loaded free-object mesh
  float          previewYaw{0.0f};

  void RenderPlanetPreview(PhysicsObject& obj);

  // Teleport the camera in front of a target, facing it (Locate button)
  void LocateCamera(dvec3 target, float effRadius);
  // Frame a body given as frame origin + exact offset, never collapsing them
  // into one absolute position (which rounds away at universe scale).
  void LocateCameraOn(dvec3 origin, dvec3 offset, float effRadius);
  // The camera LocateCameraOn would produce, without moving anything.
  struct LocatePose { double anchor[3]; double translate[3]; float rotation, pitch, zoom; double dist; };
  void ComputeLocatePose(dvec3 origin, dvec3 offset, float effRadius, LocatePose& out) const;

  // ── Editor viewport FBO ──
  GLuint vpFBO{0};
  GLuint vpColorTex{0};
  GLuint vpDepthRBO{0};
  int    vpWidth{0}, vpHeight{0};   // central-area available size (from last frame's DrawUI)
public:
  // Galaxy LOD picks its star count from how many pixels a galaxy covers.
  int    viewportHeight() const { return vpHeight; }
private:
  int    vpFboW{0}, vpFboH{0};      // actual FBO dimensions (screen-aspect sub-rect of central area)
  bool   prevEditorViewport{false};
  const char* bottomTabNext{nullptr}; // one-shot: the tab to open under the scene after a layout build
  bool   focusInspectorNext{false};  // one-shot: select Inspector tab after layout reset
  // Quick-menu delete is deferred: DrawGizmoAndPick has no SceneCallbacks, and
  // mutating the object list mid-draw would invalidate panels still iterating it.
  bool   quickDeletePending{false};
  int    quickDeleteIdx{-1};
  int    lastCloudIdx{-99};         // inspector cloud-form sync (reset on delete)

  // ── Cinematic (HDR) rasterized pass ──
  // When the realistic HDR rasterizer runs, the scene is drawn into this RGBA16F buffer,
  // then composited (bloom + ACES tonemap) into the real target via RunPostProcess.
  GLuint cineFBO{0};
  GLuint cineColorTex{0};
  GLuint cineDepthRBO{0};
  GLuint cineDepthTex{0};   // sampleable scene depth for the lens pass
  int    cineFboW{0}, cineFboH{0};
  float  currentPixelScale{1.0f};    // transient: point-size scale for the pass being drawn (= SSAA factor)
  bool   cineActive{false};          // transient: HDR redirect live for the current pass
  GLuint cineResolveTarget{0};       // real FBO to composite back into
  int    cineResolveW{0}, cineResolveH{0};
  // Resolution the post chain (bloom, spikes, rim light) is measured against —
  // the raster render size, not the display size, so a preview matches its snap.
  int    cinePostW{0}, cinePostH{0};
  void   EnsureCineFBO(int w, int h);
  void   CineBeginIfActive(GLuint realTargetFBO, int w, int h);
  void   CineResolveIfActive();

  // ── Performant-cinematic capture (screenshots + video of the raster view) ──
  // A viewport-sized HDR FBO the raster scene is drawn into off-screen, then
  // post-processed and read back (mirrors the RT recOutputTex path).
  GLuint recRasterFBO{0}, recRasterColorTex{0}, recRasterDepthRBO{0}, recRasterDepthTex{0};
  int    recRasterW{0}, recRasterH{0};
  // The HDR target the lens two-pass operates on: the live cine buffer for the
  // viewport, or the record buffer for a Snap/recording. Set it before running the
  // lens so captures get the lensed black hole too, not just the live view.
  GLint  recSavedDrawFBO{0};
  int    recSavedVp[4]{0, 0, 0, 0};
  void   EnsureRecRasterFBO(int w, int h);

  // ---- CLI panel state (placeholder feature) ----
  char cliInputBuf[256] = "";
  std::vector<std::string> cliLog;

  // ---- Text editor (no file I/O yet — in-memory buffer only) ----
  std::string textEditorBuf;
  bool      vimMode{false};   // modal editing (Settings → Editor); persisted
  VimEditor vimEd;
  int vimStbCursor{-1};   // cursor we last wrote into the widget state
  int vimRealCursor{-1};  // true vim cursor (differs in VISUAL mode)
  // True while the Text Editor input owns the keyboard. Global key controls
  // (P/V/F/T/R, WASD, arrows...) are suspended — needed because vim NORMAL
  // mode uses a read-only field, which io.WantTextInput does not cover.
  bool textEditorCaptured{false};

  void   EnsureViewportFBO(int w, int h);
  void   DestroyViewportFBO();

  // ── Benchmarking ──
  struct BenchStats {
    // Live per-frame (updated every dispatched frame)
    double  dispatchMs{0};        // GPU strip-loop time for the live view
    double  frameMs{0};           // full frame wall time (BeginFrame → EndFrame)
    double  fps{0};               // smoothed fps (rolling 60-frame average)
    double  frameTimes[60]{};
    int     bufIdx{0};
    int     bufCount{0};
    // Recording accumulators (reset on StartRecording)
    double  recDispatchTotal{0};  // sum of per-frame recording dispatch times
    double  recLastFrameMs{0};    // most recent recording frame dispatch time
    std::chrono::steady_clock::time_point recWallStart{};
    // Summary shown after StopRecording
    bool    showSummary{false};
    double  sumWallSecs{0};
    double  sumAvgDispatchMs{0};
    double  sumAvgFps{0};
    int     sumFrames{0};
    char    sumFile[256]{};
    int     sumWidth{0}, sumHeight{0};
    int     sumMethod{0};
    int     sumObjects{0};
  };
  BenchStats bench{};
  std::chrono::steady_clock::time_point frameStartTP{};

  // ImGui helpers
  void DrawControlsPanel(const SceneCallbacks& cb);
  void DrawTimeline(std::vector<PhysicsObject>& physicsObjects, std::vector<std::unique_ptr<CloudObject>>& clouds,
                    const SceneCallbacks& cb);
  void DrawSimulationRow(const SceneCallbacks& cb);
  void DrawCameraPanel();
  void DockBesideInspector();
  void DrawSpawnPanel(const SceneCallbacks& cb);
  void DrawUniversePanel();
  void DrawUniverseSettings(bool inInspector = false);
  void DrawSceneHierarchy(std::vector<PhysicsObject>& physicsObjects, std::vector<std::unique_ptr<CloudObject>>& clouds, const SceneCallbacks& cb);
  void DrawInspector(std::vector<PhysicsObject>& physicsObjects, std::vector<std::unique_ptr<CloudObject>>& clouds, const SceneCallbacks& cb);
  void DrawGhostObject();
  void DrawQuitDialog(const SceneCallbacks& cb);
  void DrawRenderingSettings(const SceneCallbacks& cb);  // rendering method + RT quality settings
  void DrawProjectPanel(const SceneCallbacks& cb);       // project name/image, save, load, browser
  void DrawCliPanel();                                   // command line (placeholder)
  void DrawTextEditor();                                 // plain text editor (stage for future features)
  void DrawBenchmarkPanel();     // performance stats section (called from DrawRenderingSettings)
  void DrawPipWindow();   // show secondary view FBO as ImGui image

public:
  // ---- Public camera state (exposed so UI sliders can drive them) ----
  // LOCAL part of the camera translate: true camera position = gCamAnchor -
  // cameraTranslate (see renderedObject.h). Rebased each frame so this stays
  // small and camera motion keeps full double precision at any distance.
  // Every world→camera difference must be (pos - gCamAnchor) + cameraTranslate.
  double cameraTranslate[3] = { 0, 0, 0 };
  // Camera forward in world space (camMatrix rows map world→camera; looks down -Z).
  vec3 CameraForward() const { return vec3{ -camMatrix[6], -camMatrix[7], -camMatrix[8] }; }
  // Where an object of this radius should sit to be framed in front of the
  // camera — the reverse of LocateCamera, and the same 5.7x framing, so
  // "bring it here" and "go to it" end up looking identical.
  dvec3 CameraFramingPosition(double radius) const;
  // Move an object (exactly one of the two) to that spot. Placement only:
  // velocity, orientation and every other property are left alone.
  void BringToCamera(PhysicsObject* obj, CloudObject* cloud);
  void ClampNearPlaneFor(double radius);
  // Harness only: load a FIXED dock/viewport layout and never write it back.
  // The live app rewrites imgui.ini as you work, and viewport height feeds the
  // LOD star budget — so a harness sharing that file renders differently
  // depending on what you were doing, which faked a regression once already.
  void UseFixedUiState(const char* iniPath);
  float rotation{};
  float pitch{};
  float roll{};
  float zoom{45.0f}; // FOV in degrees (lower = zoomed in)
  float cameraSpeedFactor{1.0f}; // user multiplier for camera move speed

  // ── Deep zoom (scroll) ──────────────────────────────────────────────────
  // Scroll first narrows FOV (`zoom`) exactly as before; once FOV bottoms out
  // it SEAMLESSLY continues as a forward dolly toward the screen centre — one
  // continuous, infinite zoom-in that reveals LOD detail as it approaches.
  //
  // REVERSIBLE: the whole zoom is a pure function of a single scalar `zoomLevel`
  // measured from a fixed anchor (the camera pose + forward-target point at the
  // moment a zoom gesture begins). So zoom in then out returns EXACTLY to where
  // you started — it is a zoom, not accumulated movement. The anchor is
  // recaptured whenever the camera moves by any OTHER means (fly, rotate,
  // keyframe playback, Locate) via invalidateZoomAnchor().
  double zoomScrollAccum{0.0};    // pending scroll ticks, eased in over frames
  unsigned scrollEvents{0};       // every wheel tick, UI or not: the idle drift watches it
  float  forwardTargetDist{-1.0f};// distance to what the camera looks at (screen centre); <0 = nothing ahead
  float  forwardTargetRad{0.0f};  // radius of that target
  bool   zoomAnchorValid{false};
  dvec3  zoomAnchorCamPos{};       // camera world position when the gesture began (absolute double)
  dvec3  zoomTargetWorld{};        // the point being zoomed toward (absolute double)
  float  zoomAnchorFov{45.0f};     // FOV when the gesture began
  double zoomLevel{0.0};           // notches from the anchor: 0 = start, + = zoomed in
  void   applyZoom(float ticks);   // +in / -out; seamless FOV→dolly, reversible
  void   invalidateZoomAnchor() { zoomAnchorValid = false; }  // call on any non-zoom camera move

  // ── Visual size exaggeration ──
  // Objects store their REAL radius (AU); this factor only scales rendering.
  bool  exaggeratedSizes{false};
  float sizeExagFactor{750.0f};
  bool  sizesDirty{false};  // set on toggle; main loop regenerates meshes
  float activeSizeExag() const { return exaggeratedSizes ? sizeExagFactor : 1.0f; }
  void syncMatrixFromEuler();   // rebuild camMatrix from rotation/pitch/roll
  // Set the view orientation from an exact matrix (row-major 3x3) and refresh the
  // Euler mirror — used by keyframe playback to restore the precise aim.
  void SetCameraMatrix(const float m[9]) { for (int i = 0; i < 9; ++i) { camMatrix[i] = m[i]; gViewRotD[i] = (double)m[i]; } syncEulerFromMatrix(); }
  // Deep-zoom precise variant: keeps the interpolated view rotation in DOUBLE
  // (gViewRotD), so the CPU-side view-space centre stays smooth as the
  // orientation plays back instead of jittering on the float camMatrix.
  void SetCameraMatrixD(const double m[9]) { for (int i = 0; i < 9; ++i) { gViewRotD[i] = m[i]; camMatrix[i] = (float)m[i]; } syncEulerFromMatrix(); }

  // ---- Simulation state ----
  std::vector<RayTracerObject>        rayTracedObjects{};
  std::vector<RayTracerObjectDoppler> rtDopplerObjects{};   // populated when dopplerMode is on
  std::vector<RtTri>                  rtTriangles{};         // free-object triangles (both paths)
  std::vector<BVHNode>                rtNodes{};             // free-object BVH nodes (both paths)
  bool rayTracerView{false};
  // Which SLOT is fullscreen. It does NOT choose a renderer: the Cinematic
  // View's content is cinematicRaster's job. The old name (raytracerIsMain)
  // claimed otherwise and misled for a long time.
  bool cinematicFullscreen{true};   // false = viewport fullscreen, cinematic in the PiP
  bool cinematicViewEnabled{true};   // master on/off for the Cinematic View (both modes). RT runs only when on + Realistic
  int  raytracerMethod{0};       // 0 = Simple, 1 = Geodesic, 2 = Geodesic Acyclic
  // ── Cinematic View content ──
  // The Cinematic View (secondary window) shows one of two things, chosen here.
  // The Viewport (nav rasterizer) is never affected by this.
  bool cinematicRaster{true};    // false = Realistic (raytracer), true = Performant (HDR rasterizer). Persisted.
  bool realisticRasterView{false}; // per-pass: this pass renders the realistic HDR rasterizer
  bool cinematicBlank{false};      // per-pass: cinematic slot with the view OFF → render black
  void SetPassView(bool cinematicSlot); // set rayTracerView / realisticRasterView / cinematicBlank
  void CineBlankIfNeeded();        // clear the bound target to black when cinematicBlank
  bool dopplerMode{false};       // true = use Doppler shader variants
  float dopplerVelScale{1.581e-5f}; // v/c per AU/yr: 1/c = 1/63241 → physically real Doppler
  float dopplerBrightnessStr{2.0f}; // brightness exponent: brightness *= D^this
  float dopplerColorStr{1.0f};   // color shift exponent (T *= D^this for stars, RGB tilt for clouds)
  float nebulaDetail{0.0f};      // 0=uniform look, 1=max per-particle hash variation
  float unresolvedStrength{3.4f};// unresolved-star field brightness (0 = off)
  // SPRITE SIZES ARE A FRACTION OF RENDER HEIGHT, not an absolute pixel count.
  // The haze lobe was a fixed 8..160 px and the dust/gas puffs were clamped to
  // absolute pixels, so doubling the render height halved every sprite's size
  // RELATIVE to the frame. Brightness here comes from sprites overlapping, so a
  // 4K render of the same scene had less overlap than a 1080p one: thinner dust
  // lanes, a weaker milky haze, and a generally darker, streakier image that no
  // slider could recover. Sizes are calibrated at this height and scale with it.
  // 0 = off (absolute pixels, the old behaviour).
  // 720 is the signed-off default: at a 1080p render that draws sprites at 1.5x,
  // which is denser than the pre-calibration look, and the user picked it.
  float spriteRefHeight{1080.0f};
  float unresolvedSize{63.37f};   // unresolved lobe angular width (x fixed PSF floor)
  float resolvedCut{0.0f};       // only stars brighter than this draw as sharp cores
  float gasStrength{2.0f};       // glowing-gas emission near hot young stars (0 = off)
  float farFalloff{0.08f};       // far-field light compression (1 = exact flux, deep field black)
  // Stops of star-field brightness against planets. -3.6 was found by eye; kept
  // as a live slider (deliberately NOT saved in projects) so it can be retuned
  // once auto exposure works. 0 = the old equal-brightness look.
  float starFieldStops{-6.851f};
  // A POINT (a planet or star far enough away to be a sub-pixel dot) is a light
  // source, not a lit surface, so its dot goes on the star scale: the star field
  // dimming plus this many stops. 0 = exactly star scale. Applied only to the dot,
  // fading out by the mesh handover so resolving into a disc never pops. Not saved.
  float pointObjectStops{1.7f};
  // Hot matter (planets coming apart) shines by its heat as a black body does;
  // 0 = as in life, in stops from that. Saved in projects.
  float hotMatterStops{-9.5f};
  // Hot Matter Range: 1 = true; lower squeezes what is brighter than sunlit ground
  // toward it by that power (collision::HotSqueeze). Saved in projects.
  float hotMatterRange{0.93f};
  float farGalaxyStops{5.8f};    // Distant Galaxies, stops
  float realStarStops{3.0f};     // Real Stars, stops
  float nearGalaxyStops{-2.0f};  // Nearby Galaxies, stops
  float lightHold{1.0f};         // Hold Look With Distance: 0 = a cloud's light piles up as it gets small in the view, 1 = it looks as it does close
  float glareLimit{6.0f};
  // Post Processing (tonemapFrag): sensor grain, a sky-glow gradient, darker
  // corners and colour fringing toward the edges. All 0 = off. Saved.
  float ppGrain{1.0f};
  float ppShadow{0.0f};      // Shadow Lift: dim light is brought up, bright light and black sky are not
  float ppColour{0.0f};      // Colour: weak colours are strengthened, vivid ones left
  float ppContrast{0.0f};    // Contrast: darks darker, brights brighter
  float ppClip{0.0f};        // Highlight Clip: the brightest light burns out to white (tonemapFrag)
  float ppPointSoft{0.0f};   // Point Softness: a point bleeds into the pixels beside it
  float ppFloor{0.0f};       // Sensor Floor: black sky sits a little above zero
  float ppSkyGlow{0.99f};
  float ppVignette{0.6f};
  float ppAberration{1.0f};
  float ppSpikeVary{1.0f};      // spikes bend and shorten toward the frame edges (spikeStreakFrag)
  float ppEdgeSoft{1.0f};       // points smear outward toward the frame edges (tonemapFrag)
  float ppDeepSky{0.32f};        // faint stars and uneven glow behind everything (deepSkyFrag)
  float ppSpikeTexture{0.31f};   // spikes broken and uneven along their length (spikeAccumFrag)
  GLuint deepSkyProgram{0};
  // Star streaks: in exploration, galaxy stars are drawn as the line they
  // crossed on screen over this long (seconds), so flying fast through a galaxy
  // streaks the near ones. 0 = off.
  float starStreak{0.02f};
  double streakLastAnchor[3]{0, 0, 0}, streakLastTranslate[3]{0, 0, 0}, streakLastLen{0.0};
  bool   streakHasLast{false};
  double streakVel[3]{0, 0, 0};      // the eased travel, AU a second
  void   UpdateStarStreak();
  void   NoteStreakCamera();
  float reflGlareLimit{1.5f};  // the same limit for bodies that only reflect light: planets and moons (0 = same as Glare Limit)      // times over white a pixel may feed into bloom and spikes (0 = off)
  float starDepth{0.0f};       // how fast star light falls with distance from the camera (see DepthRef)
  float nearStarStops{0.5f};   // cap on a near star particle's brightness gain, in stops
  // How far exposure rises to undo the star field dimming: what auto exposure
  // gives a frame of stars, and what manual Exposure always applies, so turning
  // auto off leaves the star field as auto shows it. The raytracer never dims.
  float StarFieldLift() const {
    return rayTracerView ? 1.0f : std::pow(2.0f, std::max(-starFieldStops, 0.0f));
  }
  float ManualExposure() const { return rtExposure * StarFieldLift(); }
  // Next exposure jumps to its target instead of easing (scene load, auto re-enabled).
  void ResetAutoExposureTransition();
  // Auto exposure (tonemapFrag): meter the light on the whole screen. A frame of
  // stars rises until they look as they did before the star field dimming (the
  // ceiling is tied to starFieldStops); a bright planet pulls it down. The empty
  // sky never rises above rtExposure. Live tuning values, NOT saved in projects
  // yet. On by default.
  bool  autoExposure{true};
  // The ground drawn over this pass's scene, for the tonemap: dust behind it
  // must not be lit in front of it. 0 = no ground in this pass.
  unsigned landCoverTex{0}, landSkyCoverTex{0};
  float    landCoverFade{0.0f};
  float landAeDim{1.0f};            // landed under a low or set sun: the picture is allowed to stay this much darker
  float aeLimit{0.18f};             // average on-screen brightness to aim for
  float aeMaxDarkenStops{-16.0f};    // furthest a bright frame can pull exposure down
  // Brightest REGION of at least aeHiSize (fraction of frame height): catches a
  // small but blazing object that barely moves the mean. Smaller things (stars,
  // far dots) spread out over the region and do not count.
  float aeHiLimit{0.09f};            // how bright that region may come out
  float aeHiSize{0.016f};            // smallest object that counts, fraction of frame height
  // How much a SMALL bright region counts: the meter takes the power mean of
  // region brightnesses, (mean of region^p)^(1/p). p = 1 is the plain average;
  // high p approaches the single brightest region, which made one planet corner
  // at the frame edge flip the whole exposure. Clamped to 8 for float headroom.
  float aeHiPower{3.6f};
  float aeSpeedStops{8.0f};         // transition speed toward the target, stops per second
  // Brightness of the point-source stand-in a planet/star/black hole/nebula
  // falls back to once it is too small for the rasterizer to resolve (see
  // DrawObjectImpostor). 0 = off, which renders exactly as before the stand-in
  // existed; 1 = the flux the object's own surface shader implies.
  float impostorStrength{1.0f};
  float dustStrength{1.0f};     // dust extinction amount (0 = off)
  float dustInfluence{1.0f};     // world-space dust radius, set from the cloud bounds
  float dustReddening{0.72f};    // wavelength tilt (blue absorbed more than red)
  float starsFront{1.0f};        // project value of the Stars in Front look
  float armBias{1.0f};           // project value of the Follow Arms look
  float knots{1.0f};             // project value of the Star Knots look
  float grain{1.0f};             // project value of the Star Grain look
  float dustFlat{0.0f}, dustTear{0.0f}, pointSharp{0.0f};   // Flat Dust, Torn Edges, Sharp Points (0 = off)
  float glowJoin{1.0f};          // project value of the Join Glow look
  float laneJoin{1.0f};          // project value of the Join Lanes look
  float laneThin{0.6f};          // project value of the Thin Lanes look
  float coreGlow{1.0f};          // project value of the Core Glow look
  float armLight{1.0f};          // project value of the Arm Light look
  float dustWeave{1.0f};         // project value of the Filaments look (see cloudFrag, pass 3)
  float dustDarkest{0.02f};      // transmittance of the densest dust (0 = opaque)
  float dustSettle{1.0f};        // how far dust settles to the cloud's own plane
  float popColour{0.0f};         // stellar population colour gradient (0 = off)
  float starLumSpread{1.84f};     // stellar luminosity range, ln(range); 0 = old flat
  float spikeThreshold{0.21f};   // absolute level a source must pass to spike
  // Pivot that holds MEAN star flux constant however wide the spread is, so
  // widening the range does not also change how bright every galaxy is.
  // Solved numerically over vMag = h^3, the distribution cloudVert draws.
  float starLumPivot(bool coreWeighted) const { return starLumPivot(coreWeighted, starLumSpread); }
  float starLumPivot(bool coreWeighted, float spread) const;
  float dustContrast{1.0f};     // 1 = linear; >1 concentrates dust in dense regions
  float dustCoverage{0.30f};     // fraction of clumped regions that bear dust
  float dustClumpScale{0.13f};    // dust clump cell size (x influence radius)
  float  starSize{1.0f};         // scale on resolved star-core sprites
  int    starBudget{80000};      // starfield: max points drawn per frame
  float dustGlow{1.4f};         // dust in-scatter: 0 = extinction only, >0 = glowing dust
  float dustPhaseG{0.05f};       // scatter directionality: 0 = even everywhere, high = backlit-only
  float dustSkinDepth{8.0f};    // clump-scale self-shadow march step (in clump radii)
  float dustSkinContrast{6.5f}; // opacity per clump radius → how hard shape is exposed
  int   dustDetail{14000};        // target # of points the dust samples (fixed resolution)
  float dustSampleFrac{1.0f};    // computed each frame = dustDetail / cloud points sent
  float edgeLightStrength{2.5f};  // screen-space rim light on dust edges (0 = off)
  bool  edgeBody{true};           // dust is lit as a body (a lit side shading off into it), not only along its outline (tonemapFrag, uEdgeVol)
  float edgeReach{0.25f};         // how far toward the light the dust in the way is looked for
  float edgeShadow{10.0f};        // how fast the light dies inside dust
  float dustCenter[3]{0,0,0};    // primary cloud centre (camera-relative) — anchors the clump pattern
  float bhSchwarzschildRadius{0.05f}; // BH Schwarzschild radius sent to geodesic shaders
  // ── Time step vs playback ──
  // simSpeed:      the TIME STEP — dt per recorded frame = kDtYears · simSpeed.
  //                Log range 1e-6 .. 1e11 (a sixtieth of a second .. tens of Myr): a solar
  //                system needs hours, a galaxy needs ~1e5 yr, and the same
  //                scene may hold both — see dynamics.h for how bodies whose
  //                orbit a given dt cannot resolve are carried analytically.
  // playbackSpeed: recorded frames per tick / kBaseFramesPerTick, INDEPENDENT
  //                of dt. It used to hold world-time-per-tick constant across
  //                sim speeds; over ten orders of magnitude of dt that is
  //                meaningless, and it forced Play off its own slider. The UI
  //                shows the resulting world rate ("≈ 3 Myr/s") instead.
  // framesThisTick: frames to advance this tick (fractional remainder carried
  //                 in an accumulator), capped at kMaxSteps physics steps.
  static constexpr float kBaseFramesPerTick = 5.0f;
  static constexpr float kSimSpeedMin = 1.0e-6f, kSimSpeedMax = 1.0e11f;
  float simSpeed{1.0f};        // ACTIVE step (dt of recorded data)
  float pendingSimSpeed{1.0f}; // UI-edited value; applied via Save (clears data)
  // Boost on the force one galaxy's halo exerts on ANOTHER galaxy's particles
  // (1 = physical). Higher makes distant galaxies fall together and merge much
  // faster; a galaxy's own halo is never scaled, so its structure is unchanged.
  float haloMergeStrength{1.0f};
  float playbackSpeed{0.2f};   // 1 = 5 frames per tick; the default 0.2 is ONE step per frame
  // Simulated time since the app started, in years: every step played adds its
  // length (backward subtracts). Shown as a date in exploration.
  double simClockYears{0.0};
  double simClockStep{0.0};            // the step the clock last ran at, in years
  unsigned int simFrameSeen{0};        // SimFrame() at the end of last frame
  bool   simAny{false};                // something in the scene is simulated
  bool   fixedTick{false};             // --compare: a frame is a set number of steps
  void   DrawExplorePlayPanel(const std::vector<PhysicsObject>& physicsObjects, const std::vector<std::unique_ptr<CloudObject>>& clouds, unsigned int maxBuf, unsigned int minDomain);
  float  explorePanelTop{0.0f};      // where the timeline shown while playing starts, 0 = not shown
  struct PlayheadState { unsigned int maxBuf, minDomain, domain, entry; };
  PlayheadState StepPlayhead(const std::vector<PhysicsObject>& physicsObjects, const std::vector<std::unique_ptr<CloudObject>>& clouds);
  unsigned int SimFrame(const std::vector<PhysicsObject>& physicsObjects, const std::vector<std::unique_ptr<CloudObject>>& clouds) const;
  void   GoToFrame(std::vector<PhysicsObject>& physicsObjects, std::vector<std::unique_ptr<CloudObject>>& clouds, unsigned int frame);
  void   NoteSimulationReset(const std::vector<PhysicsObject>& physicsObjects, const std::vector<std::unique_ptr<CloudObject>>& clouds);
  // keepStart: a reset still goes back to where the recording first began.
  void   ForgetRecording(std::vector<PhysicsObject>& physicsObjects, std::vector<std::unique_ptr<CloudObject>>& clouds, bool keepStart = false);
  // Planets coming apart (collision.cpp).
  int    collisionParticles{10000};                          // both planets together
  float  stepBeforeCollision{0.0f}, stepForCollision{0.0f};  // the step a collision brought down, put back by a reset
  bool   DrawCollision(RenderedObject& ro);                  // false: still whole at the frame shown
  bool   InPieces(const RenderedObject& ro) const;
  bool   DrawCollisionRings(PhysicsObject& obj);
  bool   DrawRingSheets(PhysicsObject& obj);       // rings a passing body has disturbed (ringDyn.cpp)
  void   DrawImpacts(std::vector<PhysicsObject>& objs);   // rock and vapour thrown out by impacts (impact.cpp)   // a torn planet's rings (collision.cpp); true = handled
  int   framesThisTick{1};
  // Slowest useful playback: every recorded frame is displayed
  // (framesThisTick == 1).
  float minPlaybackSpeed() const { return 1.0f / kBaseFramesPerTick; }
  // Auto step: dt = T / autoStepsPerOrbit for the target's dynamical time.
  // The target is what you have selected; with nothing selected, the largest
  // simulated cloud (the thing that needs the speed), else the fastest body.
  int    autoStepsPerOrbit{1000};
  // Landmarks on the step slider: what step lets each thing in the scene move
  // (T / autoStepsPerOrbit), revealed on hover, click sets the pending step.
  struct DynLandmark { std::string label; double T; };
  std::vector<DynLandmark> dynLandmarks;   // filled each frame by UpdateSceneDynamics
  double dynAutoT{0.0};        // dynamical time of the Auto target (s), set each frame by main; 0 = none
  const char* dynAutoLabel{""};// what that target is
  double dynFastestT{0.0};     // fastest dynamical time in the scene
  void  ComputeFrameAdvance();  // call once per tick, after pause state is final
  bool paused{true};
  bool playingForward{true};

  // ---- RAM budget for frame history (GB) ----
  float ramBudgetGB{1.0f};  // user-configurable: 1–128 GB

  // ---- App mode: Creative (the editor) or Exploration ----
  // Exploration is a different PLACE, not a view setting: fullscreen cinematic
  // raster, one top bar with a way back, and nothing to do but move. Anything
  // that is editor-only checks exploring() and stays out.
  //
  // Entering forces the four view flags below and remembers the editor's own
  // values; leaving puts them back. Three of those flags are saved in the
  // project, so without the round-trip a visit to exploration would quietly
  // rewrite the editor setup. creativeViewForSave() is what the saver reads.
  enum class AppMode { Creative, Exploration };
  AppMode appMode{AppMode::Creative};
  bool exploring() const { return appMode == AppMode::Exploration; }
  struct CreativeViewFlags {
    bool editorViewport{false};
    bool cinematicFullscreen{false};
    bool cinematicViewEnabled{false};
    bool cinematicRaster{true};
  };
  CreativeViewFlags creativeView{};
  CreativeViewFlags creativeViewForSave() const {
    if (exploring()) return creativeView;
    return { editorViewport, cinematicFullscreen, cinematicViewEnabled, cinematicRaster };
  }
  void EnterExploration(bool fresh = false);
  void LeaveExploration();
  // Flying: the cursor is captured and the mouse looks around. Esc opens the
  // menu (cursor back; the same text menu as the opening screen, see
  // DrawLaunchMenu); Esc or Continue there returns to flying.
  // Search and the quit dialog also free the cursor while they are open.
  // ── Landing: standing on a planet (landingMode.cpp) ──
  bool   landed{false};
  bool landHasAir{false};
  bool   landHeadless{false};      // set by the harness: stay landed outside exploration
  int    landObj{-1};
  // On a world by day the sky and the ground cover all of space. The main
  // view's ground pass notes the frame it found that on; the frame after it,
  // the clouds of space are not drawn (Draw, FlushFarGalaxies).
  bool landMainPass{false};
  unsigned long long landHideStamp{~0ull - 8};
  bool SpaceHiddenNow() const;
  int    landRequest{0};           // 1 = l (fly down, or leave), 2 = L (land at once; on the way down or up: arrive now), 3 = give up the way down
  bool   exploreTurnKeyPressed{false};
  static constexpr float kFlyBoost = 6.0f;   // Ctrl, flying
  bool   landDescentSkip{false};   // Enter on the way down: set down as soon as the ground is built
  // Flying down to the spot before the ground takes over.
  bool   landDescentActive{false};
  int    landDescentObj{-1};
  std::string landDescentName;
  dvec3  landDescentSpot{0, 1, 0};    // the spot, in the body's own space
  dvec3  landDescentFrom{0, 1, 0};    // centre -> camera at the start, world
  double landDescentH0{1.0}, landDescentT{0.0};
  float  landDescentRot0[9]{1,0,0, 0,1,0, 0,0,1};
  float  landDescentZoom0{45.0f};
  // Leaving with l: the same flight, upwards, back to where you came down from.
  bool   landAscentActive{false};
  int    landAscentObj{-1};
  std::string landAscentName;
  dvec3  landAscentN0{0, 1, 0}, landAscentN1{0, 1, 0};   // centre -> camera, world: at the ground, and at the top
  double landAscentH0{1.0}, landAscentH1{1.0}, landAscentT{0.0};
  float  landAscentRot0[9]{1,0,0, 0,1,0, 0,0,1}, landAscentRot1[9]{1,0,0, 0,1,0, 0,0,1};
  float  landAscentZoom0{60.0f}, landAscentZoom1{45.0f};
  void   StartLandAscent(std::vector<PhysicsObject>& physicsObjects);
  void   HarnessParkAt(std::vector<PhysicsObject>& physicsObjects, const std::string& name, double radii);
  void   StartLandDescent(std::vector<PhysicsObject>& physicsObjects, int idx, const dvec3& dir);
  void   StepLandAscent(std::vector<PhysicsObject>& physicsObjects);
  // The ring on the ground where l would put you: camera-relative points.
  int    landMarkCount{0};
  dvec3  landMark[49];
  void   StepLandDescent(std::vector<PhysicsObject>& physicsObjects);
  double landPos[3]{0.0, 0.0, 0.0};   // on the site: east, up, south, metres
  bool   landFlying{false};           // off the ground: Space lifts off, and coming down onto the ground walks again
  bool   landFlyCheck{false};         // a landing put back from memory: work out which of the two it was
  float  landRoll{0.0f};             // sideways tilt brought in from space flight; it levels out by itself
  // Free flight low over a world: its ground is built under the camera and
  // comes into the picture by height (StepLandFree, landingMode.cpp).
  int    landFreeObj{-1};             // the world the camera is low over, or -1
  bool   landFreeOwns{false};         // the site in memory is that world's, and the free flight is using it
  double landFreeIn{0.0};             // 0..1: a site just built comes in over a moment, one left behind goes out
  double landFreeHeightM{-1.0};       // height the speed goes by, metres; under 0 = not low over anything
  double landFreeEyeM{0.0};           // the eye above the ground under it, metres (site built)
  int    landFreeCandObj{-1};
  dvec3  landFreeCand{0.0, 1.0, 0.0};
  double landFreeCandAt{0.0};
  int    landFreeSavedObj{-1};        // the world "where you came from" was last noted for
  double landFreeFloorM{-1.0};        // no ground to show yet: held above this height (metres above the sphere), -1 = not held
  float  landFreeSlow{1.0f};          // and slowed toward it
  bool   landFreeFailed{false};       // a site could not be made here: do not hold for one
  int    landSpinPrevObj{-1};         // the world whose turning was last followed, and how it stood then
  double landSpinPrev[9]{};
  double landFreeCamT[3]{};           // the camera the free flight's numbers are for (other passes have other cameras)
  float  landFreeCamM[9]{};
  int    landSpinFrame{-1};
  int    landFreeCarryObj{-1};        // the world free flight is low over: the camera is carried with it after it has been stepped
  bool   landFreeLive{false};         // the ground's place in the picture was worked out this frame
  int    landCarryObj{-1}, landCarryFrame{-1};
  std::string landCarryName;
  dvec3  landCarryLast{0.0, 0.0, 0.0}, landCarryLastOff{0.0, 0.0, 0.0};
  bool   LandFreeCarrying() const { return !landed && landFreeCarryObj >= 0; }
  void   LandFreeCarry(std::vector<PhysicsObject>& physicsObjects);
  bool   LandSpinStep(const PhysicsObject& o, int idx, const double R[9], dvec3& axis, double& angle);
  double landSpinPrevRad{0.0};
  void   CarryCameraOverJump(std::vector<PhysicsObject>& physicsObjects, std::vector<std::unique_ptr<CloudObject>>& clouds);
  bool   timeJump{false};
  void   LandFreeNoteCam();
  bool   LandPassIsFree() const;
  float  LandSkyShare(const RenderedObject& ro) const;   // how much of a world's air and clouds the ground view's sky draws from here
  bool   landSkyInner{false};
  bool   LandHides(const RenderedObject& ro) const;
  void   StepLandFree(std::vector<PhysicsObject>& physicsObjects);
  void   LandFreeLeave(std::vector<PhysicsObject>& physicsObjects);
  double LandFlySpeed(double heightM) const;
  float  landYaw{0.0f}, landPitch{0.0f};
  double landDatumM{0.0};
  double landEyeM{1.7};            // eye height above the ground, metres
  dvec3  landP0{0, 1, 0}, landE{1, 0, 0}, landN{0, 0, 1};   // the site's frame in the planet's own space
  double landSavedTranslate[3]{0.0, 0.0, 0.0};   // the world as seen from where you came down: camera-relative, so it follows the world
  float  landSavedMatrix[9]{1,0,0, 0,1,0, 0,0,1};
  float  landSavedZoom{45.0f};
  int    landDebug{0};
  std::string landMessage, landName;
  double landMessageAt{-1.0};
  bool   Landed() const { return landed; }
  // The spot on a world under the middle of the view: its latitude and
  // longitude, drawn beside the cursor.
  bool        surfCoordOn{false};
  dvec3       surfCoordRel{};
  std::string surfCoordText;
  void   UpdateSurfaceCoords(std::vector<PhysicsObject>& physicsObjects);
  int    landHintObj{-1};          // the highlighted body, if you could land on it
  bool   CanLand(const PhysicsObject& o) const;
  void   HandleLandRequest(std::vector<PhysicsObject>& physicsObjects);
  bool   LandOn(std::vector<PhysicsObject>& physicsObjects, int idx, const dvec3& dirWorld, bool keepSaved = false);
  bool   PrepareLanding(std::vector<PhysicsObject>& physicsObjects, int idx, const dvec3& dirWorld, struct LandInputs& in);
  // Coming down and going up, the ground is drawn from the flying camera and
  // faded in over the globe by height.
  const RenderedObject* landApproachHide{nullptr};   // the globe is not drawn this frame: the ground view has replaced it
  float  landApproachFade{0.0f};
  float  landApproachNear{0.0f};     // the same by the old, lower heights: what the ground view's exposure and dusk go by
  int    landApproachObj{-1};
  double landApproachCam[3]{0, 0, 0};
  float  landApproachView[9]{1,0,0, 0,1,0, 0,0,1};
  bool   landDatumReady{false};
  double landDescentH1{0.0};          // where the flight ends, above the sphere: eased to the real ground once it is known
  void   UpdateLandApproach(PhysicsObject& o, int idx, bool free = false);
  void   ComputeLandDatum();
  bool LandFollow(std::vector<PhysicsObject>& physicsObjects, int idx, const dvec3& subP, double eyeM, bool landedMode, bool mayMove);
  // Building ahead: the spot under the landing ring, once it has rested there a moment.
  int    landCandObj{-1};
  dvec3  landCandDir{0, 1, 0};
  double landCandAt{0.0}, landPreSeenAt{0.0}, landDescentWall{0.0}, landStillSince{0.0};
  double landSpinRef[9]{1,0,0, 0,1,0, 0,0,1};   // the body's orientation the saved space camera belongs to
  int    landWarm{0};            // frames left of drawing a just-built site unseen, so its first-frame work is not a hitch later
  bool   landPrewarmed{false};
  float  landStillMat[9]{};
  double landStillPos[3]{};
  double landClockSeen{0.0};          // simClockYears when the two were last moved
  double landCloudClock{0.0};         // seconds of wind on the ground (see DrawLanding)
  double landGroundClock{0.0};        // seconds for waves and swaying plants
  double landBuildMs{0.0};            // what the last slice of site building cost
  bool   landPreValid{false};         // a site prepared at the start of a descent
  int    landPreObj{-1};
  std::string landPreName;
  void   LeaveLanding(std::vector<PhysicsObject>& physicsObjects, bool stayHere = false, bool keepSite = false);
  void   StepLanding(std::vector<PhysicsObject>& physicsObjects);
  void   DrawLanding(std::vector<PhysicsObject>& physicsObjects);
  void   DrawLandingHud();
  int    LandingPick(std::vector<PhysicsObject>& physicsObjects, dvec3& dirWorld) const;
  void   LandingAxes(const PhysicsObject& o, dvec3& up, dvec3& east, dvec3& south) const;
  void   LandingView(float out[9]) const;
  bool   exploreMenuOpen{false};
  bool   flightCaptured{false};
  double flightLastX{0.0}, flightLastY{0.0};
  bool   exploreFlying() const {
    return exploring() && !exploreMenuOpen && !exploreSearchOpen && !showQuitDialog && !LaunchBusy();
  }
  // ── Launch menu ──
  // The program opens straight into the last world, running live, with the
  // list of worlds drawn over it as plain text. Nothing else is on screen
  // while it is up, and the camera eases back to the saved view behind it.
  bool        launchMenu{false};
  int         launchSel{0};
  std::string launchLoadedFile;                 // the world behind the menu
  std::string launchPendingFile;                // a world chosen; loads after one "Loading" frame
  int         launchPendingKind{0};             // 0 load file, 1 new empty world
  bool        launchPendingShown{false};
  bool        launchAnim{false};
  bool        launchAnimPending{false};
  int         launchAnimHold{0};                // frames to wait for a newly loaded scene's scale
  // Resting on another world in the opening list shows it: fade to black,
  // load, fade back in. 0 idle, 1 fading out, 2 black (loads next frame), 3 fading in.
  int         launchPrevPhase{0};
  bool        launchPrevBlackShown{false};
  float       launchPrevFade{0.0f};
  std::string launchPrevRest;                   // the world the selection is resting on
  double      launchPrevRestAt{0.0};
  bool        menuSaveAs{false}, menuSaveAsFocus{false};   // the Save as row is a name field
  double      menuSavedAt{-10.0};
  double      launchAnimT{0.0}, launchAnimDur{5.0};
  double      launchAnchor[3]{0, 0, 0}, launchTrans[3]{0, 0, 0};
  float       launchZoom{45.0f}, launchZoomFrom{45.0f};
  double      launchPull{0.0};
  float       launchRot[9]{1, 0, 0, 0, 1, 0, 0, 0, 1};
  static constexpr float kLaunchRoll = 0.60f;   // radians the view starts rolled by (about 34 degrees)
  // Nothing of a sphere this size round this body can be on screen (it is
  // behind the camera or off to one side), or it is under minPx of radius.
  // For skipping per-body work whose result could not be seen.
  bool BodyOutOfView(const RenderedObject& ro, double radius, float minPx) const;
  bool        LaunchBusy() const { return launchMenu || launchAnim; }
  // A world just loaded is kept behind black until it runs smoothly: the
  // first seconds build galaxies, pictures and surfaces a few a frame, and
  // that is not shown. Over when no such work was noted (warmWork) and frame
  // times have held steady for half a second, or after kWarmMaxSec whatever.
  bool        sceneWarming{false};
  int         warmWork{0};                      // warm-up work noted this frame (card bakes, galaxies made real)
  int         warmFrames{0}, warmCalm{0};
  double      warmStart{0.0};
  float       warmBest{1.0f}, warmFade{0.0f};
  static constexpr double kWarmMaxSec = 12.0;
  bool        warmHideMenu{false};              // program start: the menu waits too, so it opens over a world
  void        BeginSceneWarmup(bool hideMenu = false);
  void        StepSceneWarmup();
  void        StartLaunchAnim(double seconds);
  void        StepLaunchAnim();
  void        DrawLaunchMenu(const SceneCallbacks& cb);
  void        DrawLoadingScreen();
  // When each world was last opened (seconds since 1970), kept in settings.json.
  std::map<std::string, long long> recentOpened;
  void        NoteProjectOpened(const std::string& file);
  std::string MostRecentProject();
  void        SortProjectsByRecent();
  void   CloseExploreMenu();
  void   SyncFlightCapture();
  void DrawExplorationUI(std::vector<PhysicsObject>& physicsObjects,
                         std::vector<std::unique_ptr<CloudObject>>& clouds,
                         const SceneCallbacks& cb);
  // Exploration maps (explorationMap.cpp): Solar, Galaxy and Universe, stacked
  // down the right edge, each framing its own context around you.
  void DrawExplorationMap(std::vector<PhysicsObject>& physicsObjects,
                          std::vector<std::unique_ptr<CloudObject>>& clouds);
  void DrawExplorationMapPanel(int kind, float x, float y, float side,
                               std::vector<PhysicsObject>& physicsObjects,
                               std::vector<std::unique_ptr<CloudObject>>& clouds);
  struct ExplorationMapState {
    double radius{0.0};      // shown sphere radius in AU, eased toward the context target; 0 = jump
    double userLog{0.0};     // scroll offset from the target, ln(radius); springs back to 0
    double lastScroll{-1e9}; // ImGui time of the last scroll on this map
    float  yawOff{0.0f};     // drag offsets from following the camera, eased back on release
    float  tiltOff{0.0f};
    double away{0.0};        // 0 = centred on you, 1 = centred on the anchor (system / galaxy)
    // The anchor the map centres on, by identity, and the one before it, so a
    // switch (flying from one system to the next) glides instead of jumping.
    int    anchorObj{-1}, anchorCloud{-1};
    int    prevObj{-1},   prevCloud{-1};
    double anchorBlend{1.0}; // 0 = at the previous anchor, 1 = at the current one
  };
  ExplorationMapState mapState[3];   // 0 Solar, 1 Galaxy, 2 Universe
  // The atlas: the map card plus the in-world labels, toggled together with M.
  // One card shows ONE of the three scales: the one that fits where you are,
  // unless a breadcrumb segment was clicked (mapKindManual).
  ImFont* exploreFont{nullptr};   // proportional sans for everything in exploration
  ImFont* uiSansFont{nullptr};    // Inter: the modern themes (Mercury, Luna)
  ImFont* uiMonoFont{nullptr};    // DejaVu Sans Mono: the terminal themes
  bool   atlasVisible{true};
  bool   atlasKeyPressed{false};
  float  atlasFade{0.0f};          // eased toward atlasVisible
  double atlasShownAt{-1e9};       // ImGui time the atlas was last turned on: labels ripple in from it
  int    mapKindManual{-1};        // -1 = follow where you are
  int    mapKindAuto{2};
  void   DrawExplorationLabels(std::vector<PhysicsObject>& physicsObjects,
                               std::vector<std::unique_ptr<CloudObject>>& clouds);
  // A search selection the maps must show: every map widens to include it and
  // draws a blinking green line to it. Set each frame by DrawExploreSearch.
  bool   mapFocusActive{false};
  dvec3  mapFocusOrigin{0.0, 0.0, 0.0}, mapFocusOffset{0.0, 0.0, 0.0};
  std::string mapFocusName;

  // ── Play from a body's point of view (exploreSearch.cpp) ──
  // p plays and pauses the simulation in exploration. The camera is LOCKED to
  // one body: it is carried along as that body moves, so you keep your place
  // beside it and still fly and look freely. Travelling to a body locks onto
  // it, sets the time step from its own orbit and clears the recorded frames;
  // with nothing locked, p locks the nearest simulated body first.
  int    exploreLockObj{-1};
  std::string exploreLockName;                        // a slot handed to another body is not the same thing
  dvec3  exploreLockLastOff{0.0, 0.0, 0.0};          // and inside its own frame, kept apart: out at 1e15 AU their sum loses the motion
  // Clouds that wait this frame: all of them while play is about a generated
  // system, all but one while it is about a galaxy.
  bool   playHoldClouds{false};
  const void* playOnlyCloud{nullptr};
  bool   CloudHeld(const void* c) const { return playHoldClouds || (playOnlyCloud && playOnlyCloud != c); }
  void   UpdatePlayHolds(std::vector<PhysicsObject>& physicsObjects, std::vector<std::unique_ptr<CloudObject>>& clouds);
  dvec3  exploreLockLast{0.0, 0.0, 0.0};              // where the locked body was last frame
  bool   exploreLockHasLast{false};
  bool   exploreCanPlay{false};                       // something to play: drives the hint
  // "Take in": inside a galaxy, looking at its centre, t flies out to where the
  // whole of it is in view. Out there there is nothing to play from, until you
  // go back (b, as after any trip) or travel to a body.
  bool   exploreGalaxyView{false};                    // the last trip was to a galaxy
  // The description of the body you just arrived at, shown under it for a few
  // seconds, or until you move off.
  int    exploreDescObj{-1}, exploreDescCloud{-1};
  std::string exploreDescName;
  double exploreDescAt{-1e9};
  double exploreLastMoveAt{-1e9};                     // last time a movement key was held in exploration
  bool   infoKeyPressed{false};
  int    exploreInfoRequest{0};                       // i: show the highlighted object's description again
  void   ShowArrivalDescription(std::vector<PhysicsObject>& physicsObjects,
                                std::vector<std::unique_ptr<CloudObject>>& clouds, int obj, int cloud);
  double explorePlayHintAt{-1e9};
  bool   explorePlayKeyPressed{false};
  bool   explorePlayKeyShift{false};
  int    explorePlayRequest{0};        // 1 play / pause, 2 the other way and play, 3 the other way
  bool   exploreKeepPace{false};       // came from the editor: its pace stands until a trip
  // ── Recording what you see in exploration (r; up / down pick the frame rate) ──
  // Gameplay keeps real time and fits the frames you got into a 60 fps video.
  // A fixed rate makes every frame drawn one frame of video and advances the
  // world by exactly that much, however long the frame took to draw.
  FILE*  xrecPipe{nullptr};
  int    xrecMode{1};                 // 0 gameplay, 1 = 24, 2 = 30, 3 = 60 fps
  int    xrecW{0}, xrecH{0};
  long long xrecWritten{0};
  unsigned long long xrecLastFrame{~0ULL};
  double xrecStartWall{0.0};
  std::string xrecPath, xrecSavedPath;
  double xrecSavedAt{-1e9};
  std::vector<uint8_t> xrecPixels;
  bool   ExploreRecording() const { return xrecPipe != nullptr; }
  int    ExploreRecordFps() const { return xrecMode == 1 ? 24 : xrecMode == 2 ? 30 : 60; }
  void   StartExploreRecording();
  void   StopExploreRecording();
  void   CaptureExploreRecording(int w, int h);
  // Play in the take-in view of a galaxy: that galaxy alone is simulated.
  int    explorePlayCloud{-1};        // the galaxy p plays, or -1
  std::string explorePlayCloudName;
  int    explorePromotedCloud{-1};    // a universe galaxy given real stars for it; handed back when play moves on
  void   SetExplorePlayCloud(std::vector<PhysicsObject>& physicsObjects, std::vector<std::unique_ptr<CloudObject>>& clouds, int cloud);
  bool   ExploreGalaxyPlay() const { return exploring() && exploreGalaxyView && explorePlayCloud >= 0 && galaxyPlayable; }
  int    exploreRateRequest{0};       // left / right arrow: halve / double the pace of time
  double exploreRate{3600.0};         // simulated seconds per real second while playing in exploration
  static constexpr double kExploreRateMin = 1.0, kExploreRateMax = 3.2e16;      // real time .. a billion years a second
  void   SetExploreRate(std::vector<PhysicsObject>& physicsObjects, std::vector<std::unique_ptr<CloudObject>>& clouds, double rate);
  bool   SetExploreLock(std::vector<PhysicsObject>& physicsObjects,
                        std::vector<std::unique_ptr<CloudObject>>& clouds, int obj, bool keepPace = false);
  void   StepExplorePlay(std::vector<PhysicsObject>& physicsObjects,
                         std::vector<std::unique_ptr<CloudObject>>& clouds);
  // THE REFERENCE FRAME: the one thing the camera goes along with, in the
  // editor and in exploration alike. A body (exploreLockObj) or a cloud
  // (explorePlayCloud while exploreGalaxyView), never both. Exploration picks
  // it by what you travel to; in the editor it is a tick box.
  void   ApplyExploreLock(std::vector<PhysicsObject>& physicsObjects, std::vector<std::unique_ptr<CloudObject>>& clouds);
  bool   ExploreLockActive() const { return exploreLockObj >= 0; }
  bool   FrameActive() const { return exploreLockObj >= 0 || FrameCloud() >= 0; }
  int    FrameCloud() const { return exploreGalaxyView ? explorePlayCloud : -1; }
  bool   IsFrame(int sel) const { return sel >= 0 ? exploreLockObj == sel : (sel <= -2 && FrameCloud() == -(sel + 2)); }     // by selection index
  void   SetReferenceFrame(std::vector<PhysicsObject>& physicsObjects, std::vector<std::unique_ptr<CloudObject>>& clouds, int sel, bool on);
  void   ClearReferenceFrame() { exploreLockObj = explorePlayCloud = -1; exploreGalaxyView = false; }
  void   FrameListErased(bool cloud, int index);       // a body or cloud left its list: the later ones moved down
  void   DrawFrameMarker(std::vector<PhysicsObject>& physicsObjects, std::vector<std::unique_ptr<CloudObject>>& clouds);
  bool   frameCamKeyed{false};                         // this frame's camera came from its keyframes: it is not carried
  bool   galaxyPlayable{true};                         // the galaxy in the frame has a pace of its own
  unsigned int frameSeenStep{0};                       // where the frame's thing was in its recording last frame
  double frameSeenClock{0.0};
  dvec3  frameCloudLast{0.0, 0.0, 0.0}, frameCloudDrift{0.0, 0.0, 0.0};

  // ── Travel to what you are looking at (exploreSearch.cpp) ──
  // t flies there along a straight line, easing out and back in; Shift+t jumps.
  // The target is whatever the atlas labels currently highlight.
  void StepExploreTravel(std::vector<PhysicsObject>& physicsObjects,
                         std::vector<std::unique_ptr<CloudObject>>& clouds);
  int    exploreFocusObj{-1}, exploreFocusCloud{-1};   // the highlighted object, set by the labels
  int    exploreTravelRequest{0};                      // 1 = travel, 2 = fast travel (set by the key)
  int    travelPendObj{-1}, travelPendCloud{-1};       // a target named by the search, used instead of the highlight
  bool   exploreTravelActive{false};
  bool   travelKeyPressed{false}, travelKeyShift{false};
  bool   travelClickPressed{false}, travelClickShift{false}, backClickPressed{false}, backClickShift{false};
  bool   goKeyPressed{false}, goKeyShift{false};       // Enter: what a left click would do (Shift = at once)
  bool   goKeyArmed{false}, travelClickArmed{false}, backClickArmed{false};   // seen RELEASED while flying: only then does a press count
  int    exploreSkipRequest{0};                        // 1 = a trip under way arrives now
  bool   travelClickHeld{false}, backClickHeld{false};   // button state last frame, for press edges
  int    travelObj{-1}, travelCloud{-1};
  std::string travelName;                              // a recycled universe slot is a different body
  dvec3  travelDir{0.0, 0.0, 1.0};                     // unit, target -> where the trip started
  double travelD0{1.0}, travelT{0.0}, travelHeld{0.0};
  float  travelFromRot[9]{1,0,0, 0,1,0, 0,0,1};
  float  travelFromZoom{45.0f}, travelToYaw{0.0f}, travelToPitch{0.0f};
  float  travelSeconds{3.0f};                          // how long a trip takes (Camera & Movement)
  // ── Travel back: b returns to where the last trip started ──
  // The whole pose is kept (position, facing, field of view), so you come back
  // looking at what you were looking at. A history, not one slot: each b goes
  // one trip further back (see travelBackStack).
  // Standing on a world when a trip began: going back puts you on the ground again.
  struct LandMemo {
    bool   valid{false};
    int    obj{-1};
    std::string name;
    dvec3  p0{0, 1, 0};
    double pos[3]{0, 0, 0};
    float  yaw{0}, pitch{0}, zoom{60.0f};
    double savedTranslate[3]{0, 0, 0};
    float  savedMatrix[9]{1,0,0, 0,1,0, 0,0,1};
    float  savedZoom{45.0f};
  };
  LandMemo landTakeoff;
  LandMemo landEditorMemo;            // stood here when the editor was opened
  LandMemo CaptureLandMemo(const std::vector<PhysicsObject>& physicsObjects) const;
  void     RestoreLanding(std::vector<PhysicsObject>& physicsObjects, const LandMemo& m);
  struct TravelPose {
    bool   valid{false};
    LandMemo land;
    double anchor[3]{0, 0, 0}, translate[3]{0, 0, 0};
    float  rot[9]{1,0,0, 0,1,0, 0,0,1};
    float  zoom{45.0f};
    double scale{1.0};                                 // focus distance there: how fast "slow" is
    int    lockObj{-1};                                // what was locked there: going back locks it again
    std::string lockName;
    bool   galaxyView{false};                          // whether that place was a galaxy seen from outside
    int    playCloud{-1};                              // the galaxy play was about there
    std::string playCloudName;
  };
  TravelPose CaptureTravelPose() const;
  void       ApplyTravelPose(const TravelPose& p);
  // Where b goes: every trip pushes the place it left, b pops the latest, so
  // several b's retrace several trips. Bounded, oldest dropped first.
  std::vector<TravelPose> travelBackStack;
  void PushTravelBack() {
    exploreKeepPace = false;      // a trip sets the pace of where it goes
    travelBackStack.push_back(CaptureTravelPose());
    travelBackStack.back().land = landTakeoff; landTakeoff.valid = false;
    if (travelBackStack.size() > 32) travelBackStack.erase(travelBackStack.begin());
  }
  TravelPose travelBackFrom, travelBackTo;             // the back trip in flight
  bool   travelBackActive{false};
  double travelBackT{0.0}, travelBackHeld{0.0};
  double travelBackHintAt{-1e9};                       // when the "Travel back" hint last appeared
  int    exploreBackRequest{0};                        // 1 = travel back, 2 = jump back
  bool   backKeyPressed{false}, backKeyShift{false};
  bool   exploreTripActive() const { return exploreTravelActive || travelBackActive || landDescentActive || landAscentActive; }
  // View share of the galaxy most in need of a detail rebuild this frame (0 =
  // every galaxy in view is as detailed as its size calls for). A trip waits on it.
  float  exploreLodBehind{0.0f};

  // ── Explore search (exploreSearch.cpp): K opens, Esc closes ──
  void OpenExploreSearch();
  void CloseExploreSearch();
  void DrawExploreSearch(std::vector<PhysicsObject>& physicsObjects,
                         std::vector<std::unique_ptr<CloudObject>>& clouds);
  // Where Locate would frame an object (a body by index, else a cloud by index).
  bool ExploreTarget(std::vector<PhysicsObject>& physicsObjects,
                     std::vector<std::unique_ptr<CloudObject>>& clouds,
                     int obj, int cloud, dvec3& origin, dvec3& offset, float& effR);
  bool   exploreSearchOpen{false};
  bool   exploreSearchWantFocus{false};
  char   exploreQuery[128]{};
  int    exploreFilter{0};           // 0 all, 1 galaxies, 2 black holes, 3 stars, 4 planets, 5 nebulae
  int    exploreSelObj{-1}, exploreSelCloud{-1};
  bool   exploreKeyPressed{false};   // K edge state
  bool   escStartedInSearch{false};  // an Esc that began while searching closes it, never quits
  // The preview: the scene rendered from where Travel would put you, at the
  // main view's own size so the shared HDR and post targets never reallocate.
  // Rendered for a few frames after the selection changes, then held.
  bool   ExplorePreviewWanted() const {
    return exploreSearchOpen && explorePreviewFrames > 0 && (explorePreviewObj >= 0 || explorePreviewCloud >= 0);
  }
  bool   BeginExplorePreviewPass(std::vector<PhysicsObject>& physicsObjects,
                                 std::vector<std::unique_ptr<CloudObject>>& clouds);
  void   EndExplorePreviewPass();
  // ── Cloud creator's cinematic preview ──
  // One cloud, alone, through the real cloud pipeline into a texture: camera at
  // camPos (in the cloud's own units, cloud at the origin) looking at it.
  // main.cpp draws the cloud between the two calls. Shares the saved-camera
  // slots with the explore preview; the two never nest.
  bool   BeginCloudPreviewPass(const double camPos[3], float fovDeg);
  void   EndCloudPreviewPass();
  GLuint cloudPreviewFBO{0}, cloudPreviewTex{0}, cloudPreviewDepth{0};
  int    cloudPreviewW{0}, cloudPreviewH{0};
  int    cpSavedFbW{0}, cpSavedFbH{0};
  bool   cpSavedRt{false}, cpSavedRaster{false};
  int    lastMainCineW{0}, lastMainCineH{0};   // the live cinematic pass's size, so a preview can reuse its buffers
  static std::vector<std::string> ListFormationFiles();
  GLuint explorePreviewFBO{0}, explorePreviewTex{0}, explorePreviewDepth{0};
  int    explorePreviewW{0}, explorePreviewH{0};
  int    explorePreviewFrames{0};
  int    explorePreviewObj{-1}, explorePreviewCloud{-1};
  bool   explorePreviewReady{false};
  bool   explorePreviewPass{false};  // inside the pass: post chain meters its own exposure (Snap)
  double epSavedAnchor[3]{}, epSavedTranslate[3]{}, epSavedViewRot[9]{};
  float  epSavedCamMatrix[9]{}, epSavedRotation{0}, epSavedPitch{0}, epSavedRoll{0}, epSavedZoom{0};
  float  epSavedNear{0}, epSavedFar{0};

  // ---- Editor viewport mode ----
  bool editorViewport{false};  // true = render scene to FBO, show in central docked window
  void BindViewportFBO();      // call before primary 3D draw; no-op when editorViewport=false
  void UnbindViewportFBO();    // call after primary 3D draw; no-op when editorViewport=false

  // ---- Secondary (PiP) render pass ----
  // Call these from main.cpp to bracket the secondary draw pass
  void BeginSecondaryPass();   // bind FBO, set viewport, clear, flip rayTracerView
  void EndSecondaryPass();     // unbind FBO, restore viewport, restore rayTracerView

  // ---- Timeline keypoints ----
  std::vector<Keypoint> keypoints{};

  // ---- Spawned camera objects ----
  std::vector<SceneCamera> sceneCameras{};
  // Secondary (PiP) view source: -1 = freecam, >=0 = sceneCameras index
  int  secondaryCameraSource{-1};
  // Saved freecam transform while the secondary pass renders another camera
  bool   secondaryOverride{false};
  double savedCamTranslate[3]{};
  float  savedCamMatrix[9]{};
  float  savedZoom{45.0f};
  // Record-camera override: swaps to the secondary-view source for the record
  // frame (and forces RT accumulation); restored afterwards.
  bool   recCamActive{false};
  bool   recSavedRayTracerView{false};
  bool   recSavedRealisticRasterView{false};
  double recSavedCamTranslate[3]{};
  float  recSavedCamMatrix[9]{};
  float  recSavedZoom{45.0f};
  void BeginRecordCamera();
  void EndRecordCamera();
  // Build a view-rotation matrix (row-major 3x3) + FOV from a camera's euler.
  void CameraViewMatrix(const vec3& rotationDeg, float out[9]) const;
  // Draw wireframe frustums for all spawned cameras (rasterized view only)
  void DrawCameraFrustums();
  struct ImDrawList* SceneDrawList() const;
  // Camera selection helpers: encode camera i as selectedIdx = -(kCameraSelBase + i).
  // The base bounds how many CLOUDS can exist before cloud sentinels -(2+i)
  // collide with camera sentinels — it used to be 1000, and a universe of ≥998
  // galaxies made every later cloud select as a nonexistent camera.
  static constexpr int kCameraSelBase = 100000000;
  static int  CameraSentinel(int i) { return -(kCameraSelBase + i); }
  int  SelectedCameraIndex() const {
    return (selectedIdx <= -kCameraSelBase) ? -(selectedIdx) - kCameraSelBase : -1;
  }
  int  SelectedObjectIndex() const { return selectedIdx >= 0 ? selectedIdx : -1; }
  int  SelectedCloudIndex() const {
    return (selectedIdx <= -2 && selectedIdx > -kCameraSelBase) ? -(selectedIdx + 2) : -1;
  }

  // ---- Camera keyframes ----
  std::vector<CameraKeyframe> cameraKeyframes{};
  bool captureRequested{false}; // set by C key; main.cpp polls, calls InsertCameraKeyframe, resets
  bool clearCaptureRequested{false}; // set by Shift+C; main.cpp polls, calls RemoveCameraKeyframe, resets
  // Insert or overwrite a camera keyframe at the given frame
  void InsertCameraKeyframe(unsigned int frame, const std::vector<PhysicsObject>& physicsObjects, const std::vector<std::unique_ptr<CloudObject>>& clouds);
  // Remove the camera keyframe at (or nearest to) the given frame
  void RemoveCameraKeyframe(unsigned int frame);
  // Per-spawned-camera keyframes: capture/remove the camera's own transform
  void InsertSceneCameraKeyframe(int camIdx, unsigned int frame, const std::vector<PhysicsObject>& physicsObjects, const std::vector<std::unique_ptr<CloudObject>>& clouds);
  void RemoveSceneCameraKeyframe(int camIdx, unsigned int frame);
  // Interpolate keyframed cameras' transforms to the given frame (playback)
  void UpdateSceneCameraKeyframes(unsigned int frame, const std::vector<PhysicsObject>& physicsObjects,
                                  const std::vector<std::unique_ptr<CloudObject>>& clouds);
  // The freecam from its keys, where the things they belong to are now. Called
  // before anything is drawn, and again once the bodies have been stepped.
  void PoseKeyedCamera(std::vector<PhysicsObject>& physicsObjects, std::vector<std::unique_ptr<CloudObject>>& clouds, double frame, bool stepped);
  // Ties a key to the reference frame, or with none to a moving body close by.
  void TieKeyframe(CameraKeyframe& kf, const std::vector<PhysicsObject>& physicsObjects, const std::vector<std::unique_ptr<CloudObject>>& clouds,
                   const dvec3& camOrigin, const dvec3& camLocal, const float viewM[9]) const;
  int  KeyTieIndex(const CameraKeyframe& kf, const std::vector<PhysicsObject>& physicsObjects, const std::vector<std::unique_ptr<CloudObject>>& clouds) const;
  void RenameKeyTies(const std::vector<PhysicsObject>& physicsObjects, const std::vector<std::unique_ptr<CloudObject>>& clouds, int sel, const std::string& name);
  struct KeyOrigin { dvec3 at{0.0, 0.0, 0.0}, off{0.0, 0.0, 0.0}; };
  // The keys as they stand now, positions measured from `org`. sign: -1 for the
  // freecam's keys, which hold a translate, +1 for a scene camera's position.
  std::vector<CameraKeyframe> ResolveKeyframes(const std::vector<CameraKeyframe>& kfs, const std::vector<PhysicsObject>& physicsObjects,
                                               const std::vector<std::unique_ptr<CloudObject>>& clouds, double frame, double sign, KeyOrigin& org) const;
  double GroundShare(const PhysicsObject& o, const dvec3& camFromBody) const;      // how much the camera turns with it, 0..1

  // ONE evaluator for every keyframe lane (freecam, spawned cameras, planets,
  // clouds). There used to be four copies of the bracketing-search-and-lerp, so
  // a change to how playback feels had to be made four times. Returns false
  // when the lane is empty (nothing to apply); outside [first, last] it holds
  // the end key. Cubic Hermite through the keys, tangents Catmull-Rom scaled by
  // each key's `smooth`, so 0 reproduces the old linear playback exactly.
  static bool EvalKeyframes(const std::vector<CameraKeyframe>& kfs,
                            unsigned int frame, KeyframePose& out);
  // Same, at a fractional frame — for drawing the curve, not for playback.
  static bool EvalKeyframesAt(const std::vector<CameraKeyframe>& kfs,
                              double frame, KeyframePose& out);
  // Generic transform-keyframe helpers, shared by cameras and non-simulated
  // objects/clouds. A CameraKeyframe doubles as a transform keyframe: pos +
  // Euler (pitch=x, rotation=y, roll=z); zoom is unused for objects/clouds.
  static void InterpolateKeyframeTransform(const std::vector<CameraKeyframe>& kfs,
                                           unsigned int frame,
                                           dvec3& pos, vec3& rotDeg);
  static void InsertTransformKeyframe(std::vector<CameraKeyframe>& kfs,
                                      unsigned int frame,
                                      const dvec3& pos, const vec3& rotDeg);
  static void RemoveNearestKeyframe(std::vector<CameraKeyframe>& kfs,
                                    unsigned int frame);
  // Timeline keyframe drag state (retime a keyframe by dragging it on its lane)
  int  kfDragLane{-2};    // -2 = none, -1 = freecam, >=0 = spawned camera index
  int  kfDragIndex{-1};   // index into that lane's keyframe vector
  bool kfDragMoved{false};// distinguishes a drag (retime) from a click (jump)
  // The diamond IS the control: drag left/right retimes it, drag up/down sets
  // its smoothness. The gesture locks to whichever axis wins past a dead zone,
  // so a smoothing drag cannot nudge the frame and vice versa. No selection
  // state — nothing to click into or out of.
  int   kfDragAxis{0};          // 0 undecided, 1 horizontal (retime), 2 vertical (smooth)
  float kfDragStartX{0.0f}, kfDragStartY{0.0f};
  float kfDragStartSmooth{0.0f};


  // Editable timeline domain, independent of how much has been simulated.
  // timelineFrames is the ruler length (also the zoom target for scroll);
  // timelinePlayhead is the owned playhead used for scrubbing and keyframe
  // capture, so cameras can be keyframed before any simulation has run.
  unsigned int timelineFrames{300};
  unsigned int timelineStart{0};      // first frame on the ruler
  bool         timelineFit{true};     // the ruler shows the whole timeline (never zoomed inside it)
  unsigned int timelinePlayhead{0};
  // Continuous (sub-frame) playhead for CAMERA/keyframe playback only. The
  // integer timelinePlayhead drives the discrete recorded sim frames; sampling
  // the camera there makes it hop ~framesThisTick frames per render frame, which
  // at extreme zoom is a large visual step ("random offset per frame"). This
  // advances by the exact (un-floored) frame rate so the Hermite camera path is
  // sampled smoothly. Resynced to timelinePlayhead on scrub / click / physics.
  double continuousPlayhead{0.0};
  float  framesPerTickExact{0.0f};   // set in ComputeFrameAdvance (before flooring)
  // True when the playhead moved this frame (scrub or play). Non-simulated
  // objects/clouds and keyframed cameras interpolate only when it moved, so a
  // still playhead leaves them free for manual posing.
  bool playheadMoved{false};

  // ---- Recording keyframes (auto-start/stop) ----
  int recStartFrame{-1};  // -1 = not set
  int recStopFrame{-1};   // -1 = not set
  bool recStartRequested{false};
  bool recStopRequested{false};
  bool recordToggleRequested{false}; // Record button / R key: start (+jump+play) or stop
  bool recSavedRtEnabled{false};     // cinematicViewEnabled before recording (restored on stop)
  bool recFrameActive{false};  // true while a recording frame is being assembled across strips

  // ---- Startup modal state ----
  // Set to false once user has chosen a project
  bool showStartupModal{true};
  // Will be set to "template" or "empty" or "load" by the modal
  enum class StartupChoice { None, Empty, Template, Load };
  StartupChoice startupChoice{StartupChoice::None};
  char startupLoadPath[256] = "";

  // Set after loading a pre-v2 project file; DrawUI shows a warning popup
  // How the universe's generated bodies are ordered in the hierarchy.
  // Distance is the default because the list changes as you fly and the
  // thing you are next to is the thing you want to click.
  char  sceneQuery[64]{0};          // the Scene panel's search box
  bool  sceneSearchFocus{false};    // k was pressed: put the cursor in it
  // A galaxy's notable contents, and every generated body that has been given
  // a name. Set once by main(), which owns the universe records.
  // extraStar >= 0 also lists that star's system, wherever it is in the field.
  std::function<void(int cloudIdx, std::vector<UniListed>&, int extraStar)> uniListGalaxy;
  std::function<void(const UniListed&, int op, const dvec3& origin, const dvec3& offset)> uniEdit;   // op 0 move, 1 delete
  // Every galaxy's notable contents from the seed, for the searches: made a
  // few galaxies a frame while a search is using them, dropped when none is.
  struct UniSeedList { std::vector<UniListed> items; std::vector<std::string> lower; };
  std::unordered_map<int, UniSeedList> uniSeedCache;
  std::unordered_set<uint64_t> uniLoadedKeys;        // what is loaded this frame (UniNoteLoaded)
  int  uniSeedFrame{-1}, uniSeedBudget{0}, uniSeedStamp{0}, uniSeedGen{0};
  const UniSeedList* UniSeedListFor(int cloudIdx);   // null until its turn has come
  void UniNoteLoaded(const std::vector<PhysicsObject>& objects);
  static uint64_t UniBodyId(int rec, int gal, int key) { return ((uint64_t)(uint32_t)rec << 52) ^ ((uint64_t)(uint32_t)gal << 28) ^ (uint64_t)(uint32_t)key; }
  int  uniListStamp{0};          // bumped when a generated body is moved or deleted, so lists are made again
  void GhostLocate(const UniListed& u);
  void GhostBring(UniListed u);
  void GhostDelete(const UniListed& u);
  std::function<void(std::vector<UniListed>&)>               uniListNamed;
  // A generated body chosen while it is not loaded: there is no object to
  // select, so the inspector shows this until it is (then it becomes the selection).
  UniListed ghostSel;
  bool      ghostSelActive{false};
  bool      universeRegenPending{false};
  // A generated body asked for by name while it is not loaded: the pool makes
  // it real wherever you are (uniPinActive), and a Travel waiting on that
  // starts once it is (uniPinTravel).
  UniListed uniPin;
  // The search's pick (Enter in the search): the camera turns to face it, and
  // while it stays in view it is what t / T / Enter / a click travel to,
  // whatever else lies along the line of sight.
  bool      aimPinned{false}, aimActive{false};
  bool      aimIsGhost{false};          // not loaded yet: known by where it is
  UniListed aimGhost;
  int       aimObj{-1}, aimCloud{-1};
  std::string aimName;
  dvec3     aimOrigin{}, aimOffset{};
  double    aimT{0.0}, aimDur{0.0};
  double    aimRestX{0.0}, aimRestY{0.0};      // where it sat in the view, in pixels from the middle, when the turn ended
  bool      aimRestSet{false};
  double    aimLookX{0.0}, aimLookY{0.0};      // how far the mouse has turned the view since then, in radians
  double    aimYaw0{0.0}, aimPitch0{0.0};      // on the ground the view is two angles, and the turn is in them
  double    aimFromRot[9]{1,0,0, 0,1,0, 0,0,1};
  void      StartExploreAim(int obj, int cloud, const std::string& name, const UniListed* ghost);
  void      StepExploreAim(std::vector<PhysicsObject>& physicsObjects, std::vector<std::unique_ptr<CloudObject>>& clouds);
  // Idle drift (exploreDrift.cpp): left alone in exploration with time paused,
  // the camera starts to drift round what is nearest, with the UI put away.
  struct ExploreDrift {
    bool   on{false};
    double idle{0.0};               // seconds with no input
    double t{0.0};                  // seconds since it began
    int    mode{0};                 // 1 = round a body, 2 = round a cloud, 3 = look round in place
    int    obj{-1}, cloud{-1};
    dvec3  axis{0, 1, 0};           // what it turns about (the view's up when it began)
    dvec3  off{0, 0, 0};            // camera from the subject's middle, now
    double dist{0.0}, minDist{0.0}; // the distance it began at, and the least it may come to
    double dir{1.0};                // which way round: turned back by anything in the way
    double rate{0.0};               // radians a second round it, at full speed
    double rot0[9]{};               // the view when it began
    bool   atlasWas{true};          // the UI was on: it comes back after
    bool   hid{false};              // this drift put the UI away (the idle one; a trip's does not)
    bool   tripWas{false};          // a trip was under way last frame
    double cx{-1e9}, cy{-1e9};      // the mouse, to tell it moved
    unsigned scroll{0};
  } drift;
  bool      ExploreInputNow();     // any key, button, wheel or mouse movement this frame
  void      StepExploreDrift(std::vector<PhysicsObject>& physicsObjects, std::vector<std::unique_ptr<CloudObject>>& clouds);
  bool      uniPinActive{false}, uniPinTravel{false};
  int       uniPinWait{0};
  bool      universeSelected{false};   // the Universe row itself: the inspector shows its settings button
  int   sceneCursor{-1};            // the row the search's arrows are on (same ids as selectedIdx)
  bool  sceneCursorScroll{false};
  bool  sceneSearchActive{false};   // it has the keyboard (so Esc clears it, not quits)
  int   uniSortMode{0};     // 0 = nearest, 1 = kind, 2 = name, 3 = size
  int   uniFilterMode{0};   // 0 = everything, then galaxies/holes/stars/planets/nebulae
  bool showLegacyUnitsWarning{false};

  bool InitWindow(const char* wName, int wheight, int wwidth);
  bool BeginFrame();
  void Draw(RenderedObject& ro);
  void DrawCloudDust(RenderedObject& ro);   // phase 2 of the cloud draw: call once per cloud after ALL clouds' Draw
  bool TryFarGalaxy(RenderedObject& ro);   // far galaxy skipped or batched: nothing left to draw
  // One look setting as THIS cloud draws it: its own value if it has been set
  // apart, the project's otherwise (see cloudLook.h). ProjectLookValue is the
  // project's alone.
  float ProjectLookValue(int key) const;
  float DepthRef();
  // Star objects that sit inside a cloud, listed by main each frame. While one
  // is too small to resolve it is drawn by that cloud's own star pass.
  struct HostedStar { dvec3 origin, offset; float radius, temperature; };
  std::unordered_map<const RenderedObject*, std::vector<HostedStar>> hostedStars;
  void BuildHostedStars(RenderedObject& cloud);
  std::function<float()> depthRefFn;
  std::function<void()> farRefFn; unsigned long long farRefFrame{~0ull};      // set by main: the scene's reference distance for the current camera
  double depthRefCam[3]{1e300, 0.0, 0.0};
  float  depthRefValue{0.0f};
  unsigned long long depthRefFrame{~0ull};
  float LookValue(const RenderedObject& ro, int key) const {
    if (lookProjectOnly) return ro.baseLook.has(key) ? ro.baseLook.v[key] : ProjectLookValue(key);
    if (ro.look.has(key)) return ro.look.v[key];
    const float base = ro.baseLook.has(key) ? ro.baseLook.v[key] : ProjectLookValue(key);
    if (ro.seedLookAmount > 0.0f && ro.seedLook.has(key))
      return base + (ro.seedLook.v[key] - base) * ro.seedLookAmount;
    return base;
  }
  bool  lookProjectOnly{false};       // while the far-galaxy batch draws: one look for all of it
  // The dust and star uniforms for one cloud, from its own look. The cloud
  // program is shared, so this runs before EVERY draw of a cloud (light, dust,
  // density) and whoever drew last cannot leak its look into the next.
  void UploadCloudLook(RenderedObject& ro);
  float dustLoopInfluence{1.0f};      // the dust scale the dust loop last left on the cloud program
  // Draw a physics object with mass+temperature+objectType (+optional velocity for Doppler)
  void DrawPhysicsObject(RenderedObject& ro, float mass, float temperature, float objectType,
                         vec3 velocity = {0,0,0}, vec3 color = {0.55f,0.25f,0.15f});
  // Far stand-in for a solid object that has shrunk below the pixel floor.
  // Called from DrawPhysicsObject — the ONE funnel every raster site already
  // goes through (viewport, PiP, both record paths, the compare harness, and
  // PhysicsObject::Update). Do not add a separate loop for it at the call
  // sites: that is how rimOccluders and the cloud dust phase went wrong.
  // Returns true when the dot carries the object on its own (under the fade
  // band), so the caller must NOT draw the mesh as well.
  bool DrawObjectImpostor(const RenderedObject& ro, float temperature,
                          float objectType, vec3 color);
  // Upload star light positions+colours to all planet (non-star) rendered objects
  void UploadStarLights(std::vector<RenderedObject*>& planetShaders,
                        const std::vector<vec3>& positions,
                        const std::vector<vec3>& colors);
  void EndFrame();

  // ── Compute shader raytracer public API ──
  void DispatchRaytracer(int width, int height);
  void BlitRaytracerToScreen();
  GLuint GetRtOutputTex()    const { return rtOutputTex; }
  int  GetRtLiveWidth()      const { return rtLiveWidth; }
  int  GetRtLiveHeight()     const { return rtLiveHeight; }
  int  GetRtMaxBounces()     const { return rtMaxBounces; }
  int  GetRtMaxSteps()       const { return rtMaxSteps; }
  int  GetRtLiveResPreset()  const { return rtLiveResPreset; }
  int  GetRasterLiveWidth()     const { return rasterLiveWidth; }
  int  GetRasterLiveHeight()    const { return rasterLiveHeight; }
  int  GetRasterLiveResPreset() const { return rasterLiveResPreset; }
  // Resolution the raster cinematic image is computed at for a target of (w,h).
  void RasterRenderSize(int w, int h, int& outW, int& outH) const;
  int  GetRecordResPreset()  const { return recordResPreset; }
  int  GetRecordWidth()      const { return recordWidth; }
  int  GetRecordHeight()     const { return recordHeight; }
  int  GetRecordFps()        const { return recordFps; }
  std::string GetRecordPath() const { return std::string(recordPathBuf); }

  void SetRtMaxBounces(int v)  { rtMaxBounces = v; rtDirty = true; }
  void SetRtMaxSteps(int v)    { rtMaxSteps = v;   rtDirty = true; }
  void SetRtLiveRes(int preset, int w, int h) { rtLiveResPreset = preset; rtLiveWidth = w; rtLiveHeight = h; }
  void SetRasterLiveRes(int preset, int w, int h) { rasterLiveResPreset = preset; rasterLiveWidth = w; rasterLiveHeight = h; }
  void SetRecordRes(int preset, int w, int h) { recordResPreset = preset; recordWidth = w; recordHeight = h; }
  void SetRecordFps(int v)     { recordFps = v; }
  void SetRecordPath(const std::string& p) {
    std::strncpy(recordPathBuf, p.c_str(), sizeof(recordPathBuf) - 1);
    recordPathBuf[sizeof(recordPathBuf) - 1] = '\0';
  }

  // ── Recording public API ──
  void StartRecording();
  void StopRecording();
  bool IsRecording() const { return recording; }
  void DispatchAndCaptureRecordingFrame();   // dispatch compute at recording resolution + capture

  // Performant-cinematic capture (rasterized screenshots + video), driven from main loop
  bool rasterSnapRequested{false};           // set by the Snap button in Performant mode
  void BeginRecordRaster(int w, int h);      // save GL state, bind the record FBO, clear
  void EndRecordRaster();                    // restore the saved draw FBO + viewport
  void CaptureRecordRasterVideo(int w, int h); // post + readback → ffmpeg (one video frame)
  void CaptureRecordRasterImage(int w, int h); // post + readback → image file (screenshot)

  // ── Raster lensing, Phase 1: far-field environment cube map baked from a BH ──
  // Six 90° raster renders of ONLY the far field (empty sky + clouds/galaxies),
  // taken from the black hole's position, into a GL_TEXTURE_CUBE_MAP. Phase 2 will
  // bend camera rays and sample this instead of re-testing every star per step.
  // Point the camera at cube face `face` (0..5 = +X,-X,+Y,-Y,+Z,-Z) from bhPos at
  // 90° FOV and begin an offscreen far-field pass into the record FBO. Draw the
  // skybox + clouds between this and LensEndFace; draw NOTHING near-field.
  void   LensBeginFace(int face, const dvec3& bhPos, int faceSize);
  // Copy the rendered face into lensCubeTex, end the pass, and restore the camera.
  void   LensEndFace(int face);

  // Phase 2: bend every camera ray around the black hole and sample lensCubeTex.
  GLuint lensRasterProgram = 0;
  // Core dispatch: bend rays and write into outTex (RGBA16F image). composite=0
  // replaces every pixel with the lensed cube (headless test); composite=1 blends
  // the lensed result over sceneTex only within the [outer,inner] cones about the
  // hole. camRelBH = camera position relative to the hole; bhDir = normalized
  // camera->hole direction (world).
  void   LensDispatch(GLuint outTex, GLuint sceneTex, GLuint sceneDepthTex, int w, int h,
                      const vec3& camRelBH, const vec3& bhDir, float rs,
                      float cosOuter, float cosInner, float bhDist, float nearZ, float farZ,
                      int maxSteps, int composite);
  // Headless test entry: full-replace lensing into recRasterColorTex.
  void   DispatchRasterLens(int w, int h, const vec3& camRelBH, float rs, int maxSteps);

  // ── Live raster lensing (gated) ──────────────────────────────────────────
  // main.cpp sets these each frame: the dominant black hole that is big enough
  // on screen to be worth lensing (else lensBHActive stays false and the frame is
  // byte-identical to lensing off). The far-field cube is baked from the hole and
  // reused (view-independent); rebuilt when the hole moves or is resized.
  // ── Forward lens ──
  // The per-source map (src/shaders/lens_forward.glsl). Replaces the two-pass
  // image remap: no back-field render, no camera cube, no apex vantages, no
  // foreground slabs, no per-pixel compute march. One extra draw per hole for
  // the secondary images, and that is the whole cost.
  bool     lensForward    = true;
  // The haze pass's share of the arc budget. Star cores stretch into the thin
  // bright streaks; the haze is a soft glow whose stretched smears fill the dark
  // gaps between them. 1 = no separate limit.
  float    lensHazeArc    = 1.0f;
  float    lensMaxSprite  = 0.25f;   // largest lensed sprite as a fraction of viewport height.
                                     // Measured on bh_ref: 0.35 -> 423 ms/frame, 0.15 -> 244.
                                     // Lower truncates the longest arcs and buys a lot of speed.
  float    lensMaxStretch = 1.0f;    // how many times its own size a sprite may be stretched into
                                     // an arc; spent by shrinking the source, never the footprint
  unsigned lensLutTex     = 0;       // RG32F deflection table (built once, from the geodesic)
  void     EnsureLensLut();

  bool   lensingEnabled = true;      // master toggle
                                     // is the RT-like pair (the remap evacuated the plane and dug gaps at the feet)
  // Every resolvable hole this frame (dominant first), filled by main.cpp. All of
  // them bend the light together; the shared geodesic integrates in units of the
  // dominant hole's Rs so multiple holes at any scale never overflow float.
  static constexpr int kLensMaxHoles = 4;
  struct LensHoleWorld { dvec3 world; float rs; };
  std::vector<LensHoleWorld> lensHoles;
  // Dominant volumetric-dust cloud this frame (main.cpp's computeLensFraming
  // picks it; nulled every frame): its splat volume is sampled by the lens
  // march so front dust occludes/reddens the ring along the bent path.
  // Finite-source distance for the lens's primary sample (AU): hole distance +
  // the largest cloud's diameter — where the lensed band actually lives.
  // 0 = no cloud found; the dispatch falls back to 2.5x the hole distance.
  // Largest cloud this frame — its PLANE is the lens's disc-crossing source
  // (see uHasDiscPlane in lensRaster.glsl). Nulled every frame with lensDustVolRO.
  // Per-dispatch uniform arrays (ApplyLiveLens fills from lensHoles; LensDispatch uploads).
  int    lensUHoleCount = 0;
  vec3   lensUHolePos[kLensMaxHoles];
  float  lensUHoleRs[kLensMaxHoles];
  vec3   lensUHoleDir[kLensMaxHoles];
  float  lensUHoleCosInner[kLensMaxHoles];
  float  lensUHoleCosOuter[kLensMaxHoles];
  dvec3  lensBuiltForBH { 1e300, 0, 0 };  // hole position the cube was built for
  float  lensBuiltRs    = -1.0f;     // hole Rs the cube was built for (rebuild when resized)
  GLuint cineLensTex = 0; int cineLensW = 0, cineLensH = 0;
  void   EnsureCineLensTex(int w, int h);
  // Run the live lens over cineColorTex → cineLensTex; returns the texture the
  // post chain should tonemap (cineLensTex when it ran, else cineColorTex).
  // Copy a texture into the cine HDR buffer (used to write the lensed back-field
  // back before the front-particle pass draws on top). Upscales if smaller.
  void   BlitToCine(GLuint srcTex, bool blendByAlpha = false);
  // Lens the back field now in the cine buffer and write it back; returns true if
  // it ran (then the caller draws the FRONT-of-hole particles on top).
  bool   LensBackFieldAndPrepareFront();

  // ── Wide-FOV back-field source ───────────────────────────────────────────
  // A strongly bent ray's escape direction usually points OUTSIDE the camera
  // frustum, so sampling only the main frame starves the lens: arcs cut off
  // mid-air and the photon rim dims wherever its light source is off-screen.
  // This is the same back-field pass rendered once more at ~3x the frustum
  // (same camera, same cloud pipeline); the lens shader falls back to it when
  // a bent direction leaves the main frame. Filled per lens site, consumed by
  // the next dispatch (lensWideValid), so a record-camera pass can never feed
  // a viewport dispatch.
  GLuint lensWideFBO = 0, lensWideColorTex = 0, lensWideDepthTex = 0;
  int    lensWideW = 0, lensWideH = 0;
  float  lensWideFovY = 0.0f;        // degrees, the widened vertical FOV
  bool   lensWideValid = false;
  GLint  lensWideSavedFBO = 0;
  int    lensWideSavedVp[4] = {0,0,0,0};
  float  lensWideSavedZoom = 45.0f, lensWideSavedPixelScale = 1.0f;
  std::vector<RenderedObject*> lensWideSavedRimClouds;
  std::vector<RimOccluder>     lensWideSavedRimOccluders;
  void   EnsureLensWideFBO(int w, int h);
  bool   LensBeginWide();            // widen zoom, bind + clear the wide target
  void   LensEndWide();              // restore zoom/FBO/viewport, mark the buffer fresh

  // ── Full-sphere back-field source (camera cube) ──────────────────────────
  // A winding ray's escape directions sweep the WHOLE sphere — the band is a
  // great circle across the sky, crossed twice per turn, and much of that light
  // is behind the camera where no planar buffer reaches. This is a small cube
  // of the back field baked AT the camera, the last rung of the sample ladder
  // (main frame → wide buffer → cube). It feeds the sweep average and the deep
  // windings, which compress everything to sub-pixel — so low res is enough.
  GLuint lensFaceFBO = 0, lensFaceColorTex = 0, lensFaceDepthTex = 0;
  int    lensFaceSize = 0;                       // the PADDED render target size
  int    lensFacePad  = 0;                       // border band rendered beyond 90 deg (sprite-clip guard)
  static constexpr float kLensFaceMargin = 1.3f; // tan(half-fov) of the over-wide face frustum
  bool   lensCamCubeValid = false;
  float  lensFaceSavedCam[9] = {1,0,0,0,1,0,0,0,1};
  float  lensFaceSavedZoom = 45.0f, lensFaceSavedPixelScale = 1.0f;
  GLint  lensFaceSavedFBO = 0;
  int    lensFaceSavedVp[4] = {0,0,0,0};
  std::vector<RenderedObject*> lensFaceSavedRimClouds;
  std::vector<RimOccluder>     lensFaceSavedRimOccluders;
  void   EnsureLensFaceFBO(int faceSize);
  bool   LensBeginFaceCam(int face, int faceSize);   // rotate to face, keep position
  void   LensEndFaceCam(int face);                   // copy into lensCubeTex, restore
  // ── Apex cubes: the far field as the BENT rays see it ─────────────────────
  // A ray that goes over the hole and lands on the far side of the disc meets
  // its surface from ABOVE the hole, not from the camera. The camera's image
  // of an edge-on disc is a saturated band with no surface in it, so remapping
  // it paints the ring one colour. These two cubes render the back field from
  // a vantage a few Rs above/below the hole on the plane's normal; the disc-
  // crossing sample reads the cube of the side the ray came from. The lensed
  // material then looks the same whatever the camera's direction.
  GLuint lensApexTex[2] = {0, 0}; int lensApexSize = 0;
  bool   lensApexValid = false;
  bool   lensFaceApexPass = false;               // LensEndFaceCam: do not copy into the camera cube
  double lensApexSavedTrans[3] = {0, 0, 0};
  void   EnsureLensApexCubes(int faceSize);
  bool   LensBeginFaceAt(int face, int faceSize, const dvec3& pos);   // rotate to face, camera AT pos
  void   LensEndFaceAt(int face, int which);                          // copy into lensApexTex[which], restore

  // Whole foreground image-remapped by the analytic thin lens (a SMOOTH theta_E^2/r
  // map, weaker than the background). Because it is an image remap, sources STRETCH
  // into arcs near the ring instead of just being displaced. Stars are additive light
  // and dust is multiplicative extinction, so they need two buffers: fgLight (stars
  // already darkened by the dust in front of them) and fgExt (dust extinction for the
  // background). Composite: cine = cine * remap(fgExt) + remap(fgLight).
  int    fgDustLocTex = -1, fgDustLocHole = -1, fgDustLocRE = -1, fgDustLocAspect = -1, fgDustLocAtten = -1;
  void   FgBindLight();          // bind fgLight (cleared black) for the additive star + dust draw
  void   FgBindExt();            // bind fgExt (cleared white) for the multiplicative dust draw

  // A/B compare harness (--compare): capture the RT view at WxH to an image file.
  void CaptureRTImageTo(int w, int h, const char* path) {
    recordWidth = w; recordHeight = h;
    std::strncpy(imagePathBuf, path, sizeof(imagePathBuf) - 1);
    imagePathBuf[sizeof(imagePathBuf) - 1] = '\0';
    CaptureImage();
  }
  void SetImagePath(const char* path) {
    std::strncpy(imagePathBuf, path, sizeof(imagePathBuf) - 1);
    imagePathBuf[sizeof(imagePathBuf) - 1] = '\0';
  }
  float cineSSAA{1.0f};                      // supersample factor for the Performant view (1 = off) — anti-flicker

  // Public spawn/grid forms (accessed from main.cpp)
  SpawnFormState spawnForm{};
  GridFormState  gridForm{};
  UniverseFormState universeForm{};
  int  universeGalaxyCount{2000};
  int  universeStarsPerGalaxy{15000};
  std::function<void(const UniverseFormState&)> universeCreate{};
  std::function<void(const UniverseFormState&)> universeRegenerate{};   // delete what exists, then create
  std::function<void(UniverseFormState&)>       universeLoadForm{};     // the form as the existing universe was made

  // Camera context distance: selected object, or nearest object surface when
  // nothing is selected (-1 = empty scene). Updated each frame in DrawUI;
  // drives distance-adaptive camera speed and the adaptive grid scale.
  float focusDistance{-1.0f};

  // ---- App settings (persisted in settings.json, independent of projects) ----
  bool showUniversePanel{false};   // floating universe generator
  bool showSettingsPanel{false};
  bool themeLight{false};              // active theme has light surfaces
  bool themeModern{false};             // Mercury or Luna: rounded, airy, Inter
  char appTheme[64] = "Mercury smooth (Gray)";
  // Exploration's render height (Settings -> Display). The view is drawn at
  // this height or the window's, whichever is SMALLER, so a small window never
  // renders more than it shows. 0 = always the window's own size. Creative
  // ignores it: Rendering -> Raster Resolution does exactly what it is told.
  int  exploreResolutionH = 720;
  // The editor's floating panels (LayoutFloatingPanels). The first ones have a
  // place of their own; past kPanCount are those made by pulling a tab out.
  enum PanelId { kPanControls, kPanScene, kPanCinematic, kPanRight, kPanBottom, kPanViewport, kPanCount, kPanMax = kPanCount + 9 };
  struct FloatPanel {
    bool  cx = false, cy = false;                      // placed by hand along x / y: u then holds its edges, as shares of the window
    float u[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    float wantW = 0.0f, wantH = 0.0f;                  // what its content needs, 0 = not known yet
    float x = 0.0f, y = 0.0f, sw = 0.0f, sh = 0.0f;    // where it is
    unsigned int node = 0;                             // its dock node
    const char*  tab = nullptr;                        // the open tab
    bool  live = false, drag = false;                  // on screen; in the mouse's hand
    bool  min = false;                                 // minimised: a name tag at a border, kept as gaps from a corner
    float fold = 0.0f;                                 // 0 open .. 1 a tag; the panel itself shows only at 0
    int   foldHold = 0;
    bool  tagRight = false, tagBottom = false, tagDrag = false;
    float tagX = 0.0f, tagY = 0.0f, tagDX = 0.0f, tagDY = 0.0f;
  };
  FloatPanel  floatPanels[kPanMax];
  int         tabPanel[9] = { 1, 2, 3, 3, 3, 3, 4, 4, 4 };   // the panel each of kTabs is in
  bool        panelsDirty = false, panelTabsRestore = false;
  int         floatFrame = -2, panelSettle = 0;
  float       floatFade = 1.0f, panelsOut = 0.0f;            // coming in 0 .. 1; going out 1 .. 0
  void   PanelTabClass() const;
  bool   PanelOfTabFolded(const char* tab) const;
  ImVec2 SlideOffset(const FloatPanel& f) const;
  void   KeepPanelShares(FloatPanel& f, int axis);
  ImVec2 SnapPanel(int i) const;
  void   MovePanelLine(int i, int axis, bool startEdge, float from, float by);
  void   DrawPanelsLeaving();
  int    StepSceneOpen(bool settling);
  float  sceneOpenT = 1.0f, sceneBoxH = 0.0f;                // the Scene list: 0 only its search box .. 1 open; the box's height
  double sceneOpenSeen = -1.0;                               // when there was last a reason for it to be open
  bool   scenePopup = false, sceneWasShut = true, sceneShutNow = false;
  float  sceneNeedH = 0.0f, sceneFullH = 0.0f, sceneFitH = 0.0f, sceneFitTo = 0.0f;    // the open list: what its rows need, the most it gets, what it has
  float  sceneRowPitch = 0.0f, sceneAround = 0.0f;                  // a row with its gap; everything in the panel but the rows
  void   DrawHideButton();
  bool PanelsFloat() const;
  void LayoutFloatingPanels(unsigned int oldDockspace);
  void RestorePanelTabs();
  bool BeginPanel(int id, const char* name, int flags);
  void EndPanel(int id);
  void MinimiseButton(int id);
  void MinimisePanel(int id);
  void SnapTag(FloatPanel& f, float x, float y, float w, float h, float tw, float th);
  void DrawFoldedPanels();
  const char* PanelTitle(int id) const;
  ImVec2 FoldTagSize(int id) const;
  void NotePanelHeight(int id, struct ImGuiWindow* parent);
  void ApplyTheme(const char* name);   // set ImGui style by theme name
  // Semantic button colours (orange Play, red Rec, …) are tuned for dark
  // themes; on light themes this brightens them so they stay visible.
  ImVec4 SemBtn(const ImVec4& c) const;
  void LoadAppSettings();              // read settings.json
  void SaveAppSettings();              // write settings.json
  void DrawSettingsPanel();

  // ---- Current project identity (accessed from main.cpp) ----
  char projectNameBuf[128]  = "Untitled";
  char projectImageBuf[256] = "";   // thumbnail image path ("" = none)
  char projectFileBuf[256]  = "";   // file the project was loaded from / saves to
  char projectSaveAsBuf[256] = "";

  // ---- Project browser (projects/ directory) ----
  struct ProjectInfo {
    std::string file;   // e.g. "projects/milky_way.json"
    std::string name;   // display name (from JSON or prettified filename)
    std::string image;  // thumbnail path ("" = none)
  };
  std::vector<ProjectInfo> projectList;
  bool projectsScanned{false};
  void RescanProjects();

  // ---- RT photographic post-process (bloom + ACES tonemap) ----
  float  rtExposure{0.24f};      // photographic exposure multiplier
  float  bloomStrength{0.825f};   // how much bloom is added back
  float  bloomThreshold{0.0f};  // brightness above which pixels bloom

  // ---- Diffraction spikes (synthetic PSF) ----
  float  spikeStrength{1.38f};   // spike intensity (0 = off)
  int    spikeCount{6};         // number of spikes (6 = JWST, 4 = Hubble)
  float  spikeAngle{0.0f};      // base rotation (radians)
  float  spikeLength{0.4205f};     // reach, fraction of the smaller bloom dimension
  float  spikeDecay{0.3f};      // falloff along the spike (higher = shorter)
  float  spikeSecondary{0.4f}; // faint secondary spike pair (0 = off)
  float  spikeChroma{0.3f};     // chromatic tint toward the spike tips (0 = white)

  // ---- Spheremap background (rasterized + raytraced views) ----
  // Empty sky — ONE value for the rasterizer's scene clear and the raytracer's
  // escaped-ray colour, so the two views agree on what "nothing" looks like.
  vec3   backgroundColor{0.005f, 0.005f, 0.030f};
  float  backgroundLevel{1.2f};
  // Clear the bound scene target to the background. Every target the SCENE is
  // drawn into goes through here; post-process ping-pong buffers (bloom, spike,
  // dust density) must stay black and are cleared directly.
  // starFieldSky: dim the sky by the star field stops (cinematic raster passes).
  void   ClearSceneTarget(bool starFieldSky = false);
  const char* MainSlotLabel() const;   // what the fullscreen slot is showing
  void DrawStepLandmarks(float x0, float y0, float x1, float y1, bool sliderHovered);   // hover ruler under the Step slider
  vec3   backgroundRGB() const {
    return {backgroundColor.x * backgroundLevel,
            backgroundColor.y * backgroundLevel,
            backgroundColor.z * backgroundLevel};
  }
  bool   spheremapEnabled{false};
  float  spheremapExposure{5.0f};
  char   spheremapPathBuf[256] = "assets/default_spheremap.hdr";
  GLuint skyboxTexID{0};  // set from main.cpp; sampled by RT compute shaders
  void DrawSkybox(RenderedObject& ro);

  // Draw a planet's atmosphere shell (rasterized view only, no-op otherwise)
  void DrawAtmosphere(PhysicsObject& obj);
  void DrawRings(PhysicsObject& obj);
  // Nebulae: a reduced-resolution pass after the clouds. Begin blits the scene
  // depth down so occlusion holds, DrawNebula marches each volume into it, End
  // composites it back with the premultiplied blend. Skips itself when nothing
  // was drawn.
  void BeginNebulaPass();
  void DrawNebula(PhysicsObject& obj, const std::vector<CloudParticle>* sourceParticles = nullptr,
                  const vec3* sourceRotDeg = nullptr);
  void EndNebulaPass();

  // ---- Planet texture array for the RT compute shaders ----
  // Packs each textured planet's equirect map into one GL_TEXTURE_2D_ARRAY
  // layer and assigns renderedObject.rtTexLayer. Rebuilds when the set of
  // texture paths changes. Call once per frame before any RT dispatch.
  void UpdateRtPlanetTextures(std::vector<PhysicsObject>& physicsObjects);
  // Bake (or drop) procedural surfaces whose recipe changed. One bake a frame.
  void UpdateProceduralSurfaces(std::vector<PhysicsObject>& physicsObjects);
  uint64_t previewSurfaceHash{0};       // recipe currently baked onto the inspector preview

  // Draw ALL UI for one frame — call after all scene rendering
  void DrawUI(std::vector<PhysicsObject>& physicsObjects, std::vector<std::unique_ptr<CloudObject>>& clouds, const SceneCallbacks& cb);
  // Near/far planes + focus distance + deep-zoom forward target. Call once per
  // frame BEFORE objects draw so the clip planes never lag the camera.
  // only + far: look at these clouds alone, and take the rest from the list.
  void UpdateSceneScale(std::vector<PhysicsObject>& physicsObjects, std::vector<std::unique_ptr<CloudObject>>& clouds,
                        const std::vector<int>* only = nullptr, const std::vector<FarBody>* far = nullptr);

  // Draw startup modal — returns true while modal is still open
  bool DrawStartupModal();

  // Set to true to open the procedural cloud generator window
  bool showProceduralGen{false};

  bool UpdateInputs();

  // Ghost drag: call each frame while active; returns true when placement confirmed
  bool UpdateGhostDrag(SpawnFormState& form);

  // Public camera helpers
  void resetCamera();
  void movePublic(float dx, float dy, float dz);

  // Expose window handle for ImGui backend
  GLFWwindow* GetWindow() const { return window; }

  // Expose framebuffer dimensions
  int GetFbWidth()  const { return fbWidth; }
  int GetFbHeight() const { return fbHeight; }

  ~Renderer();
};
