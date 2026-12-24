#include <algorithm>
#include <cstdlib>
#include <cmath>
#include <cstring>
#include <vector>
#include <unordered_map>
#include <filesystem>
#include <optional>
#include <glad/gl.h>
#include <GLFW/glfw3.h>
#include <iostream>
#include <fstream>
#include <memory>
#include <string>
#include <chrono>
#include <random>

#include "history.h"
#include "mathStructs.h"
#include "renderedObject.h"
#include "physicsObject.h"
#include "renderer.h"
#include "collision.h"
#include "ringDyn.h"
#include "dynamics.h"
#include "units.h"
#include "planeObject.h"
#include "lineObject.h"
#include "cloudObject.h"
#include "galaxyCatalog.h"
#include "universeGen.h"
#include "gridObject.h"
#include "projectSerializer.h"
#include "proceduralGen.h"
#include "audio.h"

// ─── Helper: build scene from ProjectData ────────────────────────────────────

static std::unique_ptr<CloudObject> buildCloudFromData(const CloudData& cd,
                                                       const std::string& baseDir = {}) {
  std::unique_ptr<CloudObject> cloud;
  vec3 cpos = static_cast<vec3>(cd.position);
  if (!cd.dataFile.empty()) {
    // Exact particles from the binary sidecar: a procedural cloud used to
    // reload as a RANDOM blob because only its count survived the save.
    std::vector<CloudParticle> parts;
    std::string p = baseDir.empty() ? cd.dataFile : baseDir + "/" + cd.dataFile;
    if (ProjectSerializer::LoadCloudParticles(p, parts))
      cloud = std::make_unique<CloudObject>(cpos, std::move(parts));
  }
  if (!cloud && !cd.formationFile.empty()) {
    // .starfield catalogues live in their own directory
    bool sf = cd.formationFile.size() > 10 &&
              cd.formationFile.compare(cd.formationFile.size() - 10, 10, ".starfield") == 0;
    std::string formPath = (sf ? "templates/starfields/" : "templates/formations/") + cd.formationFile;
    cloud = std::make_unique<CloudObject>(cpos, formPath);
  }
  if (!cloud) {
    cloud = std::make_unique<CloudObject>(
      cpos, cd.count, randomDistribution,
      vec3{cd.sizeX, cd.sizeY, cd.sizeZ});
  }
  cloud->formationFile      = cd.formationFile;   // keep bare filename, not full path
  if (cd.softRef > 0)    cloud->renderedObject.softRef    = cd.softRef;      // else what its formation file says
  if (cd.lightCount > 0) cloud->renderedObject.lightCount = cd.lightCount;
  cloud->computeMethod      = static_cast<CloudComputeMethod>(cd.computeMethod);
  cloud->barnesHutTheta     = cd.theta;
  cloud->useDarkMatterHalo  = cd.useDarkMatterHalo;
  cloud->temperature        = cd.temperature;
  cloud->renderMode         = cd.renderMode;
  cloud->nebulaScatterScale = cd.nebulaScatterScale;
  cloud->particleSizeSpread = cd.particleSizeSpread;
  cloud->renderedObject.look = cd.look;
  cloud->scale              = cd.scale;
  if (cd.haloSet) {
    cloud->renderedObject.haloVFlat = cd.haloVFlat;
    cloud->renderedObject.haloRCore = cd.haloRCore;
    cloud->haloResolved = true;
  }
  cloud->rotationDeg        = cd.rotation;
  cloud->simulatePhysics    = cd.simulatePhysics;
  cloud->keyframes          = cd.keyframes;
  // The ctor only got a float position; restore the full double from the file.
  cloud->position           = cd.position;
  cloud->renderedObject.coordinates = cd.position;
  cloud->name               = cd.name;
  cloud->description        = cd.description;
  cloud->universeMember     = cd.universeMember;
  if (cd.scale != 1.0f)
    cloud->applyVirialScale(cd.scale);
  return cloud;
}

// Nebulae draw far-to-near: the volume pass writes depth (one march per pixel),
// so a nearer volume must come after the one behind it to composite over it.
static std::vector<int> NebulaDrawOrder(const std::vector<PhysicsObject>& objs, const Renderer& renderer) {
  std::vector<std::pair<double,int>> d;
  for (int i = 0; i < (int)objs.size(); i++) {
    if (objs[i].shaderType != ObjectType::Nebula || objs[i].inertSlot()) continue;
    // One that cannot be on screen is not marched. (One still waiting for its
    // volume is let through, so the wait is not saved up for when it is seen.)
    { const RenderedObject& nro = objs[i].renderedObject;
      if (!nro.nebBakeDirty && nro.nebVolumeTex &&
          renderer.BodyOutOfView(nro, (double)nro.sphereRadius(), 0.5f)) continue; }
    const dvec3& p = objs[i].data.position;
    const double x = (p.x - gCamAnchor[0]) + renderer.cameraTranslate[0];
    const double y = (p.y - gCamAnchor[1]) + renderer.cameraTranslate[1];
    const double z = (p.z - gCamAnchor[2]) + renderer.cameraTranslate[2];
    d.push_back({ x*x + y*y + z*z, i });
  }
  std::sort(d.begin(), d.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
  std::vector<int> out; out.reserve(d.size());
  for (auto& e : d) out.push_back(e.second);
  return out;
}

// Map a serialized/spawn-form type code to an ObjectType. A non-empty meshPath
// always means FreeModel (also upgrades legacy free objects saved as planets).
static ObjectType typeFromCode(int code, const std::string& meshPath) {
  if (code == 5) return ObjectType::SmallBody;
  if (code == 4) return ObjectType::Nebula;
  if (code == 3 || !meshPath.empty()) return ObjectType::FreeModel;
  if (code == 1) return ObjectType::Star;
  if (code == 2) return ObjectType::BlackHole;
  return ObjectType::Planet;
}

static void buildScene(
  const ProjectData&                        data,
  std::vector<PhysicsObject>&               physicsObjects,
  std::vector<LineObject>&                  lineObjects,
  std::optional<GridObject>&                grid,
  std::vector<std::unique_ptr<CloudObject>>& clouds,
  const std::string&                        baseDir = {})
{
  collision::Cancel();
  collision::ForgetImpacts(physicsObjects);
  rings::Forget();
  physicsObjects.clear();
  lineObjects.clear();
  clouds.clear();

  for (const auto& pod : data.objects) {
    ObjectType st = typeFromCode(pod.shaderType, pod.meshPath);
    physicsObjects.emplace_back(
      pod.velocity, pod.position,
      pod.mass, pod.name, st, pod.temperature);
    if (pod.schwarzschildRadius > 0.0f)
      physicsObjects.back().schwarzschildRadius = pod.schwarzschildRadius;
    physicsObjects.back().localOffset = pod.localOffset;
    physicsObjects.back().description = pod.description;
    physicsObjects.back().starSurface = {pod.starContrast, pod.starScale,
                                         pod.starEvolve, pod.starSpots, pod.starWarp};
    physicsObjects.back().data.color = pod.color;
    physicsObjects.back().rotationDeg = pod.rotation;
    physicsObjects.back().rotationPeriodH = pod.rotationPeriodH;
    physicsObjects.back().spinRad = pod.spinRad;
    physicsObjects.back().simulatePhysics = pod.simulatePhysics;
    physicsObjects.back().simulateCollision = pod.simulateCollision;
    physicsObjects.back().innerHeat = pod.innerHeat;
    physicsObjects.back().airDensity = pod.airDensity;
    physicsObjects.back().keyframes       = pod.keyframes;
    if (st == ObjectType::Nebula) {
      auto& po = physicsObjects.back();
      po.nebula.seed = pod.nebulaSeed; po.nebula.palette = pod.nebulaPalette;
      po.nebula.emission = pod.nebulaEmission; po.nebula.excitation = pod.nebulaExcitation;
      po.nebula.dust = pod.nebulaDust; po.nebula.detail = pod.nebulaDetail;
      po.nebula.density = pod.nebulaDensity; po.nebula.lights = pod.nebulaLights; po.nebula.steps = pod.nebulaSteps;
      for (int k = 0; k < 3; k++) po.nebula.extent[k] = pod.nebulaExtent[k];
      po.nebula.volumeRes = pod.nebulaVolumeRes; po.nebula.sourceCloud = pod.nebulaSourceCloud;
      po.SyncNebulaToRender();
    }
    if (!pod.texturePath.empty()) {
      physicsObjects.back().texturePath = pod.texturePath;
      physicsObjects.back().renderedObject.loadTexture(pod.texturePath, pod.meshPath.empty());   // a planet's map is mirrored, a model's is not
    }
    if (!pod.normalMapPath.empty()) {
      physicsObjects.back().normalMapPath = pod.normalMapPath;
      physicsObjects.back().renderedObject.loadNormalMap(pod.normalMapPath, pod.meshPath.empty());
    }
    if (!pod.nightMapPath.empty()) {
      physicsObjects.back().nightMapPath = pod.nightMapPath;
      physicsObjects.back().renderedObject.loadNightMap(pod.nightMapPath, pod.meshPath.empty());
    }
    physicsObjects.back().normalMapStrength = pod.normalMapStrength;
    physicsObjects.back().nightMapStrength = pod.nightMapStrength;
    auto& po = physicsObjects.back();
    po.surface = pod.surface;                       // baked by UpdateProceduralSurfaces
    if (st == ObjectType::SmallBody) po.surface.enabled = true;
    if (pod.visualRadius > 0.0f) {
      po.visualRadius = pod.visualRadius;
      po.renderedObject.GenerateMeshSphere(pod.visualRadius, 32, 32);
    }
    if (!pod.meshPath.empty()) {
      po.meshPath = pod.meshPath;
      float r = pod.visualRadius > 0.0f ? pod.visualRadius : 0.01f;
      po.visualRadius = r;
      if (!po.renderedObject.LoadMeshFromOBJ(pod.meshPath, r)) {
        po.meshPath.clear();  // parse failed → keep the sphere fallback
        po.renderedObject.GenerateMeshSphere(r, 32, 32);
      }
    }
    po.atmosphereEnabled   = pod.atmosphereEnabled;
    po.cloudsEnabled       = pod.cloudsEnabled;
    po.cloudCoverage       = pod.cloudCoverage;
    po.cloudScale          = pod.cloudScale;
    po.cloudBanded         = pod.cloudBanded;
    po.cloudTurbulence     = pod.cloudTurbulence;
    po.cloudSoftness       = pod.cloudSoftness;
    po.cloudAltitude       = pod.cloudAltitude;
    po.cloudWhiteness      = pod.cloudWhiteness;
    po.cloudDrift          = pod.cloudDrift;
    po.cloudPhase          = pod.cloudPhase;
    po.rings               = pod.rings;
    po.atmosphereHeight    = pod.atmosphereHeight;
    po.atmosphereFalloff   = pod.atmosphereFalloff;
    po.atmosphereIntensity = pod.atmosphereIntensity;
    po.atmosphereScatter   = pod.atmosphereColor;
    if (po.atmosphereEnabled) po.EnsureAtmosphere();
  }
  for (auto& obj : physicsObjects)
    lineObjects.emplace_back(static_cast<vec3>(obj.data.position));

  const GridData& g = data.grid;
  grid.emplace(g.cellSize, g.radius, g.showX, g.showY, g.showZ, g.adaptive);

  for (const auto& cd : data.clouds) {
    if (cd.enabled)
      clouds.push_back(buildCloudFromData(cd, baseDir));
  }
}

// The galaxies of a universe: generated from its seed, or real ones read from
// its catalogue. `real` is null for a generated universe.
static void UniverseGalaxies(const UniverseRecord& rec, const UniverseParams& up, std::vector<GalaxyDesc>& out,
                             const std::vector<RealGalaxy>*& real) {
  real = nullptr;
  if (rec.catalog.empty()) { GenerateUniverseGalaxies(up, out); return; }
  real = &LoadGalaxyCatalog(rec.catalog);
  out.clear();
  for (const RealGalaxy& g : *real) out.push_back(g.desc);
}
static std::string UniverseGalaxyName(const GalaxyDesc& g, int gi, const std::vector<RealGalaxy>* real) {
  if (real) return (*real)[(size_t)gi].name;
  const char* kind = (g.type == GalaxyType::Spiral)     ? "Spiral"
                   : (g.type == GalaxyType::Elliptical) ? "Elliptical" : "Irregular";
  return std::string(kind) + " Galaxy " + std::to_string(gi + 1);
}

// ─── Galaxy level of detail ─────────────────────────────────────
// How many stars a universe's galaxy has (GalaxyStarCount: by its size).
// UNIVERSE_EVEN=1 gives every galaxy starsPerGalaxy, as it was, for an A/B.
static int UniGalaxyStars(const GalaxyDesc& g, int starsPerGalaxy) {
  static const bool even = []{ const char* e = std::getenv("UNIVERSE_EVEN"); return e && std::atoi(e) != 0; }();
  return even ? starsPerGalaxy : GalaxyStarCount(g, starsPerGalaxy);
}

// A galaxy HAS galaxyFullStars stars — that is what the user asked for and it
// never changes. What changes is how many are actually built right now: a
// stand-in of one point, then a few stars, then more, up to the full galaxy when
// you are close enough for the difference to show. Regenerating is free because
// a galaxy is a pure function of its seed, so no LOD level needs storing.
//
// The rung is chosen from screen coverage alone. There is deliberately no user
// control over it: how many stars an LOD has is an implementation detail, and

// ─────────────────────────────────────────────────────────────────────────────
// Universe contents: a bounded pool of real objects, recycled in place
// ─────────────────────────────────────────────────────────────────────────────
// A universe DESCRIBES far more than it can hold. The descriptors are free — a
// pure function of each galaxy's seed, recomputed on demand, never stored —
// and what costs anything is being a real PhysicsObject, so a fixed budget of
// them is handed to whatever is most worth having.
//
// The pool is allocated ONCE and recycled IN PLACE; slots are never erased.
// That mirrors how a galaxy promotes (CloudObject swaps its representation and
// the clouds vector never changes size) and it avoids two real problems:
// deleteObject frees no GL handles, so churn would leak; and erasing shifts
// every later index under selectedIdx, hoverIdx and dynParent.
//
// Star systems sit on the galaxy's OWN star field, not at invented spots, so
// the star you fly at is the star you arrive at. A body's identity is its
// `key`, which is derived from the star's index and survives the LOD ladder,
// so an edit can be remembered against it.

// One edited body. Generated content regenerates from the seed every session,
// so an edit only survives if it is recorded against the body's stable key —
// exactly how an edited galaxy is remembered (UniverseOverride).
// The struct is in projectSerializer.h.
static std::vector<UniBodyEdit>* gUniEdits = nullptr;   // owned by main()

static int UniKindOf(GalaxyContent::Kind k) {
  return k == GalaxyContent::Kind::BlackHole ? 1 : k == GalaxyContent::Kind::Star ? 2 : k == GalaxyContent::Kind::Planet ? 3 : 4;
}
// The name a generated body has until someone gives it another.
// It carries its galaxy's number, so a full name is one body in the whole
// universe: "Planet 812-7421c" is galaxy 812, star 7421, third orbit.
static std::string UniBodyName(const GalaxyContent& gc, int gal) {
  char nm[128];
  const int g = gal + 1;
  if (gc.kind == GalaxyContent::Kind::BlackHole) {
    if (gc.starIndex >= 0) snprintf(nm, sizeof(nm), "Black Hole %d-%d%s", g, gc.starIndex, gc.companion ? "B" : "");
    else                   snprintf(nm, sizeof(nm), "Black Hole %d", g);
  } else if (gc.kind == GalaxyContent::Kind::Star) {
    snprintf(nm, sizeof(nm), "Star %d-%d%s", g, gc.starIndex, gc.companion ? "B" : "");
  } else if (gc.kind == GalaxyContent::Kind::Planet) {
    if (gc.moonOf >= 0)
      snprintf(nm, sizeof(nm), "Moon %d-%d%c-%d", g, gc.starIndex, (char)('b' + std::min(gc.moonOf, 23)), gc.orbitIndex + 1);
    else if (gc.slot >= 0)
      snprintf(nm, sizeof(nm), "%s %d-%d-%d", gc.irregular ? "Asteroid" : "Dwarf Planet", g, gc.starIndex, gc.orbitIndex + 1);
    else
      snprintf(nm, sizeof(nm), "Planet %d-%d%c", g, gc.starIndex, (char)('b' + std::min(gc.orbitIndex, 23)));
  } else {
    snprintf(nm, sizeof(nm), "Nebula %d-%d", g, gc.key);
  }
  return nm;
}

static UniBodyEdit* FindUniEdit(int rec, int gal, int key) {
  if (!gUniEdits) return nullptr;
  for (auto& e : *gUniEdits)
    if (e.rec == rec && e.gal == gal && e.key == key) return &e;
  return nullptr;
}

// Point one pool slot at one piece of generated content. Only called when a
// slot's identity actually CHANGES: this regenerates a mesh, and for a nebula
// triggers a volume rebake, so a stable assignment is worth more than a tidy
// one. Everything a previous tenant might have left set is cleared here — a
// slot is reused across kinds.
// What a generated planet, moon or small body gets beyond a bare surface, once
// its universe's Variety is above 0: air, cloud, rings, an irregular shape, and
// at the far end colours nobody would call natural. All from the body's own
// seed, so nothing is stored. The surface recipe is already set.
static void DressGeneratedBody(PhysicsObject& o, const GalaxyContent& gc)
{
  uint32_t st = gc.seed * 2654435761u + 0x7F4A7C15u;
  auto rnd = [&]() { st ^= st << 13; st ^= st >> 17; st ^= st << 5; return (float)(st & 0xFFFFFF) / 16777216.0f; };
  auto rr  = [&](float a, float b) { return a + (b - a) * rnd(); };
  const float v = std::min(gc.variety, 1.0f);
  SurfaceRecipe& s = o.surface;
  const bool gas   = s.bands > 0.5f;
  const bool ocean = s.liquid && s.colLiquid.z > s.colLiquid.x;       // water, not lava

  // Past the half-way mark, colours stop being natural: channels are shuffled
  // and pushed apart, the same for every colour of the body so it still reads
  // as one world.
  const float wild = std::max(0.0f, v - 0.5f) * 2.0f;
  if (rnd() < wild * 0.7f) {
    const int perm = 1 + (int)(rnd() * 4.99f);
    auto mix = [&](vec3& c) {
      vec3 p = c;
      switch (perm) { case 1: p = {c.y, c.z, c.x}; break; case 2: p = {c.z, c.x, c.y}; break;
                      case 3: p = {c.x, c.z, c.y}; break; case 4: p = {c.z, c.y, c.x}; break;
                      default: p = {c.y, c.x, c.z}; break; }
      const float m = (p.x + p.y + p.z) / 3.0f, k = 1.0f + 0.9f * wild;
      c = { std::clamp(m + (p.x - m) * k, 0.0f, 1.0f), std::clamp(m + (p.y - m) * k, 0.0f, 1.0f),
            std::clamp(m + (p.z - m) * k, 0.0f, 1.0f) };
    };
    mix(s.colLow); mix(s.colMid); mix(s.colHigh); mix(s.colLiquid); mix(s.colTint);
  }

  if (gc.irregular) {
    // A lump: the small-body presets' shape and cratering over whatever colours
    // the recipe had.
    s.craters = rr(0.4f, 1.0f); s.craterSize = rr(0.5f, 0.9f); s.craterDepth = rr(0.4f, 0.9f);
    s.liquid = false; s.bands = 0.0f; s.ice = 0.0f;
    s.axes  = { 1.0f, rr(0.45f, 0.95f), rr(0.55f, 0.98f) };
    s.lumps = rr(0.15f, 0.55f); s.lumpScale = rr(1.1f, 1.6f);
    s.ridge = (rnd() < 0.15f) ? rr(0.4f, 1.0f) : 0.0f;
    return;                                                           // no air, cloud or rings on a rock
  }
  const bool moonish = gc.moonOf >= 0 || gc.slot >= 0;
  const bool tiny    = gc.radius < 1.6e-5f;                           // under ~Mercury: holds no air

  // Air.
  float pAir = gas ? 1.0f : ocean ? 0.95f : tiny ? 0.04f : 0.45f;
  if (moonish) pAir *= 0.35f;
  if (rnd() < pAir) {
    o.atmosphereEnabled   = true;
    o.atmosphereHeight    = gas ? rr(0.03f, 0.06f) : rr(0.03f, 0.09f);
    o.atmosphereFalloff   = rr(3.0f, 5.0f);
    o.atmosphereIntensity = gas ? rr(0.5f, 1.0f) : rr(0.8f, 1.6f);
    vec3 sc = ocean ? vec3{0.175f, 0.41f, 1.0f}
            : gas   ? vec3{ 0.3f + 0.7f * s.colMid.x, 0.3f + 0.7f * s.colMid.y, 0.3f + 0.7f * s.colMid.z }
                    : vec3{ rr(0.5f, 1.0f), rr(0.35f, 0.7f), rr(0.2f, 0.6f) };   // dusty
    if (rnd() < wild) sc = { rr(0.1f, 1.0f), rr(0.1f, 1.0f), rr(0.1f, 1.0f) };
    o.atmosphereScatter = sc;
  }
  // Cloud. Water worlds get weather; a share of the others a full shroud.
  if (!gas && o.atmosphereEnabled) {
    const float roll = rnd();
    if (ocean || roll < 0.25f) {
      o.cloudsEnabled   = true;
      const bool shroud = !ocean && roll < 0.10f;                     // Venus
      o.cloudCoverage   = shroud ? rr(0.85f, 1.0f) : rr(0.30f, 0.60f);
      o.cloudScale      = rr(3.0f, 7.0f);
      o.cloudBanded     = shroud ? rr(0.1f, 0.4f) : rr(0.0f, 0.06f);
      o.cloudTurbulence = rr(0.6f, 1.6f);
      o.cloudSoftness   = rr(0.16f, 0.26f);
      o.cloudAltitude   = 0.035f;
      o.cloudWhiteness  = shroud ? rr(0.3f, 0.8f) : 1.0f;
      o.cloudDrift      = 0.01f;
    }
  }
  // Rings. Giants often; rocks only once things get silly.
  const float pRing = gas ? 0.18f + 0.40f * v : std::max(0.0f, v - 0.45f) * 0.5f;
  if (!moonish && rnd() < pRing) {
    const int n = 1 + ((rnd() < wild * 0.6f) ? 1 + (int)(rnd() * 1.99f) : 0);
    float inner = rr(1.15f, 1.6f);
    const vec3 plane{ rnd() < wild * 0.5f ? rr(-90.0f, 90.0f) : rr(-35.0f, 35.0f), 0.0f, rr(-25.0f, 25.0f) };
    for (int i = 0; i < n; ++i) {
      PlanetRing rg;
      rg.innerRadius = inner;
      rg.outerRadius = inner + rr(0.25f, 1.1f) + wild * rr(0.0f, 2.5f);
      rg.orientation = (i == 0 || rnd() > wild) ? plane : vec3{ rr(-90.0f, 90.0f), 0.0f, rr(-90.0f, 90.0f) };
      rg.opacity     = rr(0.25f, 1.2f);
      rg.gapCount    = std::floor(rr(1.0f, 7.0f));
      rg.gapWidth    = rr(0.02f, 0.08f);
      rg.zoneContrast = rr(0.5f, 0.95f);
      rg.seed        = std::floor(rr(1.0f, 60.0f));
      const float g0 = rr(0.45f, 0.85f);
      rg.color       = { g0 * rr(0.9f, 1.1f), g0 * rr(0.85f, 1.0f), g0 * rr(0.7f, 1.0f) };
      if (rnd() < wild * 0.7f) rg.color = { rr(0.2f, 1.0f), rr(0.2f, 1.0f), rr(0.2f, 1.0f) };
      rg.colorOuter  = { std::min(rg.color.x * 1.1f, 1.0f), std::min(rg.color.y * 1.1f, 1.0f), std::min(rg.color.z * 1.12f, 1.0f) };
      o.rings.push_back(rg);
      inner = rg.outerRadius + rr(0.1f, 0.6f);
    }
  }
}

static void ConfigureUniverseSlot(PhysicsObject& o, int rec, int gal,
                                  const GalaxyContent& gc, float sizeExag, int nebRes)
{
  o.uniRecord  = rec;
  o.uniGalaxy  = gal;
  o.uniContent = gc.key;
  o.uniActive  = true;
  o.renderedObject.inert = false;
  // A system's bodies are simulated like any others, in the system's own
  // frame; a galaxy's central hole and its nebulae stay where they are.
  o.simulatePhysics = gc.starIndex >= 0 && gc.kind != GalaxyContent::Kind::Nebula;
  o.dynReflexParent = -1;
  o.uniGroup = ((long long)(rec + 1) << 44) | ((long long)gal << 22) | (long long)(gc.starIndex + 1);
  o.playHold = false;
  // The frame: data.position is the ORIGIN and localOffset the exact position
  // inside it. A star and its planets share the origin, so their separations
  // are exact however far away the system is.
  o.data.position   = gc.origin;
  o.localOffset     = gc.offset;
  o.data.velocity   = gc.velocity;
  o.rings.clear();
  o.atmosphereEnabled = false;
  o.cloudsEnabled     = false;
  o.keyframes.clear();
  o.clearRecording();
  o.rotationDeg = vec3{0.0f, 0.0f, 0.0f};
  o.rotationPeriodH = 0.0f;
  o.spinRad = o.cloudPhase = 0.0;
  o.uniPaceYears = gc.paceYears;
  // The slot is being handed to another body: whatever was baked for the last
  // one goes. A planet gets its own recipe below.
  o.renderedObject.clearTexture();
  o.renderedObject.clearNormalMap();
  o.surface = SurfaceRecipe{};
  o.surfaceBakedHash = 0; o.surfaceBakedRes = 0;

  // A remembered edit wins over the recipe.
  if (const UniBodyEdit* e = FindUniEdit(rec, gal, gc.key)) {
    if (e->moved) { o.data.position = e->origin; o.localOffset = e->offset; }
  }

  char nm[128];
  if (gc.kind == GalaxyContent::Kind::BlackHole) {
    if (gc.starIndex >= 0) snprintf(nm, sizeof(nm), "Black Hole %d%s", gc.starIndex, gc.companion ? "B" : "");
    else                   snprintf(nm, sizeof(nm), "Black Hole");
    o.name        = nm;
    o.shaderType  = ObjectType::BlackHole;
    o.data.mass   = gc.mass;
    o.temperature = 0.0f;
    o.schwarzschildRadius = gc.radius;
    o.visualRadius        = gc.radius;
    o.renderedObject.isNebulaVolume = false;
  } else if (gc.kind == GalaxyContent::Kind::Star) {
    snprintf(nm, sizeof(nm), "Star %d%s", gc.starIndex, gc.companion ? "B" : "");
    o.name        = nm;
    o.shaderType  = ObjectType::Star;
    o.data.mass   = gc.mass;
    o.temperature = gc.temperature;
    o.visualRadius = gc.radius;
    o.renderedObject.isNebulaVolume = false;
  } else if (gc.kind == GalaxyContent::Kind::Planet) {
    // It has to READ as a planet: filtering to planets and getting rows that
    // all begin "Star" is simply wrong to look at.
    if (gc.moonOf >= 0)
      snprintf(nm, sizeof(nm), "Moon %d%c-%d", gc.starIndex, (char)('b' + std::min(gc.moonOf, 23)), gc.orbitIndex + 1);
    else if (gc.slot >= 0)
      snprintf(nm, sizeof(nm), "%s %d-%d", gc.irregular ? "Asteroid" : "Dwarf Planet", gc.starIndex, gc.orbitIndex + 1);
    else
      snprintf(nm, sizeof(nm), "Planet %d%c", gc.starIndex, (char)('b' + std::min(gc.orbitIndex, 23)));
    o.name        = nm;
    o.shaderType  = gc.irregular ? ObjectType::SmallBody : ObjectType::Planet;
    o.data.mass   = gc.mass;
    o.temperature = 0.0f;
    o.visualRadius = gc.radius;
    // A generated surface from the planet's own seed, by its size and how far
    // out it orbits. Until it is baked (it waits to be more than a dot) the
    // plain colour stands in, so take that from the recipe too.
    o.surface = SurfaceFromSeed(gc.seed, gc.radius,
                                (float)std::sqrt(gc.offset.x * gc.offset.x + gc.offset.y * gc.offset.y + gc.offset.z * gc.offset.z));
    if (gc.variety > 0.0f) DressGeneratedBody(o, gc);
    o.data.color = o.surface.colMid;
    // Its day and the lean of its axis, from its own seed. A moon, or a world
    // close enough to its star, keeps one face to what it circles. Rings lie
    // in the equator, so a ringed world leans the way its rings do.
    {
      uint32_t h = gc.seed * 2246822519u + 3266489917u;
      auto r01 = [&]() { h ^= h >> 15; h *= 2654435761u; h ^= h >> 13; return (float)(h & 0xFFFFFFu) / 16777216.0f; };
      const bool giant  = gc.radius > 1.5e-4f;
      const bool locked = gc.orbitYears > 0.0 && (gc.moonOf >= 0 || gc.orbitYears < 0.06);
      const float day = giant ? 9.0f + 9.0f * r01() : gc.irregular ? 4.0f + 16.0f * r01() : 10.0f + 30.0f * r01();
      o.rotationPeriodH = locked ? (float)(gc.orbitYears * 8765.82) : day;
      const float lean = locked ? 3.0f * r01() : 45.0f * r01() * r01();
      o.rotationDeg = !o.rings.empty() ? o.rings[0].orientation : vec3{ lean, 360.0f * r01(), 0.0f };
    }
    o.renderedObject.isNebulaVolume = false;
  } else {
    snprintf(nm, sizeof(nm), "Nebula %d", gc.key);
    o.name        = nm;
    o.shaderType  = ObjectType::Nebula;
    o.data.mass   = 1e-9;
    o.visualRadius = gc.radius;
    o.nebula.seed        = gc.seed;
    o.nebula.palette     = (int)(gc.seed & 1u);
    o.nebula.emission    = 0.8f + 0.6f * (float)((gc.seed >> 3) & 255u) / 255.0f;
    o.nebula.density     = 0.7f + 0.6f * (float)((gc.seed >> 11) & 255u) / 255.0f;
    o.nebula.lights      = 1 + (int)((gc.seed >> 19) & 3u);
    o.nebula.sourceCloud = -1;
    o.nebula.volumeRes   = std::clamp(nebRes, 16, 160);
  }
  if (const UniBodyEdit* e = FindUniEdit(rec, gal, gc.key); e && e->size > 0.0f) {
    o.visualRadius = e->size;
    if (o.shaderType == ObjectType::BlackHole) o.schwarzschildRadius = e->size;
  }
  o.uniPlacedRadius = o.visualRadius;
  ApplyShaderForType(o.renderedObject, o.shaderType);
  o.renderedObject.GenerateMeshSphere(o.visualRadius * sizeExag, 32, 32);
  o.renderedObject.coordinates = o.data.position;
  o.renderedObject.localOffset = o.localOffset;
  if (o.shaderType == ObjectType::Nebula) o.SyncNebulaToRender();
  // Remember where it was PUT, so a later difference is the user having moved it.
  o.uniPlacedOrigin = o.data.position;
  o.uniPlacedOffset = o.localOffset;
  // Its name and description: the seed's, unless it has been given others.
  // Same rule as its place, and the last tenant's must not linger.
  o.name = UniBodyName(gc, gal);
  o.description.clear();
  if (const UniBodyEdit* e = FindUniEdit(rec, gal, gc.key); e && e->renamed) { o.name = e->name; o.description = e->description; }
  o.uniPlacedName = o.name;
  o.uniPlacedDesc = o.description;
}

// ── Clusters: the small clouds a galaxy contains ─────────────────────────────
// Made real for the ONE galaxy the camera is in or beside, a cloud each, built
// from the galaxy's seed (GenerateGalaxyClusters). They are ordinary clouds
// with their own look, so everything that draws, lenses, labels or selects a
// cloud already works on them.
//
// Slots are only ever APPENDED or re-used in place, never erased: other code
// holds cloud indices. Once the cap is reached the cluster furthest from the
// camera that belongs to another galaxy is rebuilt as the one that is needed.
// Nothing about them is saved (uniRecord set, uniIndex -1): they come back
// from the seed. One is built per frame, so arriving at a galaxy never stalls.
// These are placed before the clouds are stepped this frame, so what rides a
// galaxy is placed where the galaxy is about to be: the time it steps by now.
// Galaxy-local to world, through the galaxy's own rotation.
static dvec3 UniToWorld(const CloudObject& c, dvec3 l) {
  if (c.rotationDeg.x != 0.0f || c.rotationDeg.y != 0.0f || c.rotationDeg.z != 0.0f) {
    double rot[9]; EulerDegToMat3d(c.rotationDeg, rot);
    l = dvec3{ rot[0]*l.x + rot[1]*l.y + rot[2]*l.z,
               rot[3]*l.x + rot[4]*l.y + rot[5]*l.z,
               rot[6]*l.x + rot[7]*l.y + rot[8]*l.z };
  }
  return dvec3{ c.position.x + l.x, c.position.y + l.y, c.position.z + l.z };
}
// Where star `starIdx` of a galaxy is, in the galaxy's frame. Star i is the
// same star at any count, so a prefix is enough; kept, since the prefix for a
// late star is thousands of stars long.
static bool UniStarPos(const CloudObject& c, int starIdx, vec3& out) {
  if (starIdx < 0 || starIdx >= c.renderedObject.galaxyFullStars) return false;
  static std::unordered_map<uint64_t, vec3> cache;      // in galaxy radii: a galaxy can be resized
  const float R = c.renderedObject.galaxyDesc.radius;
  if (!(R > 0.0f)) return false;
  const uint64_t k = ((uint64_t)c.renderedObject.galaxyDesc.seed << 32) ^ ((uint64_t)(uint32_t)c.uniIndex << 40) ^ (uint64_t)(uint32_t)starIdx;
  if (auto it = cache.find(k); it != cache.end()) { out = vec3{it->second.x * R, it->second.y * R, it->second.z * R}; return true; }
  static std::vector<vec3> pre;
  GenerateGalaxyStars(c.renderedObject.galaxyDesc, starIdx + 1, pre, nullptr);
  if (starIdx >= (int)pre.size()) return false;
  if (cache.size() > 8192) cache.clear();
  out = pre[(size_t)starIdx];
  cache[k] = vec3{out.x / R, out.y / R, out.z / R};
  return true;
}
// The whole system of one star, from the seed, in world coordinates.
static bool UniSystemOf(const CloudObject& c, const UniverseRecord& rec, int starIdx, std::vector<GalaxyContent>& out) {
  out.clear();
  vec3 sp;
  if (rec.planetsPerSystem < 0 || !UniStarPos(c, starIdx, sp)) return false;
  GenerateStarSystem(c.renderedObject.galaxyDesc, starIdx, dvec3{(double)sp.x, (double)sp.y, (double)sp.z},
                     rec.planetsPerSystem, out, rec.variety);
  SetSystemMotion(out, 0);
  for (auto& gc : out) gc.origin = UniToWorld(c, gc.origin);
  return !out.empty();
}
// Any one body of a galaxy from its key alone, loaded or not.
static bool UniContentFor(const CloudObject& c, const UniverseRecord& rec, int key, GalaxyContent& out) {
  static std::vector<GalaxyContent> buf;
  if (key < kUniRecipeKeys) {
    UniverseParams up;
    up.centralBlackHoles = rec.centralBlackHoles;
    up.nebulaePerGalaxy  = rec.nebulaePerGalaxy;
    up.planetsPerSystem  = rec.planetsPerSystem;
    up.variety           = rec.variety;
    GenerateGalaxyContents(c.renderedObject.galaxyDesc, up, buf);
    for (auto& gc : buf) if (gc.key == key) {
      out = gc;
      out.origin = UniToWorld(c, GalaxyOrbitAt(c.renderedObject.galaxyDesc, gc.origin, c.playedYears()));
      return true;
    }
    return false;
  }
  if (!UniSystemOf(c, rec, (key - kUniRecipeKeys) / kUniOrbitsPerStar, buf)) return false;
  for (const auto& gc : buf) if (gc.key == key) { out = gc; return true; }
  return false;
}

static double GalaxyLeadYears(const Renderer& r, const CloudObject& g) {
  if (r.paused || !r.playingForward || !g.simulatePhysics || r.CloudHeld(&g) || g.dynRigid || g.dynStill) return 0.0;
  return (double)r.framesThisTick * units::kDtYears * (double)r.simSpeed;
}

// ── Sleeping galaxies ───────────────────────────────────────────────────────
// A far galaxy that sits unchanged in the main view's kept far field
// (Renderer::farCache) has nothing to do in a frame, and yet every loop over
// the clouds still came to it: the draw order, the detail ladder, promotion,
// the scene scale, the contents. With thousands of galaxies those visits were
// most of what a frame cost before anything was drawn, and they grow with the
// number of galaxies. While the kept field holds, they are on this list and
// the loops walk the others. The list is made on the first frame a kept field
// is reused, dropped with it, and checked a slice at a time in between; a
// click or a key press puts every loop back to all clouds for two frames.
// CLOUD_SLEEP=0 turns it off.
struct CloudSleep {
  bool     on{false};          // usable this frame
  unsigned gen{0};             // the kept field it was made for (0 = none)
  unsigned tried{0};           // the kept field it was last worked out for, made or not
  size_t   n{0};               // clouds there were
  std::vector<int> awake;      // clouds with work to do every frame, in list order
  std::vector<int> asleep;     // the rest, furthest first
  std::vector<int> entries;    // their places in the kept field
  std::vector<Renderer::FarBody> far;   // and what the scene scale needs of them
  std::vector<int> nearAsleep; // the nearest few universe galaxies among them (contents)
  int      tail{-1};           // the nearest of them all
  size_t   verify{0};
  int      hold{0};
};
static CloudSleep gSleep;

static void UpdateUniverseClusters(const Renderer& renderer, std::vector<std::unique_ptr<CloudObject>>& clouds,
                                   const std::vector<UniverseRecord>& records,
                                   const double camT[3], const std::vector<int>* only)
{
  static std::vector<CloudObject*> list;
  list.clear();
  if (only) { for (int i : *only) if (i >= 0 && i < (int)clouds.size()) list.push_back(clouds[(size_t)i].get()); }
  else for (auto& up : clouds) list.push_back(up.get());
  constexpr int kMaxClusters = 24;
  // Clusters that exist go round with their galaxy once it has been simulated.
  for (CloudObject* cl : list) {
    if (!cl || cl->uniClusterKey < 0) continue;
    int h = cl->uniClusterHost;
    auto isHost = [&](int i) { return i >= 0 && i < (int)clouds.size() && clouds[(size_t)i] &&
                                      clouds[(size_t)i]->uniRecord == cl->uniRecord && clouds[(size_t)i]->uniIndex == cl->uniClusterGal &&
                                      clouds[(size_t)i]->uniClusterKey < 0; };
    if (!isHost(h)) { h = -1; for (int i = 0; i < (int)clouds.size(); ++i) if (isHost(i)) { h = i; break; } cl->uniClusterHost = h; }
    if (h < 0) continue;
    const CloudObject& g = *clouds[(size_t)h];
    const double played = g.playedYears() + GalaxyLeadYears(renderer, g);
    const float hostR = g.renderedObject.galaxyDesc.radius;
    const bool  resized = cl->uniClusterHostR > 0.0f && hostR > 0.0f && hostR != cl->uniClusterHostR;
    if (resized) {
      const float k = hostR / cl->uniClusterHostR;
      cl->uniClusterLocal = dvec3{cl->uniClusterLocal.x * k, cl->uniClusterLocal.y * k, cl->uniClusterLocal.z * k};
      if (cl->uniClusterKey != 0) cl->Resize(k);       // the ring goes by its hole, which stays as it is
      cl->uniClusterHostR = hostR;
    }
    if (played == 0.0 && !resized) continue;
    dvec3 l = GalaxyOrbitAt(g.renderedObject.galaxyDesc, cl->uniClusterLocal, played);
    if (g.rotationDeg.x != 0.0f || g.rotationDeg.y != 0.0f || g.rotationDeg.z != 0.0f) {
      double R[9]; EulerDegToMat3d(g.rotationDeg, R);
      l = dvec3{ R[0]*l.x + R[1]*l.y + R[2]*l.z, R[3]*l.x + R[4]*l.y + R[5]*l.z, R[6]*l.x + R[7]*l.y + R[8]*l.z };
    }
    cl->position = dvec3{ g.position.x + l.x, g.position.y + l.y, g.position.z + l.z };
    cl->renderedObject.coordinates = cl->position;
  }
  const CloudObject* host = nullptr;
  double bestRel = 1e300;
  for (const CloudObject* c : list) {
    if (!c || c->uniRecord < 0 || c->uniIndex < 0 || c->uniRecord >= (int)records.size()) continue;
    const UniverseRecord& rec = records[(size_t)c->uniRecord];
    if (rec.clustersPerGalaxy <= 0 && !(rec.centralBlackHoles && rec.variety > 0.0f)) continue;
    const double R = (double)c->renderedObject.galaxyDesc.radius;
    if (!(R > 0.0)) continue;
    const double dx = (c->position.x - gCamAnchor[0]) + camT[0];
    const double dy = (c->position.y - gCamAnchor[1]) + camT[1];
    const double dz = (c->position.z - gCamAnchor[2]) + camT[2];
    const double rel = (dx * dx + dy * dy + dz * dz) / (R * R);
    if (rel < 1.6 * 1.6 && rel < bestRel) { bestRel = rel; host = c; }
  }
  if (!host) return;

  static int cachedRec = -1, cachedGal = -1;
  static uint32_t cachedSeed = 0;
  static float cachedR = 0.0f;
  static std::vector<GalaxyCluster> descs;
  const UniverseRecord& rec = records[(size_t)host->uniRecord];
  const GalaxyDesc& gd = host->renderedObject.galaxyDesc;
  if (cachedRec != host->uniRecord || cachedGal != host->uniIndex || cachedSeed != gd.seed || cachedR != gd.radius) {
    UniverseParams up;
    up.centralBlackHoles = rec.centralBlackHoles;
    up.variety           = rec.variety;
    up.clustersPerGalaxy = rec.clustersPerGalaxy;
    GenerateGalaxyClusters(gd, up, descs);
    cachedRec = host->uniRecord; cachedGal = host->uniIndex; cachedSeed = gd.seed; cachedR = gd.radius;
  }
  if (descs.empty()) return;

  double rot[9];
  const bool hasRot = host->rotationDeg.x != 0.0f || host->rotationDeg.y != 0.0f || host->rotationDeg.z != 0.0f;
  if (hasRot) EulerDegToMat3d(host->rotationDeg, rot);

  for (const GalaxyCluster& d : descs) {
    bool have = false;
    int  count = 0, recycle = -1;
    double farD2 = -1.0;
    for (int i = 0; i < (int)clouds.size(); ++i) {
      const CloudObject* c = clouds[(size_t)i].get();
      if (!c || c->uniClusterKey < 0) continue;
      ++count;
      if (c->uniRecord == host->uniRecord && c->uniClusterGal == host->uniIndex) {
        if (c->uniClusterKey == d.key) { have = true; break; }
        continue;                                   // this galaxy's own: never recycled for a sibling
      }
      const double dx = (c->position.x - gCamAnchor[0]) + camT[0];
      const double dy = (c->position.y - gCamAnchor[1]) + camT[1];
      const double dz = (c->position.z - gCamAnchor[2]) + camT[2];
      const double d2 = dx * dx + dy * dy + dz * dz;
      if (d2 > farD2) { farD2 = d2; recycle = i; }
    }
    if (have) continue;
    if (count >= kMaxClusters && recycle < 0) return;   // all 24 belong to this galaxy already

    std::vector<CloudParticle> pts;
    GenerateClusterParticles(gd, d, pts);
    auto cl = std::make_unique<CloudObject>(vec3{0, 0, 0}, std::move(pts));
    dvec3 l = GalaxyOrbitAt(gd, d.origin, host->playedYears());
    if (hasRot)
      l = dvec3{ rot[0]*l.x + rot[1]*l.y + rot[2]*l.z,
                 rot[3]*l.x + rot[4]*l.y + rot[5]*l.z,
                 rot[6]*l.x + rot[7]*l.y + rot[8]*l.z };
    cl->position = dvec3{ host->position.x + l.x, host->position.y + l.y, host->position.z + l.z };
    cl->renderedObject.coordinates = cl->position;
    cl->rotationDeg      = host->rotationDeg;
    cl->temperature      = d.temperature;
    cl->renderedObject.look = d.look;
    cl->simulatePhysics  = false;
    cl->universeMember   = false;
    cl->uniRecord        = host->uniRecord;
    cl->uniIndex         = -1;
    cl->uniClusterGal    = host->uniIndex;
    cl->uniClusterKey    = d.key;
    cl->uniClusterLocal  = d.origin;
    cl->uniClusterHostR  = gd.radius;
    switch (d.kind) {
      case GalaxyCluster::Kind::Ring:         cl->name = "Accretion Ring"; break;
      case GalaxyCluster::Kind::Stars:        cl->name = "Star Cluster " + std::to_string(d.key); break;
      case GalaxyCluster::Kind::BrightNebula: cl->name = "Glowing Cluster " + std::to_string(d.key); break;
      default:                                cl->name = "Dust Cluster " + std::to_string(d.key); break;
    }
    static const bool dbg = std::getenv("CLUSTER_DEBUG") != nullptr;
    if (dbg) std::cout << "[cluster] " << cl->name << "  radius " << d.radius << " AU  T " << d.temperature
                       << "  galaxy " << host->name << " (look amount " << host->renderedObject.seedLookAmount
                       << ", T " << host->drawTemperature() << ")\n";
    if (count < kMaxClusters) clouds.push_back(std::move(cl));
    else                      clouds[(size_t)recycle] = std::move(cl);
    return;                                         // one a frame
  }
}

// A galaxy's own star positions, kept for the few galaxies near enough that
// their stars can become systems. 15000 stars is 180 KB, and only a galaxy you
// are inside needs one, so a two-entry cache covers flying between them.
namespace {
struct StarCache {
  int rec{-1}, gal{-1}, count{0};
  float radius{0.0f};
  std::vector<vec3> pos;
};
StarCache gStarCache[2];
int gStarCacheNext = 0;

const std::vector<vec3>* GalaxyStarsFor(const CloudObject& c, int rec, int gal) {
  for (auto& sc : gStarCache)
    if (sc.rec == rec && sc.gal == gal && !sc.pos.empty()) {
      const float R = c.renderedObject.galaxyDesc.radius;
      if (R != sc.radius && R > 0.0f && sc.radius > 0.0f) {      // the galaxy was resized
        const float k = R / sc.radius;
        for (vec3& p : sc.pos) { p.x *= k; p.y *= k; p.z *= k; }
        sc.radius = R;
      }
      return &sc.pos;
    }
  const RenderedObject& ro = c.renderedObject;
  if (!ro.isGalaxy || ro.galaxyFullStars <= 0) return nullptr;
  StarCache& sc = gStarCache[gStarCacheNext];
  gStarCacheNext = (gStarCacheNext + 1) % 2;
  // The FULL star list, not the LOD's current rung: a system must not appear
  // or vanish because the galaxy's detail changed, and star i is the same star
  // at any count (the generator's prefix property).
  GenerateGalaxyStars(ro.galaxyDesc, ro.galaxyFullStars, sc.pos, nullptr);
  sc.rec = rec; sc.gal = gal; sc.count = (int)sc.pos.size(); sc.radius = ro.galaxyDesc.radius;
  return &sc.pos;
}
} // namespace

static void UpdateUniverseContents(std::vector<PhysicsObject>& objects,
                                   std::vector<LineObject>& lines,
                                   const std::vector<std::unique_ptr<CloudObject>>& clouds,
                                   const std::vector<UniverseRecord>& records,
                                   const double camT[3], float sizeExag, const Renderer& renderer,
                                   const CloudSleep* sleep)
{
  int budget = 0;
  for (const auto& r : records)
    if (r.centralBlackHoles || r.nebulaePerGalaxy > 0 || r.planetsPerSystem > 0)
      budget += std::max(0, r.liveObjectBudget);
  if (budget <= 0) return;

  // ── Grow the pool once, at the end of the list, so no user index ever moves ──
  int pool = 0;
  for (const auto& o : objects) if (o.isUniverseSlot()) ++pool;
  while (pool < budget) {
    objects.emplace_back(dvec3{0,0,0}, dvec3{0,0,0}, 1e-9, "", ObjectType::Planet, 0.0f);
    PhysicsObject& po = objects.back();
    po.uniRecord      = 0;
    po.uniActive      = false;
    po.simulatePhysics = false;
    po.renderedObject.inert = true;
    lines.emplace_back(vec3{0,0,0});
    ++pool;
  }
  if (pool == 0) return;

  // ── Record a size the user gave a body ──
  for (auto& o : objects) {
    if (!o.isUniverseSlot() || !o.uniActive || !gUniEdits || o.visualRadius == o.uniPlacedRadius) continue;
    UniBodyEdit* e = FindUniEdit(o.uniRecord, o.uniGalaxy, o.uniContent);
    if (!e) { gUniEdits->push_back({o.uniRecord, o.uniGalaxy, o.uniContent}); e = &gUniEdits->back(); }
    e->size = o.visualRadius;
    if (e->renamed) e->radius = o.visualRadius;
    o.uniPlacedRadius = o.visualRadius;
  }

  // ── Record a new name or description the same way ──
  for (auto& o : objects) {
    if (!o.isUniverseSlot() || !o.uniActive || !gUniEdits) continue;
    if (o.name == o.uniPlacedName && o.description == o.uniPlacedDesc) continue;
    UniBodyEdit* e = FindUniEdit(o.uniRecord, o.uniGalaxy, o.uniContent);
    if (!e) { gUniEdits->push_back({o.uniRecord, o.uniGalaxy, o.uniContent}); e = &gUniEdits->back(); }
    e->renamed = true; e->name = o.name; e->description = o.description;
    e->kind = o.shaderType == ObjectType::BlackHole ? 1 : o.shaderType == ObjectType::Star ? 2 : o.shaderType == ObjectType::Nebula ? 4 : 3;
    e->radius = o.visualRadius;
    e->seenOrigin = o.data.position; e->seenOffset = o.localOffset;
    o.uniPlacedName = o.name; o.uniPlacedDesc = o.description;
  }

  // ── Record anything the user moved, before the pool can overwrite it ──
  for (auto& o : objects) {
    if (!o.isUniverseSlot() || !o.uniActive) continue;
    auto differs = [](const dvec3& a, const dvec3& b) {
      return a.x != b.x || a.y != b.y || a.z != b.z;
    };
    if (!differs(o.data.position, o.uniPlacedOrigin) &&
        !differs(o.localOffset,   o.uniPlacedOffset)) continue;
    if (!gUniEdits) continue;
    UniBodyEdit* e = FindUniEdit(o.uniRecord, o.uniGalaxy, o.uniContent);
    if (!e) { gUniEdits->push_back({o.uniRecord, o.uniGalaxy, o.uniContent}); e = &gUniEdits->back(); }
    e->origin = o.data.position; e->offset = o.localOffset; e->moved = true;
    o.uniPlacedOrigin = o.data.position;
    o.uniPlacedOffset = o.localOffset;
  }

  // ── Galaxies worth looking at, nearest first ──
  struct Cand { double d2; int rec, gal; const CloudObject* c; };
  static std::vector<Cand> near;  near.clear();
  auto offer = [&](const CloudObject* c) {
    if (!c || c->uniRecord < 0 || c->uniIndex < 0) return;
    if (c->uniRecord >= (int)records.size()) return;
    const double dx = (c->position.x - gCamAnchor[0]) + camT[0];
    const double dy = (c->position.y - gCamAnchor[1]) + camT[1];
    const double dz = (c->position.z - gCamAnchor[2]) + camT[2];
    near.push_back({dx*dx + dy*dy + dz*dz, c->uniRecord, c->uniIndex, c});
  };
  if (sleep) {
    // Only the nearest few are ever scanned: the awake ones, and the nearest
    // of the sleeping ones, which the list keeps for this.
    for (int i : sleep->awake)      if (i >= 0 && i < (int)clouds.size()) offer(clouds[(size_t)i].get());
    for (int i : sleep->nearAsleep) if (i >= 0 && i < (int)clouds.size()) offer(clouds[(size_t)i].get());
  } else for (const auto& c : clouds) offer(c.get());
  std::sort(near.begin(), near.end(), [](const Cand& a, const Cand& b) { return a.d2 < b.d2; });

  struct Want { int rec, gal; GalaxyContent content; const CloudObject* c; };
  static std::vector<Want> want;  want.clear();
  static std::vector<GalaxyContent> cbuf;

  constexpr int kGalaxiesScanned = 48;
  // Share of the live budget held for whole star systems (see below).
  constexpr int kSystemBudgetPercent = 45;
  // Stars every galaxy offers regardless of where you are, so the hierarchy
  // always has somewhere to fly to. Cheap: a prefix of the star field.
  constexpr int kNotableStarsPerGalaxy = 4;
  int scanned = 0;
  for (const Cand& cd : near) {
    if (scanned++ >= kGalaxiesScanned) break;
    const UniverseRecord& rec = records[cd.rec];
    UniverseParams up;
    up.centralBlackHoles = rec.centralBlackHoles;
    up.nebulaePerGalaxy  = rec.nebulaePerGalaxy;
    up.planetsPerSystem  = rec.planetsPerSystem;
    up.variety           = rec.variety;
    GenerateGalaxyContents(cd.c->renderedObject.galaxyDesc, up, cbuf);

    double rot[9]; const bool hasRot = (cd.c->rotationDeg.x != 0.0f ||
                                        cd.c->rotationDeg.y != 0.0f ||
                                        cd.c->rotationDeg.z != 0.0f);
    if (hasRot) EulerDegToMat3d(cd.c->rotationDeg, rot);
    auto toWorld = [&](dvec3 l) {
      if (hasRot)
        l = dvec3{ rot[0]*l.x + rot[1]*l.y + rot[2]*l.z,
                   rot[3]*l.x + rot[4]*l.y + rot[5]*l.z,
                   rot[6]*l.x + rot[7]*l.y + rot[8]*l.z };
      return dvec3{ cd.c->position.x + l.x, cd.c->position.y + l.y, cd.c->position.z + l.z };
    };
    // A galaxy that has been simulated has moved on: its nebulae have gone
    // round with it, and a system is wherever its own star now is.
    const double lead   = GalaxyLeadYears(renderer, *cd.c);
    const double played = cd.c->playedYears() + lead;
    const auto& parts = cd.c->renderedObject.particles();
    const bool liveStars = (cd.c->simDirty || lead > 0.0) && !parts.empty();
    auto starAt = [&](int i, const vec3& seedPos) {
      if (!liveStars || i >= (int)parts.size()) return seedPos;
      const CloudParticle& p = parts[(size_t)i];
      return vec3{ p.position.x + p.velocity.x * (float)lead, p.position.y + p.velocity.y * (float)lead, p.position.z + p.velocity.z * (float)lead };
    };
    for (auto& gc : cbuf) {
      gc.origin = toWorld(GalaxyOrbitAt(cd.c->renderedObject.galaxyDesc, gc.origin, played));
      want.push_back({cd.rec, cd.gal, gc, cd.c});
    }

    // ── Systems on this galaxy's OWN stars ────────────────────────────────
    // EVERY galaxy always offers its first few stars, wherever you are. That
    // is the whole point: in a hand-made project the planets simply exist, so
    // they are in the list and you can fly to one. Gating systems on already
    // being inside a galaxy was circular — you could not find a star until you
    // were already at it, and the hierarchy said "nothing of that kind
    // nearby" from everywhere else.
    //
    // A short PREFIX of the star field is cheap to generate, and because star
    // i is the same star at any count these are real stars in the field, not
    // invented spots. So a galaxy's notable stars are stable, nameable, always
    // listed, and actually there when you arrive.
    const RenderedObject& gro = cd.c->renderedObject;
    const double galR = (double)gro.galaxyDesc.radius;
    if (rec.planetsPerSystem < 0 || galR <= 0.0) continue;

    static std::vector<vec3> headStars;
    static std::vector<int>  chosenStars;
    chosenStars.clear();
    const int nHead = std::min(kNotableStarsPerGalaxy, std::max(gro.galaxyFullStars, 0));
    if (nHead > 0) {
      GenerateGalaxyStars(gro.galaxyDesc, nHead, headStars, nullptr);
      for (int i = 0; i < (int)headStars.size(); ++i) chosenStars.push_back(i);
    }
    auto emitSystem = [&](int starIdx, const vec3& sp) {
      cbuf.clear();
      GenerateStarSystem(gro.galaxyDesc, starIdx,
                         dvec3{(double)sp.x, (double)sp.y, (double)sp.z},
                         rec.planetsPerSystem, cbuf, rec.variety);
      SetSystemMotion(cbuf, 0);
      for (auto& gc : cbuf) { gc.origin = toWorld(gc.origin); want.push_back({cd.rec, cd.gal, gc, cd.c}); }
    };
    for (int i : chosenStars) emitSystem(i, starAt(i, headStars[i]));

    // Near enough to be flying through it: also offer the stars nearest the
    // camera, so any star you can actually SEE can be flown at.
    if (cd.d2 > (galR * 1.6) * (galR * 1.6)) continue;
    const std::vector<vec3>* stars = GalaxyStarsFor(*cd.c, cd.rec, cd.gal);
    if (!stars || stars->empty()) continue;
    // Nearest stars to the camera, in galaxy-local space.
    dvec3 camLocal{ (gCamAnchor[0] - camT[0]) - cd.c->position.x,
                    (gCamAnchor[1] - camT[1]) - cd.c->position.y,
                    (gCamAnchor[2] - camT[2]) - cd.c->position.z };
    if (hasRot) {   // into the galaxy's own frame
      camLocal = dvec3{ rot[0]*camLocal.x + rot[3]*camLocal.y + rot[6]*camLocal.z,
                        rot[1]*camLocal.x + rot[4]*camLocal.y + rot[7]*camLocal.z,
                        rot[2]*camLocal.x + rot[5]*camLocal.y + rot[8]*camLocal.z };
    }
    constexpr int kSystemsNearby = 12;
    int best[kSystemsNearby]; double bestD[kSystemsNearby];
    int nBest = 0;
    for (int i = 0; i < (int)stars->size(); ++i) {
      const vec3 sp = starAt(i, (*stars)[i]);
      const double dx = (double)sp.x - camLocal.x, dy = (double)sp.y - camLocal.y,
                   dz = (double)sp.z - camLocal.z;
      const double d2 = dx*dx + dy*dy + dz*dz;
      if (nBest < kSystemsNearby) { best[nBest] = i; bestD[nBest] = d2; ++nBest; }
      else {
        int worst = 0;
        for (int k = 1; k < nBest; ++k) if (bestD[k] > bestD[worst]) worst = k;
        if (d2 < bestD[worst]) { best[worst] = i; bestD[worst] = d2; }
      }
    }
    for (int k = 0; k < nBest; ++k) {
      if (best[k] < nHead) continue;             // already offered as a notable star
      emitSystem(best[k], starAt(best[k], (*stars)[best[k]]));
    }
  }

  // What the user deleted is never offered again.
  want.erase(std::remove_if(want.begin(), want.end(), [](const Want& t) {
    const UniBodyEdit* e = FindUniEdit(t.rec, t.gal, t.content.key);
    return e && e->deleted; }), want.end());

  auto dist2 = [&](const Want& t) {
    const double x = (t.content.origin.x - gCamAnchor[0]) + camT[0] + t.content.offset.x;
    const double y = (t.content.origin.y - gCamAnchor[1]) + camT[1] + t.content.offset.y;
    const double z = (t.content.origin.z - gCamAnchor[2]) + camT[2] + t.content.offset.z;
    return x*x + y*y + z*z;
  };
  // Biggest ON SCREEN first. Distance alone spends the budget on things far too
  // small to see; apparent size is the rule the rest of the renderer uses.
  auto angularSize = [&](const Want& t) {
    const double r = (t.content.kind == GalaxyContent::Kind::BlackHole && t.content.starIndex < 0)
                   ? (double)t.c->renderedObject.galaxyDesc.radius * 1e-3
                   : (double)t.content.radius;
    return r / std::max(std::sqrt(dist2(t)), 1.0);
  };

  // ── Whole systems get a reserved share ───────────────────────────────────
  // A star is 0.005 AU and a planet 4e-5, so on apparent size alone they lose
  // to every nebula in the sky and the planet dials produce nothing you can
  // ever see. Whole systems only — a planet without its star reads as a bug.
  static std::vector<size_t> sysIdx, restIdx;
  sysIdx.clear(); restIdx.clear();
  for (size_t i = 0; i < want.size(); ++i) {
    const auto k = want[i].content.kind;
    if (k == GalaxyContent::Kind::Star || k == GalaxyContent::Kind::Planet ||
        want[i].content.starIndex >= 0)                                      sysIdx.push_back(i);   // a system's hole too
    else                                                                    restIdx.push_back(i);
  }
  struct Grp { int gal, star; double d2; std::vector<size_t> members; };
  static std::vector<Grp> groups; groups.clear();
  for (size_t i : sysIdx) {
    const Want& t = want[i];
    Grp* g = nullptr;
    for (auto& q : groups)
      if (q.gal == t.gal && q.star == t.content.starIndex) { g = &q; break; }
    if (!g) { groups.push_back({t.gal, t.content.starIndex, 1e300, {}}); g = &groups.back(); }
    g->members.push_back(i);
    g->d2 = std::min(g->d2, dist2(t));
  }
  std::sort(groups.begin(), groups.end(), [](const Grp& a, const Grp& b){ return a.d2 < b.d2; });

  static std::vector<Want> chosen; chosen.clear();
  const int reserved = std::max(0, (pool * kSystemBudgetPercent) / 100);
  for (const Grp& g : groups) {
    if ((int)chosen.size() + (int)g.members.size() > reserved) break;
    for (size_t i : g.members) chosen.push_back(want[i]);
  }
  std::sort(restIdx.begin(), restIdx.end(),
            [&](size_t a, size_t b){ return angularSize(want[a]) > angularSize(want[b]); });
  for (size_t i : restIdx) {
    if ((int)chosen.size() >= pool) break;
    chosen.push_back(want[i]);
  }
  for (const Grp& g : groups) {
    if ((int)chosen.size() >= pool) break;
    bool already = false;
    for (const auto& c : chosen)
      if (c.gal == g.gal && c.content.starIndex == g.star) { already = true; break; }
    if (already) continue;
    if ((int)chosen.size() + (int)g.members.size() > pool) continue;
    for (size_t i : g.members) chosen.push_back(want[i]);
  }
  want.swap(chosen);

  // The system the camera goes along with stays real while you fly off from it.
  if (renderer.exploreLockObj >= 0 && renderer.exploreLockObj < (int)objects.size()) {
    const PhysicsObject& f = objects[(size_t)renderer.exploreLockObj];
    if (f.isUniverseSlot() && f.uniActive && f.name == renderer.exploreLockName && f.uniRecord >= 0 && f.uniRecord < (int)records.size()) {
      static std::vector<Want> keep; keep.clear();
      for (const PhysicsObject& o : objects) {
        if (!o.isUniverseSlot() || !o.uniActive || o.physGroup() != f.physGroup()) continue;
        bool have = false;
        for (const Want& t : want) if (t.rec == o.uniRecord && t.gal == o.uniGalaxy && t.content.key == o.uniContent) { have = true; break; }
        if (have) continue;
        for (const Cand& cd : near) {
          if (cd.rec != o.uniRecord || cd.gal != o.uniGalaxy) continue;
          GalaxyContent gc;
          if (UniContentFor(*cd.c, records[(size_t)o.uniRecord], o.uniContent, gc)) keep.push_back({o.uniRecord, o.uniGalaxy, gc, cd.c});
          break;
        }
      }
      if (!keep.empty()) {
        want.insert(want.begin(), keep.begin(), keep.end());
        if ((int)want.size() > pool) want.resize((size_t)pool);
      }
    }
  }

  // A body the user has put somewhere is real wherever that is, whatever the
  // rules above made of the place the seed gave it. That is what lets one be
  // brought here from a galaxy that is nowhere near.
  if (renderer.uniPinActive) {
    const UniListed& u = renderer.uniPin;
    const UniBodyEdit* e = FindUniEdit(u.rec, u.gal, u.key);
    bool have = (e && e->deleted) || u.rec < 0 || u.rec >= (int)records.size();
    for (const Want& t : want) if (t.rec == u.rec && t.gal == u.gal && t.content.key == u.key) { have = true; break; }
    if (!have)
      for (const Cand& cd : near) {
        if (cd.rec != u.rec || cd.gal != u.gal) continue;
        GalaxyContent gc;
        if (UniContentFor(*cd.c, records[(size_t)u.rec], u.key, gc)) {
          if ((int)want.size() >= pool && !want.empty()) want.pop_back();
          want.push_back({u.rec, u.gal, gc, cd.c});
        }
        break;
      }
  }
  if (gUniEdits) {
    int pins = 0;
    for (const UniBodyEdit& e : *gUniEdits) {
      if (!e.moved || e.deleted || e.rec < 0 || e.rec >= (int)records.size()) continue;
      bool have = false;
      for (const Want& t : want) if (t.rec == e.rec && t.gal == e.gal && t.content.key == e.key) { have = true; break; }
      if (have) continue;
      if (++pins > 32) break;
      for (const Cand& cd : near) {
        if (cd.rec != e.rec || cd.gal != e.gal) continue;
        GalaxyContent gc;
        if (UniContentFor(*cd.c, records[(size_t)e.rec], e.key, gc)) {
          if ((int)want.size() >= pool && !want.empty()) want.pop_back();
          want.push_back({e.rec, e.gal, gc, cd.c});
        }
        break;
      }
    }
  }

  // ── Keep what is already correct; reconfigure only a slot whose identity
  //    changed, since that means a mesh rebuild (and a nebula rebake).
  static std::vector<char> taken;
  taken.assign(want.size(), 0);
  for (auto& o : objects) {
    if (!o.isUniverseSlot() || !o.uniActive) continue;
    bool keep = false;
    for (size_t w = 0; w < want.size(); ++w) {
      if (taken[w]) continue;
      if (want[w].rec == o.uniRecord && want[w].gal == o.uniGalaxy &&
          want[w].content.key == o.uniContent) {
        taken[w] = 1; keep = true;
        // The galaxy may have moved; a user edit still wins.
        if (const UniBodyEdit* e = FindUniEdit(o.uniRecord, o.uniGalaxy, o.uniContent);
            !(e && e->moved)) {
          o.data.position = want[w].content.origin;
          o.uniPlacedOrigin = o.data.position;
          if (!o.simulatePhysics) {                 // a simulated body is wherever its physics has taken it
            o.localOffset   = want[w].content.offset;
            o.uniPlacedOffset = o.localOffset;
          }
        }
        o.renderedObject.coordinates = o.data.position;
        o.renderedObject.localOffset = o.localOffset;
        break;
      }
    }
    if (!keep) { o.uniActive = false; o.renderedObject.inert = true; }
  }

  // ── Fill free slots, throttled by COST ────────────────────────────────────
  // Only a nebula is expensive (it rebakes a volume). A flat cap meant a large
  // pool took dozens of frames to fill and the body you had just flown to was
  // still not live.
  constexpr int kNebulaAssignPerFrame = 2;
  constexpr int kOtherAssignPerFrame  = 48;
  int nebAssigned = 0, otherAssigned = 0;
  size_t w = 0;
  for (auto& o : objects) {
    if (!o.isUniverseSlot() || o.uniActive) continue;
    if (nebAssigned >= kNebulaAssignPerFrame && otherAssigned >= kOtherAssignPerFrame) break;
    while (w < want.size() &&
           (taken[w] || (want[w].content.kind == GalaxyContent::Kind::Nebula &&
                         nebAssigned >= kNebulaAssignPerFrame))) ++w;
    if (w >= want.size()) break;
    if (want[w].content.kind == GalaxyContent::Kind::Nebula) ++nebAssigned;
    else                                                     ++otherAssigned;
    const Want& t = want[w]; taken[w] = 1;
    ConfigureUniverseSlot(o, t.rec, t.gal, t.content, sizeExag, records[t.rec].nebulaVolumeRes);
  }

  if (std::getenv("UNIVERSE_CONTENTS")) {
    static int f = 0;
    if (f++ >= 0) {
      int live = 0, bh = 0, neb = 0, st = 0, pln = 0;
      double nearestAU = 1e300;
      for (const auto& o : objects) {
        if (!o.isUniverseSlot() || !o.uniActive) continue;
        ++live;
        switch (o.shaderType) {
          case ObjectType::BlackHole: ++bh;  break;
          case ObjectType::Nebula:    ++neb; break;
          case ObjectType::Star:      ++st;  break;
          default:                    ++pln; break;
        }
        const double dx = (o.data.position.x - gCamAnchor[0]) + camT[0] + o.localOffset.x;
        const double dy = (o.data.position.y - gCamAnchor[1]) + camT[1] + o.localOffset.y;
        const double dz = (o.data.position.z - gCamAnchor[2]) + camT[2] + o.localOffset.z;
        nearestAU = std::min(nearestAU, std::sqrt(dx*dx + dy*dy + dz*dz));
      }
      double wn = 1e300; int wk = -1; bool wLive = false;
      for (const auto& t : want) {
        const double x = (t.content.origin.x - gCamAnchor[0]) + camT[0] + t.content.offset.x;
        const double y = (t.content.origin.y - gCamAnchor[1]) + camT[1] + t.content.offset.y;
        const double z = (t.content.origin.z - gCamAnchor[2]) + camT[2] + t.content.offset.z;
        const double d = std::sqrt(x*x + y*y + z*z);
        if (d < wn) {
          wn = d; wk = t.content.key; wLive = false;
          for (const auto& o : objects)
            if (o.isUniverseSlot() && o.uniActive && o.uniGalaxy == t.gal &&
                o.uniContent == t.content.key) { wLive = true; break; }
        }
      }
      // The system around the nearest live STAR: what is actually there when
      // you have flown to a star, which is the thing being complained about.
      const PhysicsObject* nearStar = nullptr; double bs = 1e300;
      for (const auto& o : objects) {
        if (!o.isUniverseSlot() || !o.uniActive || o.shaderType != ObjectType::Star) continue;
        const dvec3 t = o.truePosition();
        const double dx = (t.x - gCamAnchor[0]) + camT[0];
        const double dy = (t.y - gCamAnchor[1]) + camT[1];
        const double dz = (t.z - gCamAnchor[2]) + camT[2];
        const double d = dx*dx + dy*dy + dz*dz;
        if (d < bs) { bs = d; nearStar = &o; }
      }
      if (nearStar) {
        const int base = nearStar->uniContent;
        std::cerr << "[system] nearest star " << nearStar->name << " at "
                  << std::sqrt(bs) << " AU, key " << base << "\n";
        int found = 0;
        for (const auto& o : objects) {
          if (!o.isUniverseSlot() || !o.uniActive) continue;
          if (o.uniGalaxy != nearStar->uniGalaxy) continue;
          if (o.uniContent <= base || o.uniContent > base + 31) continue;
          const double dx = (o.data.position.x - gCamAnchor[0]) + camT[0] + o.localOffset.x;
          const double dy = (o.data.position.y - gCamAnchor[1]) + camT[1] + o.localOffset.y;
          const double dz = (o.data.position.z - gCamAnchor[2]) + camT[2] + o.localOffset.z;
          const double d = std::sqrt(dx*dx + dy*dy + dz*dz);
          const double px = (double)o.visualRadius / (0.4142 * std::max(d,1e-12)) * 0.5 * 720.0;
          std::cerr << "[system]   " << o.name << "  " << d << " AU  "
                    << px << " px\n";
          ++found;
        }
        if (!found) std::cerr << "[system]   NO PLANETS LIVE for this star\n";
      }
      std::cerr << "[contents] nearest WANTED " << wn << " AU key " << wk
                << (wLive ? "  LIVE" : "  NOT LIVE") << "\n";
      std::cerr << "[contents] pool " << pool << "  live " << live
                << " (" << bh << " holes, " << neb << " nebulae, "
                << st << " stars, " << pln << " planets)"
                << "  wanted " << want.size()
                << "  nearest " << nearestAU << " AU"
                << "  edits " << (gUniEdits ? gUniEdits->size() : 0) << "\n";
      if (gUniEdits)
        for (const auto& e : *gUniEdits)
          for (const auto& o : objects)
            if (o.isUniverseSlot() && o.uniActive && o.uniGalaxy == e.gal &&
                o.uniContent == e.key)
              std::cerr << "[edit] " << o.name << " placed at x " << o.data.position.x
                        << "  edit says " << e.origin.x
                        << (o.data.position.x == e.origin.x ? "  MATCH" : "  MISMATCH") << "\n";
    }
  }
}

// the only number anyone should have to think about is the galaxy's real size.
static int gWarmPromotions = 0;   // galaxies made real or put back this frame (Renderer::warmWork)
// What the detail ladder would make of this stand-in from here: the star
// count it should go to next (its own count when it is content), its share of
// the view, and where it is. Whether it is in view is the caller's question.
struct LadderStep { int target; float frac; double dx, dy, dz, d; };
static LadderStep GalaxyLadderStep(const RenderedObject& ro, const double camT[3], float fovDeg, int fbHeight)
{
  const int   MIN_LOD  = 64;    // the "one point" rung — enough to have a shape at all
  const float STARS_PX = 4.0f;  // stars worth building per pixel it covers
  const RenderedObject::StarChunk& sc = ro.starChunks[0];
  // Camera-relative in double, as everywhere else at this scale.
  double dx = (ro.coordinates.x + sc.center.x - gCamAnchor[0]) + camT[0];
  double dy = (ro.coordinates.y + sc.center.y - gCamAnchor[1]) + camT[1];
  double dz = (ro.coordinates.z + sc.center.z - gCamAnchor[2]) + camT[2];
  double d  = std::sqrt(dx*dx + dy*dy + dz*dz);
  double ang  = 2.0 * std::atan2((double)sc.extent, std::max(d, 1.0)) * 57.2957795;
  // NB: fovDeg floored only against divide-by-zero, NOT at 1° — a 1° floor made
  // the LOD blind to deep zoom, so a far galaxy's view share stayed tiny past 1°
  // FOV and it never climbed its star count or promoted ("only LODs load").
  float  frac = (float)(ang / (double)std::max(fovDeg, 1e-6f));   // share of the view

  // How many stars are worth building: the disc it covers, at a few per pixel.
  double rpx  = 0.5 * (double)frac * (double)std::max(fbHeight, 1);
  double want = STARS_PX * 3.14159265 * rpx * rpx;

  const int full = ro.galaxyFullStars;
  const int cur  = std::max(ro.galaxyStarCount, 1);
  const int low  = std::min(MIN_LOD, full);

  // One rung per rebuild, with a 4x deadband between climbing and dropping so
  // drifting around a boundary cannot thrash.
  //
  // EXCEPT for the galaxy you are actually looking at (it fills more than
  // DOMINANT_FRAC of the view): that one goes straight to its target in a
  // single rebuild, up and down. Doubling made it fade in over ~10 frames —
  // the dust is drawn from every point but bright stars are the rare tail of
  // the luminosity function, so a half-built galaxy reads as "glow, no
  // stars". Jumping is also CHEAPER: the ladder's own final rung already
  // costs a full build (4.9 ms), so the peak frame cost is unchanged while
  // the total drops 2.3x — and the chunk frame is re-derived once instead of
  // ten times, so the star colours settle once instead of churning.
  // Small/distant galaxies keep doubling, which is what keeps flying cheap.
  // Harness gate: LOD_JUMP=0 restores pure doubling (the old ramp).
  static const float DOMINANT_FRAC = []{
    const char* e = std::getenv("LOD_JUMP");
    if (!e) return 0.15f;
    float v = (float)std::atof(e);
    return (v <= 0.0f) ? 1e9f : v;      // 0 = never dominant = old behaviour
  }();
  const bool dominant = (frac > DOMINANT_FRAC);
  int target = cur;
  if (dominant) {
    target = std::clamp((int)std::min(want, (double)full), low, full);
    // Same deadband, so sitting still cannot thrash between two counts.
    if (target > cur && want <= cur * 1.5) target = cur;
    if (target < cur && want >= cur * 0.35) target = cur;
  }
  else if (want > cur * 1.5 && cur < full) target = std::min(cur * 2, full);
  else if (want < cur * 0.35 && cur > low) target = std::max(cur / 2, low);
  return {target, frac, dx, dy, dz, d};
}

// The view share at which a galaxy is asked to be real (UpdateUniverseDetail).
static float GalaxyPromoteLine()
{
  static const float kUseRealPipeline = []{
    const char* e = std::getenv("NEAR_PIPE");
    return e ? (float)std::atof(e) : 0.10f;
  }();
  return std::min(kUseRealPipeline, 0.02f);
}

static void UpdateUniverseDetail(std::vector<std::unique_ptr<CloudObject>>& clouds,
                                 const double camT[3], float fovDeg, int fbHeight,
                                 const float fwd[3], float& behindShare, const std::vector<int>* only)
{
  behindShare = 0.0f;
  // A galaxy is only worth detailing if it is actually IN the view cone. frac
  // below is angular SIZE / FOV — it says nothing about WHERE the galaxy is, so
  // at a deep zoom every galaxy in the sky has a huge frac and they ALL promote
  // (thousands of them). Gate on the angle between the galaxy direction and the
  // camera forward: skip anything whose nearest edge is more than ~a FOV
  // off-axis. Generous margin (1.5×) so nothing visible near a screen edge is culled.
  // Does this object's DISC reach the view cone? NOT "is its centre in front of
  // me". The old test returned early on cosA <= 0, i.e. it treated the object
  // as a dot and called it off-screen the moment its CENTRE crossed behind the
  // camera — never reaching the line below that subtracts its angular size.
  // A galaxy you are parked inside has its centre behind you for half of every
  // turn while it still fills the entire sky, so it lost nearPromoted and fell
  // back to the sampled stand-in, then recovered when you turned back: the
  // "galaxy phases in and out depending on which angle I look from" bug, worst
  // exactly where it was reported — deep inside, at a star.
  //
  // Takes the RADIUS, not a precomputed angle: 2*atan2(extent, d) saturates at
  // 180 degrees total, so it can never say "this thing is all around me", and
  // that is the case that has to be stated outright.
  auto offScreen = [&](double dx, double dy, double dz, double d, double radius) -> bool {
    if (!(d > 0.0)) return false;
    if (d <= radius) return false;                     // inside it: it surrounds us
    const double cosA = (dx * fwd[0] + dy * fwd[1] + dz * fwd[2]) / d;
    // Clamp BOTH ends. std::min alone left a rounding overshoot below -1 to
    // make acos return NaN, and every comparison against NaN is false — which
    // reads as "on screen" and hides the mistake.
    const double cosC = (cosA < -1.0) ? -1.0 : (cosA > 1.0 ? 1.0 : cosA);
    const double angleToAxis = std::acos(cosC) * 57.2957795;
    const double angRadius   = std::asin(std::min(1.0, radius / d)) * 57.2957795;
    return (angleToAxis - angRadius) > (double)fovDeg * 1.5;
  };
  // Harness gate: UNIVERSE_DETAIL=0 freezes every galaxy at its spawn rung so an
  // A/B can be measured headlessly.
  static const char* envDetail = std::getenv("UNIVERSE_DETAIL");
  if (envDetail && std::atoi(envDetail) == 0) return;

  // Sleeping galaxies (CloudSleep) are left out: one is only asleep while the
  // ladder wants no more stars for it and it is far too small to be made real.
  static std::vector<CloudObject*> list;
  list.clear();
  if (only) { for (int i : *only) if (i >= 0 && i < (int)clouds.size()) list.push_back(clouds[(size_t)i].get()); }
  else for (auto& up : clouds) list.push_back(up.get());

  CloudObject* rebuild = nullptr;
  int   rebuildTo = 0;
  float bestFrac  = -1.0f;

  for (CloudObject* c : list) {
    if (!c) continue;
    RenderedObject& ro = c->renderedObject;
    // The ladder follows isGalaxy (a render-cache concern), NOT universe
    // membership (an ownership tag): dragging a galaxy out of the universe
    // used to silently freeze it at its spawn rung forever.
    if (!ro.isGalaxy || ro.starChunks.empty() || ro.galaxyFullStars <= 0) continue;
    // Promoted/simulated galaxies own their particle data: the generator
    // recipe is no longer the truth, so the ladder must never rebuild them
    // from the desc (it would erase the simulation).
    if (!ro.isStarfield || ro.simulatableParticleCount() > 0) continue;
    if (ro.cardRealShown) continue;     // its card is what is on screen: nothing to refine under it
    // (screen share is computed just below; the near/far switch uses it too)
    const LadderStep st = GalaxyLadderStep(ro, camT, fovDeg, fbHeight);
    const double dx = st.dx, dy = st.dy, dz = st.dz, d = st.d;
    const float  frac = st.frac;
    const int    target = st.target;
    if (offScreen(dx, dy, dz, d, (double)ro.starChunks[0].extent)) continue;      // not in the view cone
    if (target == ro.galaxyStarCount) continue;

    // Nearest galaxy first: it is the one whose detail you can actually see.
    if (frac > bestFrac) { bestFrac = frac; rebuild = c; rebuildTo = target; }
  }

  // ── Anything you can actually see uses the ORDINARY cloud pipeline ────────
  // ONE rendering model. The chunked starfield is not a second look to be
  // tuned against this one — it is a sampled STAND-IN for objects too small to
  // resolve, and nothing else. The moment a galaxy covers a noticeable part of
  // the screen it becomes a real particle cloud and goes down exactly the path
  // a hand-made cloud uses, so "spawn a galaxy anywhere" renders one way.
  // 10% of view height is the agreed line: below it a galaxy is a small smudge
  // where sampling cannot be told apart; above it, sampling is what made
  // galaxies look unlike milky_way. Hysteresis stops boundary flip-flop.
  // Harness gate: NEAR_PIPE=<frac> moves the switch (0 = always stand-in,
  // 9 = always the real pipeline), so the two can be compared at one distance.
  // Promote at most ONE galaxy — the single one you are actually looking at
  // (largest in-cone view share). Promoting EVERY galaxy the view cone touches
  // was the playback lag: each is a ~5 ms rebuild + a full particle cloud drawn
  // every frame, and a sweeping camera/FOV touches many. Pass 1 finds the
  // dominant; pass 2 promotes it and demotes the rest.
  // EAGER: promote the looked-at galaxy as soon as it is a small fraction of the
  // view, not only at 10%. A fast zoom / keyframe playback narrows the FOV
  // quickly; promoting late left it a chunk stand-in for a beat before the real
  // particles built ("an LOD, then the galaxy a moment later"). It is still only
  // the ONE dominant galaxy, so the cost stays bounded.
  // SEVERAL may be real at once: the largest few in view. It used to be the
  // single largest, because each real galaxy was a full particle cloud drawn
  // every frame. With galaxies near enough to be discs that turned each one
  // into its stand-in and back as the camera moved and another became the
  // largest, and the two do not look alike. A real galaxy of this size is
  // now drawn once and shown as a card (Renderer::GalaxyCard), so what several
  // cost is their builds, and those are still one a frame.
  // A galaxy stays real out of view, and until it is half the size it became
  // real at, so turning the camera or drifting about the line changes nothing.
  static const int kPromoteMax = []{ const char* e = std::getenv("NEAR_PROMOTE_MAX"); return e ? std::max(1, std::atoi(e)) : 6; }();
  const float promoteLine = GalaxyPromoteLine();
  static std::vector<std::pair<float, CloudObject*>> wantReal;
  wantReal.clear();
  for (CloudObject* c : list) {
    if (!c) continue;
    RenderedObject& ro = c->renderedObject;
    if (!ro.isGalaxy || ro.galaxyFullStars <= 0 || ro.galaxyFullStars > 2000000) continue;
    if (c->simulatePhysics || c->simDirty) continue;   // physics owns it already
    const RenderedObject::StarChunk* sc =
        ro.starChunks.empty() ? nullptr : &ro.starChunks[0];
    double extent = sc ? (double)sc->extent : (double)ro.galaxyDesc.radius;
    // The SAME size whether it is the stand-in or the real particles. Measured
    // two ways, two galaxies of similar size each looked the larger while it
    // was the stand-in, and they traded the promotion every few frames.
    dvec3 cen; double rad = extent;
    if (sc) ro.galaxyChunkExtent = sc->extent;
    else if (ro.galaxyChunkExtent > 0.0f) extent = (double)ro.galaxyChunkExtent;
    else { c->boundsEstimate(cen, rad); extent = rad; }
    double dx = (c->position.x - gCamAnchor[0]) + camT[0];
    double dy = (c->position.y - gCamAnchor[1]) + camT[1];
    double dz = (c->position.z - gCamAnchor[2]) + camT[2];
    double d   = std::sqrt(dx*dx + dy*dy + dz*dz);
    double ang = 2.0 * std::atan2(extent, std::max(d, 1.0)) * 57.2957795;
    float  frac = (float)(ang / (double)std::max(fovDeg, 1e-6f));
    if (c->nearPromoted) { if (frac > 0.5f * promoteLine) wantReal.push_back({frac, c}); }
    else if (frac > promoteLine && !offScreen(dx, dy, dz, d, extent)) wantReal.push_back({frac, c});
  }
  std::sort(wantReal.begin(), wantReal.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
  if ((int)wantReal.size() > kPromoteMax) wantReal.resize((size_t)kPromoteMax);
  // One more, for a frame: a stand-in whose card is due (Renderer::GalaxyCard).
  // Every request is cleared here; the ones not taken ask again when drawn.
  {
    CloudObject* forCard = nullptr;
    bool held = false;                         // the one taken has a redraw part way through: it is not passed over
    for (CloudObject* c : list) {
      if (!c || !c->renderedObject.cardWantsReal) continue;
      c->renderedObject.cardWantsReal = false;
      const bool hold = c->renderedObject.cardHold;
      c->renderedObject.cardHold = false;
      if ((forCard && (held || !hold)) || c->simulatePhysics || c->simDirty || !c->renderedObject.isGalaxy) continue;
      bool have = false;
      for (const auto& w : wantReal) if (w.second == c) { have = true; break; }
      if (!have && CloudObject::GalaxyPrepReady(*c)) { forCard = c; held = hold; }   // not ready: its stars are being made, it asks again
    }
    if (forCard) wantReal.push_back({0.0f, forCard});
  }
  bool builtOne = false;
  for (CloudObject* c : list) {
    if (!c) continue;
    RenderedObject& ro = c->renderedObject;
    if (!ro.isGalaxy || ro.galaxyFullStars <= 0) continue;
    if (c->simulatePhysics || c->simDirty) continue;
    bool want = false;
    for (const auto& w : wantReal) if (w.second == c) { want = true; break; }
    if (want && !c->nearPromoted && c != wantReal.back().second) { if (builtOne) continue; builtOne = true; }   // one new lasting one a frame
    if (want != c->nearPromoted) ++gWarmPromotions;
    c->nearPromoted = want;
  }

  // One rebuild per frame. A full 50k-star galaxy costs ~4.9 ms to generate,
  // and doing several in a frame turns a hitch into a freeze.
  if (!rebuild) return;
  behindShare = bestFrac;      // a trip in exploration waits while this is large
  RenderedObject& ro = rebuild->renderedObject;
  GalaxyDesc desc = ro.galaxyDesc;          // copy: BuildGalaxyStarfield overwrites it
  const int before = ro.galaxyStarCount;
  ro.BuildGalaxyStarfield(desc, rebuildTo);
  if (std::getenv("STARDEBUG3"))
    std::cerr << "[lod] " << rebuild->name << "  " << before << " -> " << rebuildTo
              << " / " << ro.galaxyFullStars << " stars\n";
}

// Clouds draw with depth writes off, so submission order alone decides what
// covers what: whichever is drawn last wins, however far away it is. That is
// why a distant galaxy LOD can sit on top of a near galaxy. Drawing far to near
// puts the near one last, and its multiplicative dust then darkens what is
// behind it rather than the other way round.
//
// The order is a separate index list on purpose. The clouds vector itself must
// keep its order: selection and hover encode a cloud as -(2 + i), and delete /
// respawn / keyframes all index straight into it.
// Make the list of sleeping galaxies for the main view's kept far field (see
// CloudSleep). A galaxy sleeps when it is in that field as it stands, the
// detail ladder does not want MORE stars for it wherever the camera turns, and
// it is too small to be asked to be real. One the ladder would thin out a rung
// sleeps too: the far field draws no more of its points than its size allows,
// so the thinning shows nowhere, and it is done the next time the camera moves.
static void BuildCloudSleep(CloudSleep& s, const std::vector<std::unique_ptr<CloudObject>>& clouds,
                            const Renderer& renderer, float fovDeg, int fbHeight)
{
  s.gen = 0; s.n = clouds.size(); s.tail = -1; s.verify = 0;
  s.tried = renderer.farCache[0].gen;
  s.awake.clear(); s.asleep.clear(); s.entries.clear(); s.far.clear(); s.nearAsleep.clear();
  const Renderer::FarCache& fc = renderer.farCache[0];
  if (!fc.valid || fc.dirty || fc.baking) return;
  const double* camT = renderer.cameraTranslate;
  const float promoteLine = GalaxyPromoteLine();
  struct Far { double d2; int i; };
  static std::vector<Far> tmp;
  tmp.clear();
  for (int i = 0; i < (int)clouds.size(); ++i) {
    const CloudObject* c = clouds[(size_t)i].get();
    bool sleeps = false;
    if (c) {
      const RenderedObject& ro = c->renderedObject;
      const double dx = (c->position.x - gCamAnchor[0]) + camT[0];
      const double dy = (c->position.y - gCamAnchor[1]) + camT[1];
      const double dz = (c->position.z - gCamAnchor[2]) + camT[2];
      const double d2 = dx*dx + dy*dy + dz*dz;
      if (ro.farGen[0] == fc.gen && c->farUnchanged() && c->uniClusterKey < 0 && !c->simDirty &&
          !ro.cardWantsReal && !ro.cardRealShown && ro.isGalaxy && ro.galaxyFullStars > 0 &&
          ro.simulatableParticleCount() == 0 &&
          GalaxyLadderStep(ro, camT, fovDeg, fbHeight).target <= ro.galaxyStarCount) {
        const double ang = 2.0 * std::atan2((double)ro.starChunks[0].extent, std::max(std::sqrt(d2), 1.0)) * 57.2957795;
        if ((float)(ang / (double)std::max(fovDeg, 1e-6f)) <= promoteLine) { sleeps = true; tmp.push_back({d2, i}); }
      }
    }
    if (!sleeps) s.awake.push_back(i);
  }
  if (tmp.size() < 32) { s.awake.clear(); return; }      // nothing worth a second list
  std::stable_sort(tmp.begin(), tmp.end(), [](const Far& a, const Far& b) { return a.d2 > b.d2; });
  for (const Far& t : tmp) {
    const CloudObject* c = clouds[(size_t)t.i].get();
    const RenderedObject& ro = c->renderedObject;
    s.asleep.push_back(t.i);
    s.entries.push_back(ro.farEntry[0]);
    const dvec3& cc = ro.starChunks[0].center;
    s.far.push_back({c->position, cc, ro.starChunks[0].extent});
  }
  for (size_t k = tmp.size(); k-- > 0 && s.nearAsleep.size() < 48; ) {
    const CloudObject* c = clouds[(size_t)tmp[k].i].get();
    if (c->uniRecord >= 0 && c->uniIndex >= 0) s.nearAsleep.push_back(tmp[k].i);
  }
  s.tail = tmp.back().i;
  s.gen  = fc.gen;
  if (gPerf) std::fprintf(stderr, "[sleep] %zu asleep, %zu awake\n", s.asleep.size(), s.awake.size());
}

static void BuildCloudDrawOrder(const std::vector<std::unique_ptr<CloudObject>>& clouds,
                                const double camT[3], std::vector<int>& out,
                                const std::vector<int>* only = nullptr)
{
  if (only) out = *only;
  else {
    out.resize(clouds.size());
    for (size_t i = 0; i < clouds.size(); ++i) out[i] = (int)i;
  }

  // Harness gate: CLOUD_DRAW_SORT=0 keeps the old list order so the difference
  // can be measured headlessly.
  static const char* envSort = std::getenv("CLOUD_DRAW_SORT");
  if (envSort && std::atoi(envSort) == 0) return;

  // Camera-relative in double, then compare — never subtract two large numbers
  // after narrowing (positions reach ~1e15 AU).
  auto dist2 = [&](int i) {
    const dvec3& p = clouds[i]->position;
    double dx = (p.x - gCamAnchor[0]) + camT[0],
           dy = (p.y - gCamAnchor[1]) + camT[1],
           dz = (p.z - gCamAnchor[2]) + camT[2];
    return dx*dx + dy*dy + dz*dz;
  };
  // Each distance is worked out once and the sort compares the kept values:
  // the same order, without going to two clouds for every comparison.
  static std::vector<double> key;
  key.assign(clouds.size(), 0.0);
  for (int i : out) key[(size_t)i] = dist2(i);
  std::stable_sort(out.begin(), out.end(),
                   [&](int a, int b) { return key[(size_t)a] > key[(size_t)b]; });

  static const bool dbg3 = std::getenv("STARDEBUG3") != nullptr;
  if (dbg3 && !out.empty()) {
    int moved = 0;
    for (size_t i = 0; i < out.size(); ++i) if (out[i] != (int)i) ++moved;
    std::cerr << "[draworder] " << out.size() << " clouds, " << moved
              << " moved; far=" << std::sqrt(dist2(out.front()))
              << " near=" << std::sqrt(dist2(out.back())) << " AU\n";
  }
}

// ─── main ────────────────────────────────────────────────────────────────────

int main(int argc, char** argv) {

  Renderer renderer;
  {
    // WIN_W / WIN_H: the window's size, for measuring at the size it is used at.
    const char* ww = std::getenv("WIN_W"); const char* wh = std::getenv("WIN_H");
    renderer.InitWindow("BlackholeSim", ww ? std::max(320, std::atoi(ww)) : 1200, wh ? std::max(240, std::atoi(wh)) : 800);
  }

  // A/B the foreground-dust image warp (reddening bends through the lens while stars
  // cover): LENS_DUST_WARP=0 for the old flat dust, LENS_DUST_ATTEN tunes wrap strength.

  // --template flag: skip startup modal and load solar system template directly
  // --compare flag: load the template, render BOTH the Performant (raster) and
  //   Realistic (RT) galaxy to PNGs at the template camera, then exit. A headless
  //   A/B harness for converging the two renderers.
  bool compareMode = false;
  if (argc > 1 && (std::string(argv[1]) == "--template" || std::string(argv[1]) == "--compare")) {
    renderer.showStartupModal = false;
    renderer.startupChoice = Renderer::StartupChoice::Template;
    compareMode = (std::string(argv[1]) == "--compare");
    // Harness runs get their own frozen UI layout, so a render never depends
    // on what the live session did to imgui.ini while a test was running.
    if (compareMode) { renderer.UseFixedUiState("harness_imgui.ini"); renderer.editorViewport = true; renderer.fixedTick = true; }   // captures keep the framed view they were tuned in
  }

  std::vector<PhysicsObject>               physicsObjects;
  std::vector<LineObject>                  lineObjects;
  std::optional<GridObject>                grid;
  std::vector<std::unique_ptr<CloudObject>> clouds;
  // Pre-reserve to avoid reallocation (PhysicsObject holds OpenGL handles —
  // reallocation would copy/move them and corrupt GPU state)
  physicsObjects.reserve(256);
  lineObjects.reserve(256);

  GridData currentGrid;

  ProceduralGenWindow procGen;

  PlaneObject background{vec3{0, 0, -3}, 1, 1};
  background.SetShaders("src/shaders/raytracerVertex.glsl",
                        "src/shaders/spaceBackgroundFrag.glsl");

  RenderedObject skybox;
  skybox.GenerateMeshPlane(1, 1);
  skybox.setupShaders("src/shaders/raytracerVertex.glsl",
                      "src/shaders/skyboxFrag.glsl");
  skybox.loadTextureHDR("assets/default_spheremap.hdr");
  renderer.skyboxTexID = skybox.textureHandle();

  // ── Scene callbacks ────────────────────────────────────────────────────────
  SceneCallbacks cb;

  cb.spawnPhysicsObject = [&](const SpawnFormState& form) {
    ObjectType st = typeFromCode(form.shaderType, form.meshPath);
    physicsObjects.emplace_back(
      vec3{form.velX, form.velY, form.velZ},
      vec3{form.posX, form.posY, form.posZ},
      form.mass, std::string(form.name), st, form.temperature);
    auto& po = physicsObjects.back();
    if (st == ObjectType::Nebula) {
      // A volume: its sphere is the bounds. Radius in ly from the form.
      po.visualRadius = form.nebulaRadiusLy * 63241.077f;
      po.nebula.seed  = (unsigned)std::max(form.nebulaSeed, 0);
      po.nebula.palette = form.nebulaPalette;
      po.renderedObject.GenerateMeshSphere(po.visualRadius * renderer.activeSizeExag(), 32, 32);
      po.simulatePhysics = false;
      po.SyncNebulaToRender();
    }
    if (st == ObjectType::SmallBody || (st == ObjectType::Planet && form.surfacePreset >= 0)) {
      // A generated surface; Renderer::UpdateProceduralSurfaces bakes it (and
      // builds a small body's mesh) on the next frame.
      po.surface.seed = (uint32_t)std::max(form.surfaceSeed, 1);
      ApplySurfacePreset(po.surface, form.surfacePreset >= 0 ? form.surfacePreset : 7);
      if (st == ObjectType::SmallBody) {
        po.visualRadius = form.visualRadius;
        po.renderedObject.GenerateMeshSphere(po.visualRadius * renderer.activeSizeExag(), 32, 32);
      }
    }
    if (st == ObjectType::FreeModel) {
      po.visualRadius = form.visualRadius;
      po.meshPath     = form.meshPath;
      if (!po.meshPath.empty() &&
          !po.renderedObject.LoadMeshFromOBJ(po.meshPath, po.visualRadius * renderer.activeSizeExag())) {
        po.meshPath.clear();  // parse failed → fall back to a sphere
        po.renderedObject.GenerateMeshSphere(po.visualRadius * renderer.activeSizeExag(), 32, 32);
      }
    }
    // Framed in front of the camera by default — a true-scale planet at a
    // fixed coordinate is invisible, and after visiting a universe the origin
    // is ~1e15 AU away. Ghost-drag placement clears the flag.
    if (form.placeInFront) renderer.BringToCamera(&po, nullptr);
    lineObjects.emplace_back(static_cast<vec3>(po.data.position));
  };

  cb.applyGrid = [&](const GridFormState& gf) {
    currentGrid.visible  = gf.visible;
    currentGrid.cellSize = gf.cellSize;
    currentGrid.radius   = gf.radius;
    currentGrid.showX   = gf.showX;
    currentGrid.showY   = gf.showY;
    currentGrid.showZ   = gf.showZ;
    currentGrid.adaptive = gf.adaptive;
    if (grid.has_value()) {
      grid->Rebuild(gf.cellSize, gf.radius, gf.showX, gf.showY, gf.showZ, gf.adaptive);
    } else {
      grid.emplace(gf.cellSize, gf.radius, gf.showX, gf.showY, gf.showZ, gf.adaptive);
    }
  };

  auto cloudDataFromForm = [](const CloudFormState& cf) {
    CloudData cd;
    cd.enabled = true;
    cd.count = cf.count;
    cd.sizeX = cf.sizeX; cd.sizeY = cf.sizeY; cd.sizeZ = cf.sizeZ;
    cd.formationFile = cf.formationFile;
    cd.computeMethod = cf.computeMethod;
    cd.theta = cf.theta;
    cd.useDarkMatterHalo = cf.useDarkMatterHalo;
    cd.temperature = cf.temperature;
    cd.renderMode = cf.renderMode;
    cd.nebulaScatterScale = cf.nebulaScatterScale;
    cd.particleSizeSpread = cf.particleSizeSpread;
    cd.scale = cf.scale;
    return cd;
  };

  // Place a freshly built cloud IN FRONT OF THE CAMERA, framed like Locate
  // (5.7× its radius). Clouds used to spawn at a hardcoded {0,0,-3}: after
  // visiting a universe the camera is ~1e15 AU out, so a new cloud landed
  // invisibly at the origin and read as "it broke / I can't find it".
  // Same framing "Bring to me" uses, so a spawned cloud lands exactly where
  // bringing an existing one would put it.
  auto placeAheadOfCamera = [&](CloudObject& cloud) {
    renderer.BringToCamera(nullptr, &cloud);
  };

  cb.applyCloud = [&](const CloudFormState& cf) {
    if (!cf.enabled) return;
    auto cloud = buildCloudFromData(cloudDataFromForm(cf));
    placeAheadOfCamera(*cloud);
    clouds.push_back(std::move(cloud));
  };

  // ── Universes: every Create press is a RECORD (recipe) that can regenerate
  // its galaxies bit-identically; the project file persists records + sparse
  // overrides instead of generated content (docs/universe.md).
  std::vector<UniverseRecord> universeRecords;
  // Edits to generated bodies, flat at runtime and distributed into the records
  // on save. UpdateUniverseContents reads and writes this through gUniEdits.
  std::vector<UniBodyEdit> universeBodyEdits;
  gUniEdits = &universeBodyEdits;

  // Undo and redo (history.h). Whatever leaves the scene is handed to it whole.
  EditHistory history(renderer, physicsObjects, lineObjects, clouds, currentGrid, universeRecords, universeBodyEdits);
  renderer.history = &history;

  // Spawn one record's galaxies. ONE CLOUD PER GALAXY: a galaxy has to be
  // selectable, locatable and editable, so it must exist in the scene rather
  // than be anonymous geometry inside a blob. `baseDir` resolves override
  // sidecar paths (relative to the project file).
  auto spawnUniverseRecord = [&](const UniverseRecord& rec, int recIdx,
                                 const std::string& baseDir) {
    UniverseParams up;
    up.seed           = rec.seed;
    up.radiusGly      = rec.radiusGly;
    up.galaxyCount    = rec.galaxyCount;
    up.starsPerGalaxy = rec.starsPerGalaxy;
    up.clustering     = rec.clustering;
    up.popSpiral      = rec.popSpiral;
    up.popElliptical  = rec.popElliptical;
    up.popIrregular   = rec.popIrregular;
    up.centralBlackHoles = rec.centralBlackHoles;
    up.nebulaePerGalaxy  = rec.nebulaePerGalaxy;
    up.nebulaVolumeRes   = rec.nebulaVolumeRes;
    up.planetsPerSystem  = rec.planetsPerSystem;
    up.variety           = rec.variety;
    up.liveObjectBudget  = rec.liveObjectBudget;

    std::vector<GalaxyDesc> galaxies;
    const std::vector<RealGalaxy>* real = nullptr;
    UniverseGalaxies(rec, up, galaxies, real);
    // Harness gate: rotate every galaxy (degrees) so headless captures can
    // verify the chunk path honours cloud rotation. Unset/zero = untouched.
    vec3 testRot{0,0,0};
    if (const char* tr = std::getenv("UNIVERSE_ROT"))
      std::sscanf(tr, "%f,%f,%f", &testRot.x, &testRot.y, &testRot.z);
    // Harness gate: enable physics on the first N galaxies so the promote
    // (chunks -> particles) path can be exercised headlessly.
    int testPhys = 0;
    if (const char* tp = std::getenv("UNIVERSE_PHYS")) testPhys = std::atoi(tp);
    // Physics on ONE named galaxy: UNIVERSE_PHYS only ever reaches a prefix,
    // and which galaxy it is matters — the one the camera is near has already
    // been promoted by the LOD, which is a different starting state.
    int testPhysIdx = -1;
    if (const char* ti = std::getenv("UNIVERSE_PHYS_IDX")) testPhysIdx = std::atoi(ti);
    // Harness gate: recolour every galaxy, so property-edit persistence can be
    // exercised headlessly (simulates the user changing the temperature).
    float testTemp = 0.0f;
    if (const char* tt = std::getenv("UNIVERSE_TEMP")) testTemp = (float)std::atof(tt);
    int spawned = 0;
    for (int gi = 0; gi < (int)galaxies.size(); ++gi) {
      const GalaxyDesc& g = galaxies[gi];
      const UniverseOverride* ov = nullptr;
      for (const auto& o : rec.overrides) if (o.index == gi) { ov = &o; break; }
      if (ov && ov->deleted) continue;
      auto cloud = std::make_unique<CloudObject>(vec3{0,0,0}, std::vector<CloudParticle>{});
      cloud->position = g.position;             // double: universe scale
      cloud->renderedObject.coordinates = g.position;
      // The galaxy HAS starsPerGalaxy stars. It is BUILT at the cheapest rung —
      // spawning 800 galaxies at full size would cost gigabytes, and almost all
      // of them are a few pixels wide. The LOD climbs as you approach.
      cloud->renderedObject.galaxyFullStars = UniGalaxyStars(g, up.starsPerGalaxy);
      // A giant's extra stars are finer detail and more points, not more
      // light: its dust, gas and glow are those of starsPerGalaxy stars
      // (renderCloud, softRef). A dwarf has fewer of everything.
      cloud->renderedObject.softRef         = up.starsPerGalaxy;
      cloud->renderedObject.lightCount      = (cloud->renderedObject.galaxyFullStars > up.starsPerGalaxy) ? up.starsPerGalaxy : 0;
      cloud->renderedObject.BuildGalaxyStarfield(g, std::min(cloud->renderedObject.galaxyFullStars, 128));
      cloud->renderedObject.setupShaders("src/shaders/cloudVert.glsl", "src/shaders/cloudFrag.glsl");
      cloud->simulatePhysics = (gi < testPhys) || (gi == testPhysIdx); // universes never simulate by default
      cloud->rotationDeg = testRot;
      if (testTemp > 0.0f) cloud->temperature = testTemp;
      cloud->name = UniverseGalaxyName(g, gi, real);
      cloud->universeMember = true;
      cloud->uniRecord = recIdx;
      cloud->uniIndex  = gi;
      // A generated galaxy starts from the settings the Milky Way was tuned
      // with on its own cloud, not the project's: an old gold middle and a
      // young blue disc, more gas, lighter reddening, far points drawn finer.
      // Without them every galaxy comes out one tan colour.
      cloud->renderedObject.baseLook.set(CloudLook::PopColour,     0.6f);
      cloud->renderedObject.baseLook.set(CloudLook::GasStrength,   2.0f);
      cloud->renderedObject.baseLook.set(CloudLook::DustReddening, 0.35f);
      cloud->renderedObject.baseLook.set(CloudLook::Depth,         0.5f);
      // Its own look, from its own seed, as far as the universe's Variety
      // lets it stray from the project's. Nothing is stored for it.
      if (real) {
        // A real one looks as its type does, not as its seed says.
        const RealGalaxy& rg = (*real)[(size_t)gi];
        cloud->description = rg.about;
        cloud->renderedObject.ownLight        = rg.light;
        cloud->renderedObject.realGalaxy      = true;
        cloud->renderedObject.seedLook        = rg.look;
        cloud->renderedObject.seedLookAmount  = 1.0f;
        cloud->renderedObject.seedTemperature = rg.temperature;
      } else if (rec.variety > 0.0f) {
        float amount = 0.0f, seedT = 4500.0f;
        cloud->renderedObject.seedLook        = GalaxyLookFromSeed(g.seed, amount, seedT);
        cloud->renderedObject.seedLookAmount  = std::min(rec.variety, 1.0f) * amount;
        cloud->renderedObject.seedTemperature = seedT;
      }
      if (ov) {
        cloud->position = ov->position;
        cloud->renderedObject.coordinates = ov->position;
        cloud->rotationDeg     = ov->rotation;
        if (!ov->name.empty()) cloud->name = ov->name;
        cloud->universeMember     = ov->member;
        cloud->temperature        = ov->temperature;
        cloud->renderMode         = ov->renderMode;
        cloud->nebulaScatterScale = ov->nebulaScatterScale;
        cloud->particleSizeSpread = ov->particleSizeSpread;
        cloud->renderedObject.look = ov->look;
        cloud->computeMethod      = static_cast<CloudComputeMethod>(ov->computeMethod);
        cloud->barnesHutTheta     = ov->theta;
        if (ov->fullStars > 0) cloud->renderedObject.galaxyFullStars = ov->fullStars;
        cloud->simulatePhysics = ov->simulatePhysics;
        cloud->keyframes       = ov->keyframes;
        if (!ov->formationFile.empty()) {
          // Identity is a formation file (the user respawned this galaxy onto
          // one). Rebuild it as that cloud, keeping its universe identity.
          CloudData fd;
          fd.position        = ov->position;
          fd.rotation        = ov->rotation;
          fd.formationFile   = ov->formationFile;
          fd.count           = ov->count > 0 ? ov->count : 2000;
          fd.sizeX = ov->sizeX; fd.sizeY = ov->sizeY; fd.sizeZ = ov->sizeZ;
          fd.scale           = ov->scale;
          fd.temperature     = ov->temperature;
          fd.renderMode      = ov->renderMode;
          fd.nebulaScatterScale = ov->nebulaScatterScale;
          fd.particleSizeSpread = ov->particleSizeSpread;
          fd.look               = ov->look;
          fd.computeMethod   = ov->computeMethod;
          fd.theta           = ov->theta;
          fd.simulatePhysics = ov->simulatePhysics;
          fd.keyframes       = ov->keyframes;
          fd.name            = ov->name;
          fd.universeMember  = ov->member;
          auto rebuilt = buildCloudFromData(fd, baseDir);
          rebuilt->uniRecord = recIdx;
          rebuilt->uniIndex  = gi;
          clouds.push_back(std::move(rebuilt));
          ++spawned;
          continue;
        }
        if (ov->scale != 1.0f) cloud->Resize(ov->scale);
        if (!ov->dataFile.empty()) {
          // Identity is DATA: the galaxy was simulated. Restore the exact
          // particles; render promoted (physics on) or as chunks-from-data.
          std::vector<CloudParticle> parts;
          std::string p = baseDir.empty() ? ov->dataFile : baseDir + "/" + ov->dataFile;
          if (ProjectSerializer::LoadCloudParticles(p, parts)) {
            RenderedObject& ro = cloud->renderedObject;
            ro.LoadCloudFromFormation(parts);
            cloud->demoteToChunks = true;
            cloud->simDirty       = true;
            if (ov->simulatePhysics) {
              ro.releaseCloudGlObjects();
              ro.isStarfield = false;
              ro.starChunks.clear();
              ro.starBudgetOverride = 0;
            } else {
              ro.BuildStarfieldFromParticles();
            }
          }
        }
      }
      clouds.push_back(std::move(cloud));
      ++spawned;
    }
    std::cout << "[universe] record " << recIdx << ": " << spawned << " of "
              << galaxies.size() << " galaxies, "
              << (long long)galaxies.size() * up.starsPerGalaxy << " stars\n";
  };

  renderer.universeCreate = [&](const UniverseFormState& uf) {
    UniverseRecord rec;
    rec.seed           = uf.seed;
    rec.radiusGly      = uf.radiusGly;
    rec.galaxyCount    = renderer.universeGalaxyCount;
    rec.starsPerGalaxy = renderer.universeStarsPerGalaxy;
    rec.clustering     = uf.clustering;
    rec.popSpiral      = uf.popSpiral;
    rec.popElliptical  = uf.popElliptical;
    rec.popIrregular   = uf.popIrregular;
    rec.centralBlackHoles = uf.centralBlackHoles;
    rec.nebulaePerGalaxy  = uf.nebulaePerGalaxy;
    rec.nebulaVolumeRes   = uf.nebulaVolumeRes;
    rec.planetsPerSystem  = uf.planetsPerSystem;
    rec.variety           = uf.variety;
    rec.clustersPerGalaxy = uf.clustersPerGalaxy;
    rec.liveObjectBudget  = uf.liveObjectBudget;
    universeRecords.push_back(rec);
    spawnUniverseRecord(rec, (int)universeRecords.size() - 1, {});
  };
  // The inspector's Regenerate: everything a universe made goes, with what was
  // named, moved or deleted in it, and a new one is made from the form.
  renderer.universeRegenerate = [&](const UniverseFormState& uf) {
    for (auto& c : clouds) if (c && c->uniRecord >= 0) history.Bury(std::move(c));
    std::erase_if(clouds, [](const std::unique_ptr<CloudObject>& c) { return !c || c->uniRecord >= 0; });
    for (auto& o : physicsObjects)
      if (o.isUniverseSlot()) { o.uniActive = false; o.renderedObject.inert = true; }
    universeRecords.clear();
    universeBodyEdits.clear();
    for (auto& sc : gStarCache) { sc.rec = -1; sc.gal = -1; sc.pos.clear(); }
    renderer.universeCreate(uf);
  };
  // The form as the universe that exists was made, so regenerating starts from it.
  renderer.universeLoadForm = [&](UniverseFormState& uf) {
    if (universeRecords.empty()) return;
    const UniverseRecord& rec = universeRecords.front();
    uf.seed = rec.seed; uf.radiusGly = rec.radiusGly;
    renderer.universeGalaxyCount    = rec.galaxyCount;
    renderer.universeStarsPerGalaxy = rec.starsPerGalaxy;
    uf.clustering = rec.clustering;
    uf.popSpiral = rec.popSpiral; uf.popElliptical = rec.popElliptical; uf.popIrregular = rec.popIrregular;
    uf.centralBlackHoles = rec.centralBlackHoles;
    uf.nebulaePerGalaxy  = rec.nebulaePerGalaxy;
    uf.nebulaVolumeRes   = rec.nebulaVolumeRes;
    uf.planetsPerSystem  = rec.planetsPerSystem;
    uf.variety           = rec.variety;
    uf.clustersPerGalaxy = rec.clustersPerGalaxy;
    uf.liveObjectBudget  = rec.liveObjectBudget;
  };

  cb.deleteCloud = [&](int cloudIdx) {
    if (cloudIdx < 0 || cloudIdx >= (int)clouds.size()) return;
    history.Bury(std::move(clouds[(size_t)cloudIdx]));
    clouds.erase(clouds.begin() + cloudIdx);
    renderer.FrameListErased(true, cloudIdx);
  };

  cb.respawnCloud = [&](int cloudIdx, const CloudFormState& cf) {
    if (cloudIdx < 0 || cloudIdx >= (int)clouds.size()) return;
    CloudData cd = cloudDataFromForm(cf);
    cd.position = dvec3(clouds[cloudIdx]->position);  // keep current placement
    cd.rotation = clouds[cloudIdx]->rotationDeg;      // keep current orientation
    cd.name           = clouds[cloudIdx]->name;       // keep identity in the scene list
    cd.description    = clouds[cloudIdx]->description;
    cd.universeMember = clouds[cloudIdx]->universeMember;
    // A respawn REPLACES the object, so its universe identity has to be carried
    // across by hand. Losing it made a respawned galaxy save as a loose cloud
    // AND mark the real galaxy deleted in the universe record — the galaxy was
    // silently replaced by a formation cloud, which then also hijacked the
    // scene's dust scale (see ownDustInfluence).
    const int uRec = clouds[cloudIdx]->uniRecord;
    const int uIdx = clouds[cloudIdx]->uniIndex;
    cd.look = clouds[cloudIdx]->renderedObject.look;   // a respawn changes the particles, not how they are drawn
    auto rebuilt = buildCloudFromData(cd);
    history.Bury(std::move(clouds[cloudIdx]));
    clouds[cloudIdx] = std::move(rebuilt);
    clouds[cloudIdx]->uniRecord = uRec;
    clouds[cloudIdx]->uniIndex  = uIdx;
  };

  // The cloud creator (Galaxy / Sculpt / File) hands over one finished recipe.
  procGen.onSpawn = [&](ProceduralGenWindow::Spawn&& sp) {
    std::unique_ptr<CloudObject> cloud;
    if (!sp.formationFile.empty()) {
      CloudFormState cf;
      cf.enabled = true;
      cf.formationFile     = sp.formationFile;
      cf.scale             = sp.scale;
      cf.computeMethod     = sp.computeMethod;
      cf.useDarkMatterHalo = sp.darkMatterHalo;
      cf.temperature       = sp.temperature;
      cf.renderMode        = sp.renderMode;
      cloud = buildCloudFromData(cloudDataFromForm(cf));
    } else {
      cloud = std::make_unique<CloudObject>(vec3{0, 0, 0}, std::move(sp.particles));
      cloud->computeMethod     = static_cast<CloudComputeMethod>(sp.computeMethod);
      cloud->temperature       = sp.temperature;
      cloud->renderMode        = sp.renderMode;
      cloud->useDarkMatterHalo = sp.darkMatterHalo;
    }
    cloud->renderedObject.look = sp.look;
    placeAheadOfCamera(*cloud);
    clouds.push_back(std::move(cloud));
  };
  procGen.projectLookValue = [&](int key) { return renderer.ProjectLookValue(key); };
  procGen.listFormations   = []() { return Renderer::ListFormationFiles(); };
  procGen.loadFormation    = [](const std::string& file, std::vector<CloudParticle>& out) {
    const bool sf = file.size() > 10 && file.compare(file.size() - 10, 10, ".starfield") == 0;
    CloudObject tmp(vec3{0, 0, 0}, (sf ? "templates/starfields/" : "templates/formations/") + file);
    out = tmp.renderedObject.particles();
    return !out.empty();
  };
  // The creator's cinematic preview draws THIS cloud, which is never in the
  // scene: rebuilt when the creator's particles change, drawn alone.
  std::unique_ptr<CloudObject> previewCloud;
  unsigned previewCloudGen = ~0u;

  cb.clearSimulation = [&]() {
    collision::Cancel();
    collision::ForgetImpacts(physicsObjects);
    rings::Forget();
    if (renderer.stepBeforeCollision > 0.0f && renderer.simSpeed == renderer.stepForCollision)
      renderer.simSpeed = renderer.pendingSimSpeed = renderer.stepBeforeCollision;
    renderer.stepBeforeCollision = 0.0f;
    renderer.NoteSimulationReset(physicsObjects, clouds);
    for (auto& obj : physicsObjects)
      obj.resetToInitial();
    for (auto& c : clouds)
      c->resetToInitial();
    renderer.CarryCameraOverJump(physicsObjects, clouds);
    // Rebuild trails from current positions
    lineObjects.clear();
    for (auto& obj : physicsObjects)
      lineObjects.emplace_back(static_cast<vec3>(obj.data.position));
  };

  cb.loadSpheremap = [&](const std::string& path) {
    skybox.loadTextureHDR(path);
    renderer.skyboxTexID = skybox.textureHandle();
  };

  cb.deleteObject = [&](int index) {
    if (index < 0 || index >= (int)physicsObjects.size()) return;
    // A generated body's slot belongs to the pool and is never erased: the
    // body is written down as deleted and the slot goes back.
    if (PhysicsObject& o = physicsObjects[(size_t)index]; o.isUniverseSlot()) {
      if (!o.uniActive) return;
      UniBodyEdit* e = FindUniEdit(o.uniRecord, o.uniGalaxy, o.uniContent);
      if (!e) { universeBodyEdits.push_back({o.uniRecord, o.uniGalaxy, o.uniContent}); e = &universeBodyEdits.back(); }
      e->deleted = true;
      o.uniActive = false; o.renderedObject.inert = true;
      return;
    }
    if (physicsObjects[(size_t)index].renderedObject.collisionPart >= 0) collision::Cancel();
    collision::ForgetImpacts(physicsObjects);         // they hold indices
    rings::Forget();
    history.Bury(std::move(physicsObjects[(size_t)index]));
    physicsObjects.erase(physicsObjects.begin() + index);
    renderer.FrameListErased(false, index);
    if (index < (int)lineObjects.size())
      lineObjects.erase(lineObjects.begin() + index);
  };

  // Everything in the settings but the camera.
  auto applyLookToRenderer = [&](const SceneSettings& s) {
    renderer.raytracerMethod  = s.raytracerMethod;
    renderer.cinematicFullscreen  = s.cinematicFullscreen;
    renderer.cinematicViewEnabled = s.cinematicViewEnabled;
    renderer.cinematicRaster      = s.cinematicRaster;
    renderer.dopplerMode          = s.dopplerMode;
    renderer.dopplerVelScale      = s.dopplerVelScale;
    renderer.dopplerBrightnessStr = s.dopplerBrightnessStr;
    renderer.dopplerColorStr      = s.dopplerColorStr;
    renderer.spheremapEnabled  = s.spheremapEnabled;
    renderer.spheremapExposure = s.spheremapExposure;
    if (s.spheremapPath != std::string(renderer.spheremapPathBuf)) {
      std::strncpy(renderer.spheremapPathBuf, s.spheremapPath.c_str(),
                   sizeof(renderer.spheremapPathBuf) - 1);
      renderer.spheremapPathBuf[sizeof(renderer.spheremapPathBuf) - 1] = '\0';
      skybox.loadTextureHDR(s.spheremapPath);
      renderer.skyboxTexID = skybox.textureHandle();
    }
    renderer.nebulaDetail  = s.nebulaDetail;
    renderer.rtExposure         = s.rtExposure;
    renderer.bloomStrength      = s.bloomStrength;
    renderer.bloomThreshold     = s.bloomThreshold;
    renderer.spikeStrength      = s.spikeStrength;
    renderer.edgeLightStrength  = s.edgeLightStrength;
    renderer.edgeBody   = s.edgeBody;
    renderer.edgeReach  = s.edgeReach;
    renderer.edgeShadow = s.edgeShadow;
    renderer.spikeCount         = s.spikeCount;
    renderer.spikeAngle         = s.spikeAngle;
    renderer.spikeLength        = s.spikeLength;
    renderer.spikeDecay         = s.spikeDecay;
    renderer.spikeSecondary     = s.spikeSecondary;
    renderer.spikeChroma        = s.spikeChroma;
    renderer.unresolvedStrength = s.unresolvedStrength;
    renderer.lensingEnabled    = s.lensingEnabled;
    renderer.lensMaxStretch    = s.lensMaxStretch;
    renderer.lensMaxSprite     = s.lensMaxSprite;
    renderer.lensHazeArc       = s.lensHazeArc;
    renderer.spriteRefHeight    = s.spriteRefHeight;
    renderer.unresolvedSize     = s.unresolvedSize;
    renderer.resolvedCut        = s.resolvedCut;
    renderer.gasStrength        = s.gasStrength;
    renderer.impostorStrength   = s.impostorStrength;
    renderer.farFalloff         = s.farFalloff;
    renderer.backgroundColor    = s.backgroundColor;
    renderer.backgroundLevel    = s.backgroundLevel;
    RenderedObject::rtCloudPointCap = s.rtCloudPointCap;
    renderer.dustStrength       = s.dustStrength;
    renderer.dustReddening      = s.dustReddening;
    renderer.dustWeave          = s.dustWeave;
    renderer.armLight           = s.armLight;
    renderer.laneThin           = s.laneThin;
    renderer.laneJoin           = s.laneJoin;
    renderer.glowJoin           = s.glowJoin;
    renderer.dustFlat = s.dustFlat; renderer.dustTear = s.dustTear; renderer.pointSharp = s.pointSharp;
    renderer.grain              = s.grain;
    renderer.coreGlow           = s.coreGlow;
    renderer.knots              = s.knots;
    renderer.armBias            = s.armBias;
    renderer.starsFront         = s.starsFront;
    renderer.dustDarkest        = s.dustDarkest;
    renderer.dustSettle         = s.dustSettle;
    renderer.popColour          = s.popColour;
    renderer.starLumSpread      = s.starLumSpread;
    renderer.spikeThreshold     = s.spikeThreshold;
    renderer.starFieldStops     = s.starFieldStops;
    renderer.pointObjectStops   = s.pointObjectStops;
    renderer.hotMatterStops     = s.hotMatterStops;
    renderer.hotMatterRange     = s.hotMatterRange;
    renderer.farGalaxyStops     = s.farGalaxyStops;
    renderer.realStarStops      = s.realStarStops;
    renderer.nearGalaxyStops    = s.nearGalaxyStops;
    renderer.collisionParticles = s.collisionParticles;
    renderer.lightHold          = s.lightHold;
    renderer.glareLimit         = s.glareLimit;
    renderer.ppGrain            = s.ppGrain;
    renderer.ppClip             = s.ppClip;
    renderer.ppColour = s.ppColour; renderer.ppContrast = s.ppContrast;
    renderer.ppShadow           = s.ppShadow;
    renderer.ppPointSoft        = s.ppPointSoft;
    renderer.ppFloor            = s.ppFloor;
    renderer.ppSkyGlow          = s.ppSkyGlow;
    renderer.ppVignette         = s.ppVignette;
    renderer.ppAberration       = s.ppAberration;
    renderer.ppSpikeVary        = s.ppSpikeVary;
    renderer.ppEdgeSoft         = s.ppEdgeSoft;
    renderer.ppDeepSky          = s.ppDeepSky;
    renderer.ppSpikeTexture     = s.ppSpikeTexture;
    renderer.starStreak         = s.starStreak;
    renderer.reflGlareLimit     = s.reflGlareLimit;
    renderer.nearStarStops      = s.nearStarStops;
    renderer.starDepth          = s.starDepth;
    renderer.autoExposure       = s.autoExposure;
    renderer.aeLimit            = s.aeLimit;
    renderer.aeMaxDarkenStops   = s.aeMaxDarkenStops;
    renderer.aeHiLimit          = s.aeHiLimit;
    renderer.aeHiSize           = s.aeHiSize;
    renderer.aeHiPower          = s.aeHiPower;
    renderer.aeSpeedStops       = s.aeSpeedStops;
    renderer.dustContrast       = s.dustContrast;
    renderer.dustCoverage       = s.dustCoverage;
    renderer.dustClumpScale     = s.dustClumpScale;
    renderer.starSize           = s.starSize;
    renderer.starBudget         = s.starBudget;
    renderer.dustGlow           = s.dustGlow;
    renderer.dustPhaseG         = s.dustPhaseG;
    renderer.dustSkinDepth      = s.dustSkinDepth;
    renderer.dustSkinContrast   = s.dustSkinContrast;
    renderer.cineSSAA           = s.cineSSAA;
    renderer.softMotionMin      = s.softMotionMin;
    renderer.softManual = s.softManual;
    renderer.softAlways = s.softAlways;
    renderer.softFade = s.softFade;
    renderer.softDustFresh = s.softDustFresh;
    renderer.softDustSize = s.softDustSize;
    renderer.softGlowSize = s.softGlowSize;
    renderer.softGlowTurns = s.softGlowTurns;
    renderer.softPuffMin = s.softPuffMin;
    renderer.softEdgeMin = s.softEdgeMin;
    renderer.dustDetail         = s.dustDetail;
    renderer.simSpeed        = s.simSpeed;
    renderer.pendingSimSpeed = s.simSpeed;
    renderer.haloMergeStrength = s.haloMergeStrength;
    renderer.playbackSpeed   = s.playbackSpeed;
    renderer.exaggeratedSizes = s.exaggeratedSizes;
    renderer.sizeExagFactor   = s.sizeExagFactor;
    renderer.ramBudgetGB   = s.ramBudgetGB;
    renderer.recStartFrame = s.recStartFrame;
    renderer.recStopFrame  = s.recStopFrame;
    renderer.keypoints       = s.keypoints;
    renderer.cameraKeyframes = s.cameraKeyframes;
    renderer.sceneCameras    = s.sceneCameras;
    renderer.SetRtMaxBounces(s.rtMaxBounces);
    renderer.SetRtMaxSteps(s.rtMaxSteps);
    renderer.SetRtLiveRes(s.rtLiveResPreset, s.rtLiveWidth, s.rtLiveHeight);
    renderer.SetRasterLiveRes(s.rasterLiveResPreset, s.rasterLiveWidth, s.rasterLiveHeight);
    renderer.SetRecordRes(s.recordResPreset, s.recordWidth, s.recordHeight);
    renderer.SetRecordFps(s.recordFps);
    renderer.SetRecordPath(s.recordPath);
  };

  auto applySettingsToRenderer = [&](const SceneSettings& s) {
    // Files store the ABSOLUTE camera translate (pre-anchor semantics): load
    // it with a zero anchor; the per-frame rebase re-splits it immediately.
    gCamAnchor[0] = gCamAnchor[1] = gCamAnchor[2] = 0.0;
    renderer.cameraTranslate[0] = s.camX;
    renderer.cameraTranslate[1] = s.camY;
    renderer.cameraTranslate[2] = s.camZ;
    renderer.rotation = s.camRotation;
    renderer.pitch    = s.camPitch;
    renderer.roll     = s.camRoll;
    renderer.zoom     = s.camZoom;
    renderer.syncMatrixFromEuler();
    renderer.invalidateZoomAnchor();   // fresh scene → no stale zoom gesture
    applyLookToRenderer(s);
    if (s.editorViewport >= 0 && !compareMode)      // none saved: it stays as it is
      (renderer.exploring() ? renderer.creativeView.editorViewport : renderer.editorViewport) = s.editorViewport != 0;
    renderer.sizesDirty = true;
    renderer.ResetAutoExposureTransition();   // a newly loaded scene jumps to its exposure
  };

  // ── What a galaxy contains, loaded or not (Scene list, searches, inspector) ──
  auto uniLoadedIndex = [&](int rec, int gal, int key) {
    for (int i = 0; i < (int)physicsObjects.size(); ++i) {
      const PhysicsObject& o = physicsObjects[(size_t)i];
      if (o.isUniverseSlot() && o.uniActive && o.uniRecord == rec && o.uniGalaxy == gal && o.uniContent == key) return i;
    }
    return -1;
  };
  auto uniFromEdit = [&](const UniBodyEdit& e) {
    UniListed u;
    u.rec = e.rec; u.gal = e.gal; u.key = e.key; u.kind = e.kind;
    u.name = e.name; u.description = e.description; u.named = true;
    u.origin = e.moved ? e.origin : e.seenOrigin;
    u.offset = e.moved ? e.offset : e.seenOffset;
    u.radius = e.radius;
    u.obj = uniLoadedIndex(e.rec, e.gal, e.key);
    return u;
  };
  // The typical gap between galaxies in a universe, for its galaxies' far draw.
  renderer.farRefFn = [&]() {
    // How clear of every galaxy the camera is: 0 inside one's reach, 1 from
    // three reaches out, the least over all of them.
    double clear = 1.0;
    for (const auto& c : clouds) {
      if (!c || c->uniClusterGal >= 0) continue;
      const RenderedObject& cro = c->renderedObject;
      const double reach = (cro.isGalaxy && cro.galaxyDesc.radius > 0.0f) ? (double)cro.galaxyDesc.radius
                                                                         : 3.0 * (double)cro.rmsRadius();
      if (!(reach > 0.0)) continue;
      const double rx = (c->position.x - gCamAnchor[0]) + renderer.cameraTranslate[0],
                   ry = (c->position.y - gCamAnchor[1]) + renderer.cameraTranslate[1],
                   rz = (c->position.z - gCamAnchor[2]) + renderer.cameraTranslate[2];
      double t = std::clamp((std::sqrt(rx*rx + ry*ry + rz*rz) / reach - 1.0) / 2.0, 0.0, 1.0);
      clear = std::min(clear, t * t * (3.0 - 2.0 * t));
      if (clear <= 0.0) break;
    }
    gGalaxyVoid = clear;
    // One value per universe, worked out once a call: it was a cube root and
    // two environment lookups for every galaxy, every frame.
    static const bool liftOff = []{ const char* e = std::getenv("NEAR_GALAXY_LIFT"); return e && std::atoi(e) == 0; }();
    static std::vector<double> recRef;
    recRef.assign(universeRecords.size(), 0.0);
    for (size_t k = 0; k < universeRecords.size(); ++k) {
      const UniverseRecord& r = universeRecords[k];
      if (r.galaxyCount > 0)
        recRef[k] = (double)r.radiusGly * 6.324e13 * std::cbrt(4.18879 / (double)r.galaxyCount);
    }
    for (auto& cl : clouds) {
      double ref = 0.0;
      if (cl->uniRecord >= 0 && cl->uniIndex >= 0 && cl->uniRecord < (int)universeRecords.size())
        ref = recRef[(size_t)cl->uniRecord];
      cl->renderedObject.farRefDist = liftOff ? 0.0 : ref;
    }
  };
  renderer.depthRefFn = [&]() -> float {
    double best = 1e300;
    for (const auto& c : clouds) {
      if (!c || c->uniClusterGal >= 0) continue;
      const RenderedObject& cro = c->renderedObject;
      const bool   gal   = cro.isGalaxy && cro.galaxyDesc.radius > 0.0f;
      const double reach = gal ? (double)cro.galaxyDesc.radius : 3.0 * (double)cro.rmsRadius();
      if (!(reach > 0.0)) continue;
      const double grain = (cro.dustLaneScale() > 0.0f) ? (double)cro.dustLaneScale() : 0.04 * reach;
      const double rx = (c->position.x - gCamAnchor[0]) + renderer.cameraTranslate[0],
                   ry = (c->position.y - gCamAnchor[1]) + renderer.cameraTranslate[1],
                   rz = (c->position.z - gCamAnchor[2]) + renderer.cameraTranslate[2];
      // Among the cloud's stars the measure is their spacing. Well outside it
      // is the typical distance to them, so every star is about the size it
      // always was and the cloud looks as it does without a Depth. The two
      // blend, in the logarithm, across the cloud's edge.
      const double dc  = std::sqrt(rx*rx + ry*ry + rz*rz);
      // Well outside a cloud (1.4 reaches, where both blends below are exactly
      // 1) its value is its distance or more, so one further off than the best
      // so far cannot be the least and is passed over: the same answer without
      // the two logarithms and the exponential, which two thousand far
      // galaxies otherwise cost at every camera step.
      if (dc >= 1.4 * reach && dc * 0.999999 >= best) continue;
      const double rms = (cro.rmsRadius() > 0.0f) ? (double)cro.rmsRadius() : 0.35 * reach;
      // A flat cloud is left through its faces long before its rim: a
      // little way above a disc the camera is not among its stars any more,
      // though it is well inside the ball the disc would fill. So the
      // height above the cloud's plane counts for as much more as the cloud
      // is flat. A round cloud measures 1 and nothing changes.
      // It is taken part of the way (DEPTH_FLAT, 0 = not at all, 1 = fully): fully,
      // the points of a disc seen from just above it were the size they are
      // from inside, four times what they had been, and the user asked for
      // the middle. Half way in the logarithm still read as no stars: a point
      // under a pixel keeps the square of its size in light.
      double among = dc / reach;
      const double q = std::clamp((double)cro.dustAxisQ, 0.03, 1.0);
      static const double depthFlat = []{ const char* e = std::getenv("DEPTH_FLAT"); return e ? std::clamp(std::atof(e), 0.0, 1.0) : 0.7; }();
      if (depthFlat > 0.0 && q < 0.999 && !cro.isStarfield) {
        double R[9] = {1,0,0, 0,1,0, 0,0,1};
        if (cro.rotationDeg.x != 0.0f || cro.rotationDeg.y != 0.0f || cro.rotationDeg.z != 0.0f) EulerDegToMat3d(cro.rotationDeg, R);
        const double a0 = cro.dustAxis[0], a1 = cro.dustAxis[1], a2 = cro.dustAxis[2];
        const double h  = std::abs(rx * (R[0]*a0 + R[1]*a1 + R[2]*a2) + ry * (R[3]*a0 + R[4]*a1 + R[5]*a2) + rz * (R[6]*a0 + R[7]*a1 + R[8]*a2));
        among = std::sqrt(std::max(dc*dc - h*h, 0.0) + (h / q) * (h / q)) / reach;
      }
      double t  = std::clamp((among - 0.8) / 0.6, 0.0, 1.0);
      double t0 = std::clamp((dc / reach - 0.8) / 0.6, 0.0, 1.0);
      t  = t * t * (3.0 - 2.0 * t);
      t0 = t0 * t0 * (3.0 - 2.0 * t0);
      t  = t0 + (t - t0) * depthFlat;
      best = std::min(best, std::exp((1.0 - t) * std::log(grain) + t * 0.5 * std::log(dc*dc + rms*rms)));
    }
    return best < 1e299 ? (float)best : 0.0f;
  };
  renderer.uniListNamed = [&](std::vector<UniListed>& out) {
    out.clear();
    for (const auto& e : universeBodyEdits) if (e.renamed && !e.deleted) out.push_back(uniFromEdit(e));
  };
  // The same contents the pool offers from anywhere: the central hole, the
  // nebulae and the systems of the galaxy's first few stars, plus anything in
  // it that has been named.
  renderer.uniListGalaxy = [&](int ci, std::vector<UniListed>& out, int extraStar) {
    out.clear();
    if (ci < 0 || ci >= (int)clouds.size() || !clouds[(size_t)ci]) return;
    const CloudObject& c = *clouds[(size_t)ci];
    if (c.uniRecord < 0 || c.uniRecord >= (int)universeRecords.size() || c.uniIndex < 0) return;
    const UniverseRecord& rec = universeRecords[(size_t)c.uniRecord];
    const GalaxyDesc& desc = c.renderedObject.galaxyDesc;
    UniverseParams up;
    up.centralBlackHoles = rec.centralBlackHoles;
    up.nebulaePerGalaxy  = rec.nebulaePerGalaxy;
    up.planetsPerSystem  = rec.planetsPerSystem;
    up.variety           = rec.variety;
    double rot[9]; const bool hasRot = (c.rotationDeg.x != 0.0f || c.rotationDeg.y != 0.0f || c.rotationDeg.z != 0.0f);
    if (hasRot) EulerDegToMat3d(c.rotationDeg, rot);
    auto toWorld = [&](dvec3 l) {
      if (hasRot)
        l = dvec3{ rot[0]*l.x + rot[1]*l.y + rot[2]*l.z,
                   rot[3]*l.x + rot[4]*l.y + rot[5]*l.z,
                   rot[6]*l.x + rot[7]*l.y + rot[8]*l.z };
      return dvec3{ c.position.x + l.x, c.position.y + l.y, c.position.z + l.z };
    };
    const double played = c.playedYears();
    auto add = [&](const GalaxyContent& gc, bool recipe) {
      UniListed u;
      u.rec = c.uniRecord; u.gal = c.uniIndex; u.key = gc.key; u.kind = UniKindOf(gc.kind);
      u.name = UniBodyName(gc, c.uniIndex);
      u.origin = toWorld(recipe ? GalaxyOrbitAt(desc, gc.origin, played) : gc.origin);
      u.offset = gc.offset; u.radius = gc.radius;
      if (const UniBodyEdit* e = FindUniEdit(u.rec, u.gal, u.key)) {
        if (e->deleted) return;
        if (e->renamed) { u.name = e->name; u.description = e->description; u.named = true; }
        if (e->moved)   { u.origin = e->origin; u.offset = e->offset; }
      }
      u.obj = uniLoadedIndex(u.rec, u.gal, u.key);
      out.push_back(u);
    };
    static std::vector<GalaxyContent> buf;
    GenerateGalaxyContents(desc, up, buf);
    for (const auto& gc : buf) add(gc, true);
    if (rec.planetsPerSystem >= 0 && desc.radius > 0.0) {
      static std::vector<vec3> head;
      const int nHead = std::min(4, std::max(c.renderedObject.galaxyFullStars, 0));
      if (nHead > 0) {
        GenerateGalaxyStars(desc, nHead, head, nullptr);
        for (int i = 0; i < (int)head.size(); ++i) {
          buf.clear();
          GenerateStarSystem(desc, i, dvec3{(double)head[(size_t)i].x, (double)head[(size_t)i].y, (double)head[(size_t)i].z},
                             rec.planetsPerSystem, buf, rec.variety);
          for (const auto& gc : buf) add(gc, false);
        }
      }
    }
    // A star asked for by its number: its whole system, from the seed.
    if (extraStar >= 4 && UniSystemOf(c, rec, extraStar, buf))
      for (const auto& gc : buf) {
        GalaxyContent w = gc;
        UniListed u;
        u.rec = c.uniRecord; u.gal = c.uniIndex; u.key = w.key; u.kind = UniKindOf(w.kind);
        u.name = UniBodyName(w, c.uniIndex); u.origin = w.origin; u.offset = w.offset; u.radius = w.radius;
        const UniBodyEdit* e = FindUniEdit(u.rec, u.gal, u.key);
        if (e && e->deleted) continue;
        if (e && e->renamed) { u.name = e->name; u.description = e->description; u.named = true; }
        if (e && e->moved)   { u.origin = e->origin; u.offset = e->offset; }
        u.obj = uniLoadedIndex(u.rec, u.gal, u.key);
        out.push_back(u);
      }
    // And whatever in it has been named or moved, wherever its star is in the field.
    for (const auto& e : universeBodyEdits) {
      if (e.deleted || (!e.renamed && !e.moved) || e.rec != c.uniRecord || e.gal != c.uniIndex) continue;
      bool have = false;
      for (const auto& u : out) if (u.key == e.key) { have = true; break; }
      if (have) continue;
      if (e.renamed) { out.push_back(uniFromEdit(e)); continue; }
      GalaxyContent gc;
      if (!UniContentFor(c, rec, e.key, gc)) continue;
      UniListed u;
      u.rec = e.rec; u.gal = e.gal; u.key = e.key; u.kind = UniKindOf(gc.kind);
      u.name = UniBodyName(gc, c.uniIndex); u.origin = e.origin; u.offset = e.offset; u.radius = gc.radius;
      u.obj = uniLoadedIndex(u.rec, u.gal, u.key);
      out.push_back(u);
    }
  };

  // Move (0) or delete (1) a generated body, loaded or not: it is written
  // against the body's key, and the pool follows.
  renderer.uniEdit = [&](const UniListed& u, int op, const dvec3& origin, const dvec3& offset) {
    UniBodyEdit* e = FindUniEdit(u.rec, u.gal, u.key);
    if (!e) { universeBodyEdits.push_back({u.rec, u.gal, u.key}); e = &universeBodyEdits.back(); }
    const int li = uniLoadedIndex(u.rec, u.gal, u.key);
    if (op == 1) {
      e->deleted = true;
      if (li >= 0) { physicsObjects[(size_t)li].uniActive = false; physicsObjects[(size_t)li].renderedObject.inert = true; }
      return;
    }
    e->origin = origin; e->offset = offset; e->moved = true;
    if (li >= 0) {
      PhysicsObject& o = physicsObjects[(size_t)li];
      o.data.position = origin; o.localOffset = offset;
      o.renderedObject.coordinates = origin; o.renderedObject.localOffset = offset;
      o.uniPlacedOrigin = origin; o.uniPlacedOffset = offset;
    }
  };

  auto readSettingsFromRenderer = [&]() {
    SceneSettings s;
    s.camX        = renderer.cameraTranslate[0] - gCamAnchor[0];
    s.camY        = renderer.cameraTranslate[1] - gCamAnchor[1];
    s.camZ        = renderer.cameraTranslate[2] - gCamAnchor[2];
    s.camRotation = renderer.rotation;
    s.camPitch    = renderer.pitch;
    s.camRoll     = renderer.roll;
    s.camZoom     = renderer.zoom;
    s.raytracerMethod  = renderer.raytracerMethod;
    // The editor's own flags, even while exploring (which forces its own).
    const Renderer::CreativeViewFlags cvf = renderer.creativeViewForSave();
    s.editorViewport       = cvf.editorViewport ? 1 : 0;
    s.cinematicFullscreen  = cvf.cinematicFullscreen;
    s.cinematicViewEnabled = cvf.cinematicViewEnabled;
    s.cinematicRaster      = cvf.cinematicRaster;
    s.dopplerMode          = renderer.dopplerMode;
    s.dopplerVelScale      = renderer.dopplerVelScale;
    s.dopplerBrightnessStr = renderer.dopplerBrightnessStr;
    s.dopplerColorStr      = renderer.dopplerColorStr;
    s.spheremapEnabled  = renderer.spheremapEnabled;
    s.spheremapExposure = renderer.spheremapExposure;
    s.spheremapPath     = std::string(renderer.spheremapPathBuf);
    s.nebulaDetail    = renderer.nebulaDetail;
    s.rtExposure         = renderer.rtExposure;
    s.bloomStrength      = renderer.bloomStrength;
    s.bloomThreshold     = renderer.bloomThreshold;
    s.spikeStrength      = renderer.spikeStrength;
    s.edgeLightStrength  = renderer.edgeLightStrength;
    s.edgeBody   = renderer.edgeBody;
    s.edgeReach  = renderer.edgeReach;
    s.edgeShadow = renderer.edgeShadow;
    s.spikeCount         = renderer.spikeCount;
    s.spikeAngle         = renderer.spikeAngle;
    s.spikeLength        = renderer.spikeLength;
    s.spikeDecay         = renderer.spikeDecay;
    s.spikeSecondary     = renderer.spikeSecondary;
    s.spikeChroma        = renderer.spikeChroma;
    s.unresolvedStrength = renderer.unresolvedStrength;
    s.lensingEnabled     = renderer.lensingEnabled;
    s.lensMaxStretch     = renderer.lensMaxStretch;
    s.lensMaxSprite      = renderer.lensMaxSprite;
    s.lensHazeArc        = renderer.lensHazeArc;
    s.spriteRefHeight    = renderer.spriteRefHeight;
    s.unresolvedSize     = renderer.unresolvedSize;
    s.resolvedCut        = renderer.resolvedCut;
    s.gasStrength        = renderer.gasStrength;
    s.impostorStrength   = renderer.impostorStrength;
    s.farFalloff         = renderer.farFalloff;
    s.backgroundColor    = renderer.backgroundColor;
    s.backgroundLevel    = renderer.backgroundLevel;
    s.rtCloudPointCap    = RenderedObject::rtCloudPointCap;
    s.dustStrength       = renderer.dustStrength;
    s.dustReddening      = renderer.dustReddening;
    s.dustWeave          = renderer.dustWeave;
    s.armLight           = renderer.armLight;
    s.laneThin           = renderer.laneThin;
    s.laneJoin           = renderer.laneJoin;
    s.glowJoin           = renderer.glowJoin;
    s.dustFlat = renderer.dustFlat; s.dustTear = renderer.dustTear; s.pointSharp = renderer.pointSharp;
    s.grain              = renderer.grain;
    s.coreGlow           = renderer.coreGlow;
    s.knots              = renderer.knots;
    s.armBias            = renderer.armBias;
    s.starsFront         = renderer.starsFront;
    s.dustDarkest        = renderer.dustDarkest;
    s.dustSettle         = renderer.dustSettle;
    s.popColour          = renderer.popColour;
    s.starLumSpread      = renderer.starLumSpread;
    s.spikeThreshold     = renderer.spikeThreshold;
    s.starFieldStops     = renderer.starFieldStops;
    s.pointObjectStops   = renderer.pointObjectStops;
    s.hotMatterStops     = renderer.hotMatterStops;
    s.hotMatterRange     = renderer.hotMatterRange;
    s.farGalaxyStops     = renderer.farGalaxyStops;
    s.realStarStops      = renderer.realStarStops;
    s.nearGalaxyStops    = renderer.nearGalaxyStops;
    s.collisionParticles = renderer.collisionParticles;
    s.lightHold          = renderer.lightHold;
    s.glareLimit         = renderer.glareLimit;
    s.ppGrain            = renderer.ppGrain;
    s.ppClip             = renderer.ppClip;
    s.ppColour = renderer.ppColour; s.ppContrast = renderer.ppContrast;
    s.ppShadow           = renderer.ppShadow;
    s.ppPointSoft        = renderer.ppPointSoft;
    s.ppFloor            = renderer.ppFloor;
    s.ppSkyGlow          = renderer.ppSkyGlow;
    s.ppVignette         = renderer.ppVignette;
    s.ppAberration       = renderer.ppAberration;
    s.ppSpikeVary        = renderer.ppSpikeVary;
    s.ppEdgeSoft         = renderer.ppEdgeSoft;
    s.ppDeepSky          = renderer.ppDeepSky;
    s.ppSpikeTexture     = renderer.ppSpikeTexture;
    s.starStreak         = renderer.starStreak;
    s.reflGlareLimit     = renderer.reflGlareLimit;
    s.nearStarStops      = renderer.nearStarStops;
    s.starDepth          = renderer.starDepth;
    s.autoExposure       = renderer.autoExposure;
    s.aeLimit            = renderer.aeLimit;
    s.aeMaxDarkenStops   = renderer.aeMaxDarkenStops;
    s.aeHiLimit          = renderer.aeHiLimit;
    s.aeHiSize           = renderer.aeHiSize;
    s.aeHiPower          = renderer.aeHiPower;
    s.aeSpeedStops       = renderer.aeSpeedStops;
    s.dustContrast       = renderer.dustContrast;
    s.dustCoverage       = renderer.dustCoverage;
    s.dustClumpScale     = renderer.dustClumpScale;
    s.starSize           = renderer.starSize;
    s.starBudget         = renderer.starBudget;
    s.dustGlow           = renderer.dustGlow;
    s.dustPhaseG         = renderer.dustPhaseG;
    s.dustSkinDepth      = renderer.dustSkinDepth;
    s.dustSkinContrast   = renderer.dustSkinContrast;
    s.cineSSAA           = renderer.cineSSAA;
    s.softMotionMin      = renderer.softMotionMin;
    s.softManual = renderer.softManual;
    s.softAlways = renderer.softAlways;
    s.softFade = renderer.softFade;
    s.softDustFresh = renderer.softDustFresh;
    s.softDustSize = renderer.softDustSize;
    s.softGlowSize = renderer.softGlowSize;
    s.softGlowTurns = renderer.softGlowTurns;
    s.softPuffMin = renderer.softPuffMin;
    s.softEdgeMin = renderer.softEdgeMin;
    s.dustDetail         = renderer.dustDetail;
    s.rtMaxBounces    = renderer.GetRtMaxBounces();
    s.rtMaxSteps      = renderer.GetRtMaxSteps();
    s.rtLiveResPreset = renderer.GetRtLiveResPreset();
    s.rtLiveWidth     = renderer.GetRtLiveWidth();
    s.rtLiveHeight    = renderer.GetRtLiveHeight();
    s.rasterLiveResPreset = renderer.GetRasterLiveResPreset();
    s.rasterLiveWidth     = renderer.GetRasterLiveWidth();
    s.rasterLiveHeight    = renderer.GetRasterLiveHeight();
    s.simSpeed        = renderer.simSpeed;
    s.haloMergeStrength = renderer.haloMergeStrength;
    s.playbackSpeed   = renderer.playbackSpeed;
    s.exaggeratedSizes = renderer.exaggeratedSizes;
    s.sizeExagFactor   = renderer.sizeExagFactor;
    s.ramBudgetGB     = renderer.ramBudgetGB;
    s.recordResPreset = renderer.GetRecordResPreset();
    s.recordWidth     = renderer.GetRecordWidth();
    s.recordHeight    = renderer.GetRecordHeight();
    s.recordFps       = renderer.GetRecordFps();
    s.recordPath      = renderer.GetRecordPath();
    s.recStartFrame   = renderer.recStartFrame;
    s.recStopFrame    = renderer.recStopFrame;
    s.keypoints       = renderer.keypoints;
    s.cameraKeyframes = renderer.cameraKeyframes;
    s.sceneCameras    = renderer.sceneCameras;
    return s;
  };
  history.readSettings    = readSettingsFromRenderer;
  history.writeSettings   = applyLookToRenderer;
  history.clearSimulation = cb.clearSimulation;
  history.writeGrid = [&](const GridData& g) {
    GridFormState& gf = renderer.gridForm;
    gf.visible = g.visible; gf.cellSize = g.cellSize; gf.radius = g.radius;
    gf.showX = g.showX; gf.showY = g.showY; gf.showZ = g.showZ; gf.adaptive = g.adaptive;
    cb.applyGrid(gf);
  };
  history.recordsChanged = [&]() {
    for (auto& o : physicsObjects)
      if (o.isUniverseSlot()) { o.uniActive = false; o.renderedObject.inert = true; }
    for (auto& sc : gStarCache) { sc.rec = -1; sc.gal = -1; sc.pos.clear(); }
    ++renderer.uniListStamp;
  };

  cb.saveProject = [&]() {
    std::string path(renderer.projectFileBuf);
    if (path.empty()) path = "projects/project.json";
    std::error_code dirEc;
    auto parent = std::filesystem::path(path).parent_path();
    if (!parent.empty()) std::filesystem::create_directories(parent, dirEc);

    // Particle sidecars live beside the project: projects/foo.json ->
    // projects/foo.data/. Paths in the JSON are relative to the project dir.
    const std::string dataDirName = std::filesystem::path(path).stem().string() + ".data";
    auto sidecarFull = [&](const std::string& rel) {
      return parent.empty() ? rel : (parent / rel).string();
    };
    auto ensureDataDir = [&]() {
      std::error_code ec;
      std::filesystem::create_directories(sidecarFull(dataDirName), ec);
    };

    std::vector<CloudData> cloudDatas;
    for (int ci = 0; ci < (int)clouds.size(); ++ci) {
      const auto& c = clouds[ci];
      if (c->uniRecord >= 0) continue;   // universe galaxies persist via records
      CloudData cd;
      cd.enabled = true;
      cd.position = dvec3(c->position);
      cd.count = c->particleCount();
      cd.formationFile = c->formationFile;
      cd.computeMethod = static_cast<int>(c->computeMethod);
      cd.theta = c->barnesHutTheta;
      cd.useDarkMatterHalo = c->useDarkMatterHalo;
      cd.temperature = c->temperature;
      cd.renderMode = c->renderMode;
      cd.nebulaScatterScale = c->nebulaScatterScale;
      cd.particleSizeSpread = c->particleSizeSpread;
      cd.look = c->renderedObject.look;
      cd.haloVFlat = c->renderedObject.haloVFlat;
      cd.haloRCore = c->renderedObject.haloRCore;
      cd.softRef    = c->renderedObject.softRef;
      cd.lightCount = c->renderedObject.lightCount;
      cd.haloSet   = true;
      cd.rotation = c->rotationDeg;
      cd.simulatePhysics = c->simulatePhysics;
      cd.keyframes = c->keyframes;
      cd.name = c->name;
      cd.description = c->description;
      cd.universeMember = c->universeMember;
      // Procedural clouds (no formation file) keep their EXACT particles in a
      // sidecar; they used to reload as a random blob of the same count.
      if (c->formationFile.empty() && !c->renderedObject.particles().empty()) {
        ensureDataDir();
        std::string rel = dataDirName + "/cloud_" + std::to_string(ci) + ".pcl";
        if (ProjectSerializer::SaveCloudParticles(sidecarFull(rel),
                                                  c->renderedObject.particles()))
          cd.dataFile = rel;
      }
      cd.scale = cd.dataFile.empty() ? c->scale : 1.0f;   // exact particles are already the size they are
      cloudDatas.push_back(cd);
    }

    // Universe records: refresh each record's sparse overrides by diffing the
    // live scene against a regenerated baseline (generated content itself is
    // never stored — docs/universe.md).
    for (int r = 0; r < (int)universeRecords.size(); ++r) {
      UniverseRecord& rec = universeRecords[r];
      rec.overrides.clear();
      UniverseParams up;
      up.seed = rec.seed; up.radiusGly = rec.radiusGly;
      up.galaxyCount = rec.galaxyCount; up.starsPerGalaxy = rec.starsPerGalaxy;
      up.clustering = rec.clustering;
      up.popSpiral = rec.popSpiral; up.popElliptical = rec.popElliptical;
      up.popIrregular = rec.popIrregular;
      up.centralBlackHoles = rec.centralBlackHoles;
      up.nebulaePerGalaxy  = rec.nebulaePerGalaxy;
      up.nebulaVolumeRes   = rec.nebulaVolumeRes;
      up.planetsPerSystem  = rec.planetsPerSystem;
      up.variety           = rec.variety;
      up.liveObjectBudget  = rec.liveObjectBudget;
      std::vector<GalaxyDesc> baseline;
      const std::vector<RealGalaxy>* real = nullptr;
      UniverseGalaxies(rec, up, baseline, real);
      std::vector<bool> present(baseline.size(), false);
      for (const auto& c : clouds) {
        if (c->uniRecord != r || c->uniIndex < 0 || c->uniIndex >= (int)baseline.size())
          continue;
        present[c->uniIndex] = true;
        const GalaxyDesc& g = baseline[c->uniIndex];
        const std::string defName = UniverseGalaxyName(g, c->uniIndex, real);
        const bool dataIdentity = c->simDirty && !c->renderedObject.particles().empty();
        const bool edited =
          c->position.x != g.position.x || c->position.y != g.position.y ||
          c->position.z != g.position.z ||
          c->rotationDeg.x != 0.0f || c->rotationDeg.y != 0.0f || c->rotationDeg.z != 0.0f ||
          c->name != defName || !c->universeMember ||
          c->temperature != 4500.f || c->renderMode != 0 ||
          c->nebulaScatterScale != 0.4f || c->particleSizeSpread != 0.0f ||
          c->renderedObject.look.any() ||
          c->computeMethod != CloudComputeMethod::BarnesHutGPU ||
          c->barnesHutTheta != 0.5f ||
          c->renderedObject.galaxyFullStars != UniGalaxyStars(g, rec.starsPerGalaxy) || c->scale != 1.0f ||
          c->simulatePhysics || !c->keyframes.empty() || dataIdentity ||
          !c->formationFile.empty();
        if (!edited) continue;
        UniverseOverride ov;
        ov.index              = c->uniIndex;
        ov.position           = dvec3(c->position);
        ov.rotation           = c->rotationDeg;
        ov.name               = c->name;
        ov.member             = c->universeMember;
        ov.temperature        = c->temperature;
        ov.renderMode         = c->renderMode;
        ov.nebulaScatterScale = c->nebulaScatterScale;
        ov.particleSizeSpread = c->particleSizeSpread;
        ov.look               = c->renderedObject.look;
        ov.computeMethod      = static_cast<int>(c->computeMethod);
        ov.theta              = c->barnesHutTheta;
        ov.fullStars          = c->renderedObject.galaxyFullStars;
        ov.simulatePhysics    = c->simulatePhysics;
        ov.keyframes          = c->keyframes;
        // Respawned onto a formation file: that file IS its identity now.
        ov.formationFile      = c->formationFile;
        ov.count              = c->particleCount();
        ov.scale              = c->scale;
        if (dataIdentity) {
          ensureDataDir();
          std::string rel = dataDirName + "/u" + std::to_string(r) + "_g"
                          + std::to_string(c->uniIndex) + ".pcl";
          if (ProjectSerializer::SaveCloudParticles(sidecarFull(rel),
                                                    c->renderedObject.particles()))
            ov.dataFile = rel;
        }
        rec.overrides.push_back(ov);
      }
      for (int i = 0; i < (int)baseline.size(); ++i) {
        if (present[i]) continue;
        UniverseOverride ov;
        ov.index   = i;
        ov.deleted = true;
        rec.overrides.push_back(ov);
      }
    }
    const SceneSettings s = readSettingsFromRenderer();
    // Fold the runtime edit list back into the records they belong to, so a
    // moved planet is still where the user put it next time.
    for (auto& r : universeRecords) r.bodyEdits.clear();
    for (const auto& e : universeBodyEdits) {
      if (e.rec < 0 || e.rec >= (int)universeRecords.size() || (!e.moved && !e.renamed && !e.deleted && !(e.size > 0.0f))) continue;
      UniverseBodyEdit be;
      be.galaxy = e.gal; be.key = e.key; be.origin = e.origin; be.offset = e.offset; be.moved = e.moved;
      be.deleted = e.deleted; be.size = e.size;
      be.renamed = e.renamed; be.name = e.name; be.description = e.description;
      be.kind = e.kind; be.radius = e.radius; be.seenOrigin = e.seenOrigin; be.seenOffset = e.seenOffset;
      universeRecords[e.rec].bodyEdits.push_back(be);
    }
    ProjectSerializer::Save(path, physicsObjects, currentGrid, cloudDatas, s,
                            std::string(renderer.projectNameBuf),
                            std::string(renderer.projectImageBuf),
                            universeRecords);
    std::strncpy(renderer.projectFileBuf, path.c_str(),
                 sizeof(renderer.projectFileBuf) - 1);
    renderer.projectFileBuf[sizeof(renderer.projectFileBuf) - 1] = '\0';
  };

  auto applyProjectMeta = [&](const ProjectData& d, const std::string& path) {
    std::string name = d.projectName;
    if (name.empty()) {
      name = std::filesystem::path(path).stem().string();
      if (name.empty()) name = "Untitled";
    }
    std::strncpy(renderer.projectNameBuf, name.c_str(),
                 sizeof(renderer.projectNameBuf) - 1);
    renderer.projectNameBuf[sizeof(renderer.projectNameBuf) - 1] = '\0';
    std::strncpy(renderer.projectImageBuf, d.imagePath.c_str(),
                 sizeof(renderer.projectImageBuf) - 1);
    renderer.projectImageBuf[sizeof(renderer.projectImageBuf) - 1] = '\0';
    std::strncpy(renderer.projectFileBuf, path.c_str(),
                 sizeof(renderer.projectFileBuf) - 1);
    renderer.projectFileBuf[sizeof(renderer.projectFileBuf) - 1] = '\0';
    renderer.projectSaveAsBuf[0] = '\0';
  };

  // Rebuild saved universes: adopt the file's records, regenerate each from
  // its seed and re-apply the sparse overrides (spawnUniverseRecord does both).
  auto applyLoadedUniverses = [&](const ProjectData& data, const std::string& projPath) {
    universeRecords = data.universes;
    // Records hold their own edits; the runtime keeps one flat list.
    universeBodyEdits.clear();
    for (int r = 0; r < (int)universeRecords.size(); ++r)
      for (const auto& be : universeRecords[r].bodyEdits)
      {
        UniBodyEdit e{r, be.galaxy, be.key, be.origin, be.offset, be.moved};
        e.deleted = be.deleted; e.size = be.size;
        e.renamed = be.renamed; e.name = be.name; e.description = be.description;
        e.kind = be.kind; e.radius = be.radius; e.seenOrigin = be.seenOrigin; e.seenOffset = be.seenOffset;
        universeBodyEdits.push_back(e);
      }
    std::string baseDir = std::filesystem::path(projPath).parent_path().string();
    for (int r = 0; r < (int)universeRecords.size(); ++r)
      spawnUniverseRecord(universeRecords[r], r, baseDir);
  };

  cb.loadProject = [&](const std::string& path) {
    PerfCpu perfScope("job: load project (whole)");
    ProjectData data = ProjectSerializer::Load(path);
    renderer.showLegacyUnitsWarning = data.legacyUnits;
    renderer.ClearReferenceFrame();
    currentGrid = data.grid;
    buildScene(data, physicsObjects, lineObjects, grid, clouds,
               std::filesystem::path(path).parent_path().string());
    applyLoadedUniverses(data, path);
    applySettingsToRenderer(data.settings);
    applyProjectMeta(data, path);
    renderer.gridForm.visible  = currentGrid.visible;
    renderer.gridForm.cellSize = currentGrid.cellSize;
    renderer.gridForm.radius   = currentGrid.radius;
    renderer.gridForm.showX   = currentGrid.showX;
    renderer.gridForm.showY   = currentGrid.showY;
    renderer.gridForm.showZ   = currentGrid.showZ;
    renderer.gridForm.adaptive = currentGrid.adaptive;
    history.Reset("Opened " + std::string(renderer.projectNameBuf));
  };

  cb.newProject = [&]() {
    ProjectData data;  // defaults: no objects, no clouds, default grid/settings
    renderer.ClearReferenceFrame();
    renderer.showLegacyUnitsWarning = false;
    currentGrid = data.grid;
    buildScene(data, physicsObjects, lineObjects, grid, clouds);
    universeRecords.clear();
    applySettingsToRenderer(data.settings);
    applyProjectMeta(data, "");
    renderer.gridForm.visible  = currentGrid.visible;
    renderer.gridForm.cellSize = currentGrid.cellSize;
    renderer.gridForm.radius   = currentGrid.radius;
    renderer.gridForm.showX   = currentGrid.showX;
    renderer.gridForm.showY   = currentGrid.showY;
    renderer.gridForm.showZ   = currentGrid.showZ;
    renderer.gridForm.adaptive = currentGrid.adaptive;
    history.Reset("New project");
  };

  // ── Startup modal loop ────────────────────────────────────────────────────
  // No blocking chooser any more: the last world opened loads straight away and
  // runs behind the launch menu (Renderer::DrawLaunchMenu). Two black frames
  // that say "Loading" first, since the load blocks.
  bool launchWanted = false;
  if (renderer.showStartupModal) {
    renderer.showStartupModal = false;
    for (int i = 0; i < 2; ++i) {
      if (!renderer.BeginFrame()) continue;
      renderer.DrawLoadingScreen();
      renderer.EndFrame();
    }
    const std::string last = renderer.MostRecentProject();
    if (!last.empty()) {
      std::strncpy(renderer.startupLoadPath, last.c_str(), sizeof(renderer.startupLoadPath) - 1);
      renderer.startupLoadPath[sizeof(renderer.startupLoadPath) - 1] = '\0';
      renderer.startupChoice = Renderer::StartupChoice::Load;
      launchWanted = true;
    } else {
      renderer.startupChoice = Renderer::StartupChoice::Empty;
    }
  }

  // Act on startup choice
  {
    using SC = Renderer::StartupChoice;
    if (renderer.startupChoice == SC::Template) {
      // --template flag: load the Milky Way project like any other project
      // PROJECT=<path> overrides the template — used by the harness to load a
      // specific project without changing the default.
      const char* pe = std::getenv("PROJECT");
      const std::string tmplPath = pe ? std::string(pe) : std::string("projects/milky_way.json");
      PerfCpu perfScope("job: load project (whole)");
      ProjectData tmpl = [&]{ PerfCpu p2("job: project file parse"); return ProjectSerializer::Load(tmplPath); }();
      if (tmpl.objects.empty())
        std::cerr << "[main] Template project missing or broken "
                     "(" << tmplPath << ") — starting empty.\n";
      currentGrid = tmpl.grid;
      { PerfCpu p2("job: build scene (objects, clouds, textures)");
        buildScene(tmpl, physicsObjects, lineObjects, grid, clouds,
                   std::filesystem::path(tmplPath).parent_path().string()); }
      { PerfCpu p2("job: spawn universes"); applyLoadedUniverses(tmpl, tmplPath); }
      applySettingsToRenderer(tmpl.settings);
      applyProjectMeta(tmpl, tmplPath);
    } else if (renderer.startupChoice == SC::Load) {
      std::string loadPath(renderer.startupLoadPath);
      ProjectData data = ProjectSerializer::Load(loadPath);
      renderer.showLegacyUnitsWarning = data.legacyUnits;
      currentGrid = data.grid;
      buildScene(data, physicsObjects, lineObjects, grid, clouds,
                 std::filesystem::path(loadPath).parent_path().string());
      applyLoadedUniverses(data, loadPath);
      applySettingsToRenderer(data.settings);
      applyProjectMeta(data, loadPath);
      // Opening a project from the menu lands in exploration; Creative is one
      // key or the Esc menu away. (A new empty project stays in Creative: there
      // is nothing in it to explore yet.)
      renderer.EnterExploration(true);
      if (launchWanted) {
        renderer.launchLoadedFile = loadPath;
        renderer.SortProjectsByRecent();
        renderer.launchSel  = 0;
        for (int i = 0; i < (int)renderer.projectList.size(); ++i)
          if (renderer.projectList[i].file == loadPath) renderer.launchSel = i;
        renderer.launchMenu = true;
        renderer.launchAnimPending = true;      // started once the scene scale is known
        renderer.BeginSceneWarmup(true);
      }
    } else {
      // SC::Empty → create grid with defaults
      grid.emplace(currentGrid.cellSize, currentGrid.radius,
                   currentGrid.showX, currentGrid.showY, currentGrid.showZ);
    }
    // Sync renderer's gridForm with current grid settings
    renderer.gridForm.visible  = currentGrid.visible;
    renderer.gridForm.cellSize = currentGrid.cellSize;
    renderer.gridForm.radius   = currentGrid.radius;
    renderer.gridForm.showX   = currentGrid.showX;
    renderer.gridForm.showY   = currentGrid.showY;
    renderer.gridForm.showZ   = currentGrid.showZ;
    renderer.gridForm.adaptive = currentGrid.adaptive;
  }

  // ── Main game loop ─────────────────────────────────────────────────────────
  history.Reset("Opened " + std::string(renderer.projectNameBuf));
  if (!compareMode && audio::Init()) std::atexit(audio::Shutdown);   // the music starts once the world is loaded
  while (true) {
    if (!renderer.BeginFrame()) continue;
    if (!compareMode) history.BeginFrame();      // before anything acts on this frame's input

    // Set primary view based on which view is "main"
    // cinematicFullscreen=false → viewport fullscreen, Cinematic View in the PiP
    // cinematicFullscreen=true  → Cinematic View fullscreen, viewport in the PiP
    renderer.SetPassView(renderer.cinematicFullscreen);

    // In editor viewport mode, redirect all primary drawing into the viewport FBO.
    // Must happen before any draw calls so every object ends up in the FBO.
    // Regenerate sphere meshes when the size-exaggeration toggle changes
    if (renderer.sizesDirty) {
      for (auto& obj : physicsObjects) {
        if (obj.inertSlot()) continue;
        if (obj.renderedObject.isFreeMesh())
          obj.renderedObject.SetFreeMeshRadius(obj.visualRadius * renderer.activeSizeExag());
        else
          obj.renderedObject.GenerateMeshSphere(
            obj.visualRadius * renderer.activeSizeExag(), 32, 32);
      }
      renderer.sizesDirty = false;
      renderer.SetRtMaxSteps(renderer.GetRtMaxSteps());  // marks RT dirty
    }

    // Keep the RT planet texture array in sync (no-op unless textures changed).
    // Must run before BindViewportFBO — it binds its own FBOs while blitting.
    // The simulation gets a share of each frame, not the whole of it
    // (CloudObject::PaceSim). Not in a recording or a capture, where a frame
    // of video is a set number of steps whatever it costs.
    renderer.NoteCameraMotion();
    {
      // A galaxy's stars are made on another thread before it turns real
      // (CloudObject::GalaxyPrepReady). Not in a capture or a recording, where
      // which frame a galaxy turns real on should not depend on timing.
      static const int prepEnv = []{ const char* e = std::getenv("GALAXY_PREP"); return e ? std::atoi(e) : -1; }();
      CloudObject::sGalaxyPrepAsync = prepEnv >= 0 ? prepEnv != 0
                                    : (!compareMode && !renderer.IsRecording() && !renderer.ExploreRecording());
      // Cards of galaxies out of view, made ahead while the camera is still
      // (Renderer::GalaxyCardState): not in a capture or a recording either.
      // Each is its galaxy made real for a frame and a stand-in again, begun
      // at the lowest detail, so it moves what the frames before a capture
      // leave behind. CARD_AHEAD=<0|1>.
      static const int aheadEnv = []{ const char* e = std::getenv("CARD_AHEAD"); return e ? std::atoi(e) : -1; }();
      renderer.cardAhead = aheadEnv >= 0 ? aheadEnv != 0
                         : (!compareMode && !renderer.IsRecording() && !renderer.ExploreRecording());
    }
    {
      static const bool paceEnv = std::getenv("SIM_BUDGET") != nullptr;
      // How many steps this frame takes. None while a recording's frame is
      // being put together across strips.
      if (renderer.IsRecording() && renderer.recFrameActive) renderer.framesThisTick = 0;
      else                                                   renderer.ComputeFrameAdvance();
      const int  wanted = renderer.framesThisTick;
      const bool allow  = (!compareMode || paceEnv) && !renderer.IsRecording() && !renderer.ExploreRecording();
      // A collision has a smoother clock of its own, which may ask for one more.
      const int  paced  = CloudObject::PaceSim(clouds, renderer, collision::Pace(physicsObjects, clouds, renderer, wanted), allow);
      if (paced != wanted) {
        renderer.simClockYears -= (renderer.playingForward ? 1.0 : -1.0) * (double)(wanted - paced)
                                * units::kDtYears * (double)renderer.simSpeed;
        renderer.framesThisTick     = paced;
        renderer.framesPerTickExact = (float)paced;
      }
      if (!renderer.paused && renderer.framesThisTick > 0)
        for (const auto& c : clouds)
          if (c && c->simulatePhysics && !c->dynRigid && !c->dynStill) { renderer.NoteSceneStepped(); break; }
    }
    PerfMark("a: begin frame");
    renderer.UpdateProceduralSurfaces(physicsObjects);   // before the RT arrays: they pack what this bakes
    renderer.UpdateRtPlanetTextures(physicsObjects);

    // ── Keyframed cameras: pose them BEFORE anything is drawn ─────────────
    // This used to run after the planets had already been rendered (their draw
    // is inside PhysicsObject::Update), so every keyframed frame drew the scene
    // from the PREVIOUS frame's camera and the PiP from the new one — planets
    // looked like they teleported on playback while manual flight, applied at
    // the END of the frame in UpdateInputs, was smooth. Same evaluator, moved
    // to where the camera has to be right for the whole frame.
    // Only when the playhead moved: a still playhead leaves the freecam free to
    // fly, so a key can be re-posed and captured over.
    renderer.frameCamKeyed = false;
    if ((!renderer.paused || renderer.playheadMoved) && !renderer.cameraKeyframes.empty() &&
        !(renderer.exploring() && (renderer.exploreTripActive() || renderer.LaunchBusy()))) {
      // Sample the camera at the CONTINUOUS (sub-frame) playhead so a fast
      // playback interpolates the Hermite path smoothly instead of hopping whole
      // frames — the hop is a large visual step at extreme zoom.
      const double kfFrame = renderer.continuousPlayhead;
      const auto& kfs = renderer.cameraKeyframes;
      // Only drive the camera inside the keyframed range: outside it the
      // freecam stays free, so you can fly to the next shot before capturing.
      if (kfFrame >= (double)kfs.front().frame && kfFrame <= (double)kfs.back().frame) {
        renderer.PoseKeyedCamera(physicsObjects, clouds, kfFrame, false);
      }
    }
    if (!renderer.paused || renderer.playheadMoved)
      renderer.UpdateSceneCameraKeyframes(renderer.timelinePlayhead, physicsObjects, clouds);

    // ── Live raster black-hole lensing: pick the dominant on-screen hole, bake
    // its far-field cube once, and hand the framing to the renderer (which lenses
    // in CineResolveIfActive). Gated on the hole being big enough to resolve, so a
    // tiny/far hole (e.g. Sgr A* across the galaxy) costs nothing and the frame is
    // byte-identical to lensing off.
    // Compute the lens framing for WHATEVER camera is current (main viewport, or a
    // record camera). Recording swaps in a different camera, so this must be re-run for
    // it — otherwise the cull/slab/screen math uses the main camera and the recording
    // drops the front matter and looks wrong. renderH drives the sub-pixel resolve gate.
    // allSky: every hole worth bending for, whichever way the camera looks
    // (the sky picture's tiles look in directions of their own).
    auto computeLensFraming = [&](int renderH, bool allSky = false){
      gLfCount  = 0;
      gLfNearestAll = 0.0; gLfAllKey = 0.0;
      static const bool lensOff = std::getenv("LENS_OFF") != nullptr;   // harness A/B gate
      if (lensOff) return;
      if (!(renderer.lensingEnabled && renderer.realisticRasterView)) return;
      constexpr double kPI = 3.14159265358979323846;
      const dvec3 camPos{ gCamAnchor[0] - renderer.cameraTranslate[0],
                          gCamAnchor[1] - renderer.cameraTranslate[1],
                          gCamAnchor[2] - renderer.cameraTranslate[2] };
      const vec3 fwd = renderer.CameraForward();
      const double pxPerRad = (double)std::max(1, renderH) /
                              std::max(1e-3, (double)renderer.zoom * kPI / 180.0);
      std::vector<std::pair<double,int>> holes;   // (shadow angle, physicsObjects index)
      for (int i = 0; i < (int)physicsObjects.size(); ++i) {
        if (physicsObjects[i].shaderType != ObjectType::BlackHole) continue;
        physicsObjects[i].renderedObject.lensMeshScale = 1.0f;
        // Where the hole IS: its frame origin differenced first, its exact
        // place inside the frame added after. "Bring to me" puts a body's
        // place in that offset, and the lens used to ignore it.
        const dvec3 bh = physicsObjects[i].data.position;
        const dvec3 bo = physicsObjects[i].localOffset;
        const double dx = (bh.x - camPos.x) + bo.x, dy = (bh.y - camPos.y) + bo.y, dz = (bh.z - camPos.z) + bo.z;
        const double D  = std::sqrt(dx*dx + dy*dy + dz*dz);
        if (D < 1e-9) continue;
        const double th = std::asin(std::min(1.0,
            2.6 * (double)physicsObjects[i].schwarzschildRadius / D));
        // Activate on the EFFECT size, not the shadow size. The lens's reach is
        // the Einstein angle (~sqrt(2 Rs / D)), which for a heavy hole is tens
        // of pixels while the shadow is still sub-pixel — gating on the shadow
        // switched the whole frame from "untouched" to "visibly rearranged" in
        // one step (the jump: band dimmed into the arches, clouds stretched).
        // Opening at thE ~ 3/4 px means the largest displacement is sub-pixel
        // at the moment of activation and grows continuously from there.
        const double thE = std::sqrt(2.0 * (double)physicsObjects[i].schwarzschildRadius /
                                     std::max(D, 1e-12));
        if (2.0 * th * pxPerRad < 2.0 && thE * pxPerRad < 0.75) continue;
        if (gLfNearestAll <= 0.0 || D < gLfNearestAll) gLfNearestAll = D;
        gLfAllKey += (bh.x + bo.x) + 1.7 * (bh.y + bo.y) + 2.3 * (bh.z + bo.z)
                   + 1e3 * (double)physicsObjects[i].schwarzschildRadius + 0.37 * (double)(i + 1);
        const double cosang = (dx*fwd.x + dy*fwd.y + dz*fwd.z) / D;
        const double halfCone = std::min(3.0, (double)renderer.zoom * 0.5 * 1.9 * kPI/180.0 + 12.0*th);
        if (!allSky && cosang < std::cos(halfCone)) continue;
        holes.emplace_back(th, i);
      }
      std::sort(holes.begin(), holes.end(),
                [](const auto& a, const auto& b){ return a.first > b.first; });
      if ((int)holes.size() > Renderer::kLensMaxHoles) holes.resize(Renderer::kLensMaxHoles);
      if (holes.empty()) return;

      // ── Forward lens ───────────────────────────────────────────────────────
      // Everything the per-source map needs, and nothing about the scene. Note
      // what is NOT here: no dominant cloud, no disc plane, no split distance.
      // That absence is the point — it is why a sphere, a disc seen face-on, two
      // colliding galaxies and empty space all behave the same.
      {
        renderer.EnsureLensLut();
        const double* RV = gViewRotD;
        gLfCount = (int)holes.size();
        for (int k = 0; k < gLfCount; ++k) {
          const auto&  po = physicsObjects[holes[(size_t)k].second];
          const dvec3  bh = po.data.position;
          const dvec3  bo = po.localOffset;
          const double dx = (bh.x - camPos.x) + bo.x, dy = (bh.y - camPos.y) + bo.y, dz = (bh.z - camPos.z) + bo.z;
          const double D  = std::sqrt(dx*dx + dy*dy + dz*dz);
          gLfHoleRelD[k][0] = dx; gLfHoleRelD[k][1] = dy; gLfHoleRelD[k][2] = dz;
          const double nx = dx / D, ny = dy / D, nz = dz / D;
          gLfHoleDirW[k*3+0] = (float)nx; gLfHoleDirW[k*3+1] = (float)ny; gLfHoleDirW[k*3+2] = (float)nz;
          gLfHoleDirV[k*3+0] = (float)(RV[0]*nx + RV[1]*ny + RV[2]*nz);
          gLfHoleDirV[k*3+1] = (float)(RV[3]*nx + RV[4]*ny + RV[5]*nz);
          gLfHoleDirV[k*3+2] = (float)(RV[6]*nx + RV[7]*ny + RV[8]*nz);
          gLfHoleDist[k]     = (float)D;
          gLfHoleRs[k]       = po.schwarzschildRadius;
          // Draw this hole's silhouette at the photon-capture radius. Light can
          // reach us from anywhere outside 2.598 rs and from nowhere inside it,
          // so that circle IS the shadow; drawing only the horizon left a ring
          // of plain background around it.
          {
            RenderedObject& ro = physicsObjects[holes[(size_t)k].second].renderedObject;
            const float vr = physicsObjects[holes[(size_t)k].second].visualRadius;
            ro.lensMeshScale = (vr > 1e-9f)
                             ? (2.598f * po.schwarzschildRadius / vr) : 1.0f;
          }
        }
        // LF_HOLEPOS=1: print where the LENS thinks each hole is, in pixels.
        // Ground truth for "are the arcs concentric with the drawn shadow" —
        // pixel-hunting the dark blob is unreliable once dust intrudes on it.
        if (std::getenv("LF_HOLEPOS")) {
          const float fyv = (float)(1.0 / std::tan((double)renderer.zoom * 0.5 * kPI / 180.0));
          for (int k = 0; k < gLfCount; ++k) {
            const float dvx = gLfHoleDirV[k*3+0], dvy = gLfHoleDirV[k*3+1], dvz = gLfHoleDirV[k*3+2];
            const float sx = (dvx / -dvz) * fyv, sy = (dvy / -dvz) * fyv;   // aspect-corrected NDC
            std::printf("[HOLEPOS] hole %d  screenS=(%.4f, %.4f)  dist=%.3f rs=%.4f\n",
                        k, sx, sy, gLfHoleDist[k], gLfHoleRs[k]);
            std::fflush(stdout);
          }
        }
        gLfPxPerRad = (float)pxPerRad;
        gLfFy       = (float)(1.0 / std::tan((double)renderer.zoom * 0.5 * kPI / 180.0));
        gLfMaxMu    = renderer.lensMaxStretch;
        if (const char* e = std::getenv("LF_MAXMU")) gLfMaxMu = (float)std::atof(e);
        gLfMaxSprite = renderer.lensMaxSprite;
        // The lens look is held to supersampling 1 at any render size (see
        // lfTune in cloudVert.glsl): at 1.5 with a high stretch the arcs tangle.
        gLfTuneScale = 1.0f;
        if (const char* e = std::getenv("LF_TUNE")) gLfTuneScale = (float)std::atof(e);
        if (const char* e = std::getenv("LF_MAXSPRITE")) gLfMaxSprite = (float)std::atof(e);
        gLfHazeArc = renderer.lensHazeArc;
        if (const char* e = std::getenv("LF_HAZEARC")) gLfHazeArc = (float)std::atof(e);
        // One extra pass per hole draws that hole's SECONDARY image (the arc
        // inside the Einstein ring). It is not a second model — the same map,
        // the same sprites, a different root of the same equation — and the two
        // images never share a pixel, so the multiplicative dust stays correct.
      }
    };
    PerfMark("b: surfaces, keyframes, misc");
    renderer.lensFrameFn = [&computeLensFraming](int h, bool all) { computeLensFraming(h, all); };
    computeLensFraming(renderer.GetFbHeight());

    renderer.BindViewportFBO();
    PerfMark("c: bind + clear scene target");

    // Spheremap background — drawn first, depth writes off (rasterized view only)
    renderer.skyKeepPass = true;      // the main live view: its deep sky may be kept between frames
    renderer.DrawSkybox(skybox);
    renderer.skyKeepPass = false;

    // Ghost-drag: confirm placement on click
    if (renderer.UpdateGhostDrag(renderer.spawnForm)) {
      cb.spawnPhysicsObject(renderer.spawnForm);
    }

    rings::Step(physicsObjects, units::kDtYears * (double)renderer.simSpeed, renderer.paused);
    collision::gHotSqueeze = 1.0f - renderer.hotMatterRange;
    collision::Dress(physicsObjects, renderer.simClockYears, std::exp2(renderer.hotMatterStops));
    // Collect star positions + blackbody colours for planet lighting
    std::vector<vec3> starPositions;
    std::vector<vec3> starColors;
    std::vector<float> starRadii;
    static unsigned hostTick = 0; ++hostTick;
    PerfMark("d0: skybox, ghost");
    renderer.hostedStars.clear();
    unsigned hostSlot = 0;
    for (auto& obj : physicsObjects) {
      if (obj.inertSlot()) continue;
      if (obj.shaderType == ObjectType::Star) {
        // The cloud a star sits in sets how its light falls with distance, so
        // it and that cloud's own stars follow one rule. Looked up now and then.
        RenderedObject& sro = obj.renderedObject;
        if (((hostTick + hostSlot++) & 31u) == 0 || sro.hostCloud >= (int)clouds.size()) {
          sro.hostCloud = -1;
          double best = 1e300;
          for (int ci = 0; ci < (int)clouds.size(); ++ci) {
            const CloudObject* c = clouds[ci].get();
            if (!c || c->uniClusterGal >= 0) continue;
            const RenderedObject& cro = c->renderedObject;
            const double rb = (cro.isGalaxy && cro.galaxyDesc.radius > 0.0f) ? (double)cro.galaxyDesc.radius
                                                                             : 3.0 * (double)cro.rmsRadius();
            if (!(rb > 0.0) || rb >= best) continue;
            const double dx = obj.data.position.x - c->position.x, dy = obj.data.position.y - c->position.y,
                         dz = obj.data.position.z - c->position.z;
            if (dx*dx + dy*dy + dz*dz <= rb * rb) { best = rb; sro.hostCloud = ci; }
          }
        }
        const CloudObject* host = (sro.hostCloud >= 0) ? clouds[sro.hostCloud].get() : nullptr;
        if (host && !(renderer.LookValue(host->renderedObject, CloudLook::Depth) > 0.0f)) host = nullptr;
        sro.hostedByCloud = (host != nullptr);
        if (host)
          renderer.hostedStars[&host->renderedObject].push_back(
              {obj.data.position, obj.localOffset, sro.sphereRadius(), obj.temperature});
        // Camera-relative (matches the camera-relative vertex positions)
        starPositions.push_back(vec3{
          (float)((obj.data.position.x - gCamAnchor[0]) + renderer.cameraTranslate[0] + obj.localOffset.x),
          (float)((obj.data.position.y - gCamAnchor[1]) + renderer.cameraTranslate[1] + obj.localOffset.y),
          (float)((obj.data.position.z - gCamAnchor[2]) + renderer.cameraTranslate[2] + obj.localOffset.z)});
        // Basic blackbody approximation for the light colour
        float t = obj.temperature;
        float r, g, b;
        if (t <= 6600.f) {
          r = 1.0f;
          g = std::max(0.0f, std::min(1.0f, (0.39008157876901960784f * std::log(t/100.f) - 0.63184144378862745098f)));
          b = (t <= 1900.f) ? 0.0f
            : std::max(0.0f, std::min(1.0f, (0.54320678911019607843f * std::log(t/100.f - 10.f) - 1.19625408914f)));
        } else {
          r = std::max(0.0f, std::min(1.0f, (329.698727446f * std::pow(t/100.f - 60.f, -0.1332047592f)) / 255.f));
          g = std::max(0.0f, std::min(1.0f, (288.1221695283f * std::pow(t/100.f - 60.f, -0.0755148492f)) / 255.f));
          b = 1.0f;
        }
        starColors.push_back(vec3{r, g, b});
        starRadii.push_back(sro.sphereRadius());
      }
    }
    // Planets coming apart shine by their heat: for the bodies round them, a star.
    int glowLight = -1;
    for (auto& obj : physicsObjects) {
      dvec3 off; vec3 col;
      if (obj.renderedObject.collisionPart != 0 || !collision::Glow(obj, off, col)) continue;
      glowLight = (int)starPositions.size();
      starPositions.push_back(vec3{
        (float)((obj.data.position.x - gCamAnchor[0]) + renderer.cameraTranslate[0] + off.x),
        (float)((obj.data.position.y - gCamAnchor[1]) + renderer.cameraTranslate[1] + off.y),
        (float)((obj.data.position.z - gCamAnchor[2]) + renderer.cameraTranslate[2] + off.z)});
      col = col * std::exp2(renderer.hotMatterStops);
      starColors.push_back(col);
      starRadii.push_back(0.0f);
    }
    // An impact's fireball lights the planet it is on too, and everything round it.
    for (auto& obj : physicsObjects) {
      const vec3 c = obj.impactLightCol;
      if (obj.inertSlot() || !(c.x + c.y + c.z > 0.0f)) continue;
      const dvec3 off = obj.impactLightOff;
      starPositions.push_back(vec3{
        (float)((obj.data.position.x - gCamAnchor[0]) + renderer.cameraTranslate[0] + obj.localOffset.x + off.x),
        (float)((obj.data.position.y - gCamAnchor[1]) + renderer.cameraTranslate[1] + obj.localOffset.y + off.y),
        (float)((obj.data.position.z - gCamAnchor[2]) + renderer.cameraTranslate[2] + obj.localOffset.z + off.z)});
      starColors.push_back(c * std::exp2(renderer.hotMatterStops));
      starRadii.push_back(0.0f);
    }
    // What may cast a shadow on another body: planets and small bodies, camera-relative.
    static std::vector<vec4> casters; static std::vector<const PhysicsObject*> casterOf;
    casters.clear(); casterOf.clear();
    for (auto& obj : physicsObjects) {
      if (obj.inertSlot() || !(obj.shaderType == ObjectType::Planet || obj.shaderType == ObjectType::SmallBody)) continue;
      casters.push_back(vec4{(float)((obj.data.position.x - gCamAnchor[0]) + renderer.cameraTranslate[0] + obj.localOffset.x),
                             (float)((obj.data.position.y - gCamAnchor[1]) + renderer.cameraTranslate[1] + obj.localOffset.y),
                             (float)((obj.data.position.z - gCamAnchor[2]) + renderer.cameraTranslate[2] + obj.localOffset.z),
                             obj.renderedObject.sphereRadius()});
      casterOf.push_back(&obj);
    }
    PerfMark("d1: star list");
    // Upload to all lit surfaces (planets AND free models use the same shader)
    for (auto& obj : physicsObjects) {
      if (obj.inertSlot()) continue;
      bool litSurface = (obj.shaderType == ObjectType::Planet ||
                         obj.shaderType == ObjectType::FreeModel ||
                         obj.shaderType == ObjectType::SmallBody);
      // A body that is a dot, or off screen, is not shaded: its lights are
      // not worked out. Exploration only, where one camera draws the frame.
      if (litSurface && renderer.exploring() &&
          renderer.BodyOutOfView(obj.renderedObject, 12.0 * (double)obj.renderedObject.sphereRadius(), 0.36f)) litSurface = false;
      if (litSurface && !starPositions.empty()) {
        // Each body gets only the stars that actually light IT: at most the
        // eight strongest by 1/d^2, and none under a ten-thousandth of the
        // strongest. Handing every star to every body was harmless while a
        // project had one sun. A universe adds stars billions of light-years
        // away, and the shaders do not all weigh a light by its distance: the
        // day/night line, the ambient fill and the whole atmosphere go by a
        // star's DIRECTION alone. So a far star behind a planet turned its
        // night side into day (Saturn with no shadow, Earth's air lit all
        // round), and a system past the eighth star in the list got no sun.
        static std::vector<vec3> litPos, litCol;
        static std::vector<std::pair<float, int>> ranked;
        const float ox = (float)((obj.data.position.x - gCamAnchor[0]) + renderer.cameraTranslate[0] + obj.localOffset.x);
        const float oy = (float)((obj.data.position.y - gCamAnchor[1]) + renderer.cameraTranslate[1] + obj.localOffset.y);
        const float oz = (float)((obj.data.position.z - gCamAnchor[2]) + renderer.cameraTranslate[2] + obj.localOffset.z);
        // Only the eight strongest are ever taken, so only they are kept in
        // order: sorting every star of the scene for every lit body was a
        // millisecond a frame once a project held a few hundred stars.
        ranked.clear();
        for (int i = 0; i < (int)starPositions.size(); ++i) {
          if (i == glowLight && obj.renderedObject.collisionPart >= 0) continue;     // not its own light
          const float dx = starPositions[i].x - ox, dy = starPositions[i].y - oy, dz = starPositions[i].z - oz;
          const float w = std::max({starColors[i].x, starColors[i].y, starColors[i].z}) / std::max(dx * dx + dy * dy + dz * dz, 1e-30f);
          if (ranked.size() >= 8 && !(w > ranked.back().first)) continue;
          size_t at = ranked.size();
          while (at > 0 && w > ranked[at - 1].first) --at;
          ranked.insert(ranked.begin() + (std::ptrdiff_t)at, {w, i});
          if (ranked.size() > 8) ranked.pop_back();
        }
        litPos.clear(); litCol.clear();
        // Shadows from other bodies, for the first (strongest) light only, and
        // only those that can fall on this body and be seen: in front of it
        // toward the light, near enough to the line that their penumbra
        // reaches it, covering a visible share of the light, and over half a
        // pixel across where they fall.
        obj.renderedObject.litOcc.clear();
        obj.renderedObject.litSunR = 0.0f;
        if (!ranked.empty() && obj.shaderType != ObjectType::Star) {
          const int li = ranked.front().second;
          const float Rl = li < (int)starRadii.size() ? starRadii[li] : 0.0f;
          const double lx = starPositions[li].x - ox, ly = starPositions[li].y - oy, lz = starPositions[li].z - oz;
          const double D = std::sqrt(lx * lx + ly * ly + lz * lz);
          const double Rb = obj.renderedObject.sphereRadius();
          if (D > 0.0 && Rb > 0.0) {
            const double ux = lx / D, uy = ly / D, uz = lz / D, aS = std::max((double)Rl / D, 1e-9);
            static std::vector<std::pair<double, vec4>> found; found.clear();
            for (size_t c = 0; c < casters.size(); ++c) {
              if (casterOf[c] == &obj) continue;
              const double cx = casters[c].x - ox, cy = casters[c].y - oy, cz = casters[c].z - oz, Ro = casters[c].w;
              const double t = cx * ux + cy * uy + cz * uz;
              if (t <= Rb || t >= D) continue;                                      // not between it and the light
              const double px = cx - ux * t, py = cy - uy * t, pz = cz - uz * t;
              const double perp = std::sqrt(px * px + py * py + pz * pz);
              const double spot = Ro + t * aS;                                      // the penumbra's radius where it falls
              if (perp > Rb + spot) continue;                                       // misses it
              const double aO = Ro / t;
              if (std::min(1.0, aO * aO / (aS * aS)) < 1e-3) continue;              // hardly dims the light
              if (renderer.BodyOutOfView(obj.renderedObject, std::min(spot, Rb), 0.5f)) continue;
              found.push_back({std::min(1.0, aO * aO / (aS * aS)) / (1.0 + perp / Rb), casters[c]});
            }
            std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
            for (size_t k = 0; k < found.size() && k < 4; ++k) obj.renderedObject.litOcc.push_back(found[k].second);
            obj.renderedObject.litSunR = Rl;
          }
        }
        for (const auto& r : ranked) {
          if (litPos.size() >= 8 || r.first < ranked.front().first * 1e-4f) break;
          litPos.push_back(starPositions[r.second]);
          litCol.push_back(starColors[r.second]);
        }
        obj.renderedObject.uploadStarLighting(litPos, litCol);
        if (obj.shaderType == ObjectType::Planet && obj.atmosphereEnabled) {
          obj.EnsureAtmosphere();
          obj.atmosphereObject.uploadStarLighting(litPos, litCol);
        }
        if (obj.shaderType == ObjectType::Planet && obj.hasVisibleRings()) {
          obj.EnsureRingMesh();
          obj.ringMesh.uploadStarLighting(litPos, litCol);
        }
      }
      if (obj.shaderType == ObjectType::Star) {
        obj.renderedObject.uploadTemperature(obj.temperature);
      }
    }

    PerfMark("d2: lights per body");
    // Freeze simulation while a recording frame is being assembled across strips
    bool recOverridePause = renderer.IsRecording() && renderer.recFrameActive;
    bool savedPaused = renderer.paused;
    if (recOverridePause) renderer.paused = true;

    PerfMark("d: body loops before update");

    // Simulated clouds act back on the big bodies as one COM point mass each
    // (keyframed clouds stay inert).
    std::vector<PhysicsObjectStructure> cloudSources;
    for (auto& c : clouds) {
      if (!c->simulatePhysics) continue;
      // Centre of mass and mass in DOUBLE from the dynamics cache (the float
      // gravitySource COM quantised to 128 AU at galactic distance, and the
      // jitter went straight into the force direction on a body at the centre).
      if (c->dynMass > 0.0) {
        PhysicsObjectStructure src;
        src.position   = c->dynComWorld;
        src.mass       = c->dynMass;
        src.softRadius = (double)c->renderedObject.rmsRadius();
        src.haloVFlat  = c->renderedObject.haloVFlat;
        src.haloRCore  = c->renderedObject.haloRCore;
        src.haloCenter = c->position;
        cloudSources.push_back(src);
      }
    }

    // Harness gate: nudge the nearest generated body once, so the edit path
    // (detect the move, record it against the key, keep it across regeneration)
    // can be exercised without the GUI.
    if (std::getenv("UNIVERSE_MOVE")) {
      static int mvFrame = 0;
      if (++mvFrame == 6) {
        PhysicsObject* pick = nullptr; double best = 1e300;
        for (auto& o : physicsObjects) {
          if (!o.isUniverseSlot() || !o.uniActive) continue;
          const dvec3 t = o.truePosition();
          const double dx = (t.x - gCamAnchor[0]) + renderer.cameraTranslate[0];
          const double dy = (t.y - gCamAnchor[1]) + renderer.cameraTranslate[1];
          const double dz = (t.z - gCamAnchor[2]) + renderer.cameraTranslate[2];
          const double d = dx*dx + dy*dy + dz*dz;
          if (d < best) { best = d; pick = &o; }
        }
        if (pick) {
          pick->data.position.x += 12345.0;      // the user dragging it
          std::cerr << "[move] nudged " << pick->name << " key " << pick->uniContent
                    << " in galaxy " << pick->uniGalaxy << "\n";
        }
      }
    }

    // Hand the content pool to whichever galaxies are nearest. This must run
    // BEFORE the dynamics, the scene scale and the draw below, so a slot
    // assigned this frame gets a parent, can drive the clip planes, and is
    // drawn the same frame instead of a frame late.
    // Which galaxies have nothing to do this frame (see CloudSleep).
    {
      static const bool sleepOn = []{ const char* e = std::getenv("CLOUD_SLEEP"); const char* o = std::getenv("CLOUD_DRAW_SORT");
                                      return (!e || std::atoi(e) != 0) && !(o && std::atoi(o) == 0); }();
      if (renderer.UiPoked()) { gSleep.hold = 2; gSleep.gen = 0; gSleep.tried = 0; }
      bool ok = sleepOn && gSleep.hold <= 0 && renderer.FarCacheHolds(0);
      if (gSleep.hold > 0) --gSleep.hold;
      if (ok && (gSleep.tried != renderer.farCache[0].gen || gSleep.n != clouds.size()))
        BuildCloudSleep(gSleep, clouds, renderer, renderer.zoom,
                        renderer.viewportHeight() > 0 ? renderer.viewportHeight() : 1080);
      ok = ok && gSleep.gen != 0 && gSleep.gen == renderer.farCache[0].gen && gSleep.n == clouds.size();
      // A slice of them is looked at again each frame, so one that was changed
      // by something other than a click or a key is found within a few frames.
      if (ok) {
        auto still = [&](int i) {
          const CloudObject* c = (i >= 0 && i < (int)clouds.size()) ? clouds[(size_t)i].get() : nullptr;
          return c && c->renderedObject.farGen[0] == gSleep.gen && c->farUnchanged();
        };
        const size_t n = gSleep.asleep.size(), step = std::max<size_t>(32, n / 16);
        for (size_t k = 0; k < step && ok; ++k) ok = still(gSleep.asleep[gSleep.verify++ % n]);
        ok = ok && still(gSleep.tail);
        if (!ok) { gSleep.gen = 0; gSleep.tried = 0; }
      }
      gSleep.on = ok;
    }
    const CloudSleep* sleepSet = gSleep.on ? &gSleep : nullptr;
    UpdateUniverseContents(physicsObjects, lineObjects, clouds, universeRecords,
                           renderer.cameraTranslate, renderer.activeSizeExag(), renderer, sleepSet);
    PerfMark("e0: universe contents");
    UpdateUniverseClusters(renderer, clouds, universeRecords, renderer.cameraTranslate,
                           sleepSet ? &sleepSet->awake : nullptr);
    // (a cluster made just now is a new cloud: the list no longer fits, and the
    // loops below go back to all of them until it is made again)
    if (gSleep.on && gSleep.n != clouds.size()) gSleep.on = false;
    sleepSet = gSleep.on ? &gSleep : nullptr;

    // Multi-scale regimes (dynamics.h): who orbits whom, what the current step
    // can resolve, and the parents-first update order the analytic bodies need.
    static std::vector<int> objectOrder;
    PerfMark("e: universe contents + clusters");
    for (auto& o : physicsObjects) o.foldUserOffset();   // gravity reads origins: see foldUserOffset
    renderer.UpdatePlayHolds(physicsObjects, clouds);
    dyn::UpdateSceneDynamics(physicsObjects, clouds, renderer, objectOrder);

    // Scene scale (near/far clip planes, focus distance, deep-zoom target) with
    // the camera already finalized for THIS frame — so the objects below never
    // draw against last frame's planes (which clipped a zoomed-in surface for a
    // frame: "clouds, then the planet", and teleports during playback).
    PerfMark("f: dynamics");
    renderer.UpdateSceneScale(physicsObjects, clouds, sleepSet ? &sleepSet->awake : nullptr,
                              sleepSet ? &sleepSet->far : nullptr);

    // Physics objects + trail lines, parents first
    // With the exploration camera locked to a body, step everything first, carry
    // the camera along with that body, and only then draw (below). Drawn as
    // they are stepped, bodies ahead of the locked one in the order would be
    // one step behind the camera and jitter at large time steps.
    // Star streaks: how far your own flying took the camera since last frame,
    // before anything carries it along.
    PerfMark("g: scene scale");
    renderer.UpdateStarStreak();
    renderer.HandleLandRequest(physicsObjects);
    const bool lockPass = renderer.FrameActive() || renderer.frameCamKeyed || renderer.Landed() || renderer.LandFreeCarrying();
    renderer.BeginImpostorBatch();
    for (int i : objectOrder) {
      physicsObjects[i].Update(physicsObjects, cloudSources, renderer, !lockPass);
      // Trails are an editor overlay: still grown below so none are missing on
      // the way back, but not drawn while exploring.
      if (!renderer.exploring() && !lockPass) lineObjects[i].Update(renderer);
      // Only grow trails when simulating new frames forward
      if (!renderer.paused && renderer.playingForward) {
        lineObjects[i].AddPoint(physicsObjects[i].truePosition());
      }
      // Propagate black hole Schwarzschild radius to the renderer
      if (physicsObjects[i].shaderType == ObjectType::BlackHole) {
        renderer.bhSchwarzschildRadius = physicsObjects[i].schwarzschildRadius;
      }
    }

    if (lockPass) {
      renderer.ApplyExploreLock(physicsObjects, clouds);
      if (renderer.frameCamKeyed) renderer.PoseKeyedCamera(physicsObjects, clouds, renderer.continuousPlayhead, true);
      renderer.LandFreeCarry(physicsObjects);
      renderer.StepLanding(physicsObjects);
      for (int i : objectOrder) {
        physicsObjects[i].DrawOnly(renderer);
        if (!renderer.exploring()) lineObjects[i].Update(renderer);
      }
    }
    if (!renderer.paused || renderer.playheadMoved)       // the things their keys belong to have just been stepped
      renderer.UpdateSceneCameraKeyframes(renderer.timelinePlayhead, physicsObjects, clouds);
    renderer.FlushImpostorBatch();

    PerfMark("h: bodies update + draw");
    renderer.NoteStreakCamera();
    if (const char* st = std::getenv("STREAK_TEST")) std::sscanf(st, "%f,%f,%f", &gStreakView[0], &gStreakView[1], &gStreakView[2]);   // harness: a fixed streak, view space AU

    // Gather physics data for grid/cloud
    std::vector<PhysicsObjectStructure> physData;
    physData.reserve(physicsObjects.size());
    for (const auto& obj : physicsObjects)
      physData.emplace_back(obj.data);

    if (grid.has_value() && currentGrid.visible && !renderer.exploring())
      grid->Update(renderer, physData);

    // Regenerate nearby galaxies at higher star density before they are drawn,
    // so the change lands this frame rather than the next.
    { vec3 cf = renderer.CameraForward();
      float fwd[3] = { cf.x, cf.y, cf.z };
      PerfCpu pc("universe detail");
      UpdateUniverseDetail(clouds, renderer.cameraTranslate, renderer.zoom,
                           renderer.viewportHeight() > 0 ? renderer.viewportHeight() : 1080,
                           fwd, renderer.exploreLodBehind, sleepSet ? &sleepSet->awake : nullptr);
      renderer.warmWork += gWarmPromotions; gWarmPromotions = 0; }

    // Step all GPU Barnes-Hut clouds together against one shared octree so
    // separate formations gravitate on each other, then draw each cloud.
    { PerfCpu pc("simulate shared"); CloudObject::SimulateSharedForward(clouds, physData, renderer); }
    { PerfCpu pc("transport rigid"); dyn::TransportRigidClouds(physicsObjects, clouds, renderer); }
    static std::vector<int> cloudDrawOrder;
    PerfMark("i: universe detail (LOD, promotion)");

    // Pass 1 of the two-pass lens: hold FRONT-of-hole particles back (they draw in
    // pass 2, on top of the lensed result); draw the back field now.
    // A far galaxy held in this view's kept batch is passed over whole (see
    // Renderer::farCache); everything else updates and draws as always.
    auto farFrozen = [&](CloudObject* c) {
      return renderer.FarKept(c->renderedObject) && c->farUnchanged() && renderer.FarFrozen(c->renderedObject);
    };
    auto farDustLoop = [&](const std::vector<int>& order) {
      renderer.FlushFarGalaxies();   // the far field goes down before any cloud's dust, as it always has
      for (size_t k = 0; k < order.size(); ++k) {
        RenderedObject& ro = clouds[order[k]]->renderedObject;
        if (renderer.FarKept(ro) && !ro.cloudFarHandled && !ro.cloudLightDrawn) {
          if (k + 1 == order.size()) renderer.FarFrozenDustTail(ro);
          continue;
        }
        renderer.DrawCloudDust(ro);
      }
    };
    renderer.FarCacheBeginPass(0);
    // The sleeping galaxies are met in one go and never looked at one by one;
    // only when this pass really is reusing the field they sleep in.
    const bool sleepNow = gSleep.on && gSleep.n == clouds.size() && renderer.farCacheSlot == 0 &&
                          renderer.farCache[0].valid && !renderer.farCache[0].baking &&
                          renderer.farCache[0].gen == gSleep.gen;
    { PerfCpu pc("draw order sort");
      BuildCloudDrawOrder(clouds, renderer.cameraTranslate, cloudDrawOrder, sleepNow ? &gSleep.awake : nullptr); }
    if (sleepNow) {
      static std::vector<int> inView;
      renderer.FarCacheMeetAsleep(gSleep.entries, inView);
      for (int k : inView) {
        CloudObject* c = clouds[(size_t)gSleep.asleep[(size_t)k]].get();
        if (c && c->renderedObject.farGen[0] == gSleep.gen)
          renderer.FarCacheNoteInView(c->renderedObject, gSleep.entries[(size_t)k]);
      }
    }
    { PerfCpu pc("cloud loop");
    for (int ci : cloudDrawOrder)
      if (!farFrozen(clouds[ci].get())) clouds[ci]->Update(renderer, physData);
    }
    // Phase 2: every cloud's dust over every cloud's light. Order-independent
    // (light is a sum, dust a product), so two colliding clouds no longer swap
    // which one darkens the other when the camera crosses their midplane.
    PerfMark("clouds: light");
    farDustLoop(cloudDrawOrder);
    // The dust loop's last cloud is the nearest one. When that is a sleeping
    // galaxy it leaves its dust scale behind, as it did from inside the loop.
    if (sleepNow && gSleep.tail >= 0 && gSleep.tail < (int)clouds.size() && clouds[(size_t)gSleep.tail]) {
      auto dist2 = [&](int i) {
        const dvec3& p = clouds[(size_t)i]->position;
        const double dx = (p.x - gCamAnchor[0]) + renderer.cameraTranslate[0],
                     dy = (p.y - gCamAnchor[1]) + renderer.cameraTranslate[1],
                     dz = (p.z - gCamAnchor[2]) + renderer.cameraTranslate[2];
        return dx*dx + dy*dy + dz*dz;
      };
      if (cloudDrawOrder.empty() || dist2(gSleep.tail) <= dist2(cloudDrawOrder.back()))
        renderer.FarFrozenDustTail(clouds[(size_t)gSleep.tail]->renderedObject);
    }
    renderer.FarCacheEndPass();
    PerfMark("clouds: far field + dust");

    // Scale the RT dust influence radius to the primary cloud's size (world
    // units) so dust works whether the cloud spans 1 AU or 26,000 ly.
    if (!clouds.empty()) {
      dvec3 dcenW; double dradD = 1.0;
      clouds[0]->boundsEstimate(dcenW, dradD);
      vec3 dcen{(float)dcenW.x, (float)dcenW.y, (float)dcenW.z};
      float drad = (float)dradD;
      // Star colour and magnitude are hashed on position/dustInfluence. For a
      // UNIVERSE the cloud spans ~1e15 AU, so every star inside one galaxy
      // divides to the same value and the whole field collapses to a single
      // hashed star. Scale to the local structure (a galaxy) instead.
      float scaleRad = drad;
      const auto& sc0 = clouds[0]->renderedObject.starChunks;
      if (clouds[0]->renderedObject.isStarfield && !sc0.empty())
        scaleRad = sc0[sc0.size() / 2].extent;      // representative chunk
      renderer.dustInfluence = std::max(scaleRad * 0.04f, 1e-6f);
      static const bool dustDbg = std::getenv("DUST_DEBUG") != nullptr;
      if (dustDbg) {
        static int dbgN = 0;
        if ((dbgN++ % 20) == 0) {
          const auto& r0 = clouds[0]->renderedObject;
          std::cerr << "[dust] clouds[0] " << clouds[0]->name
                    << " starfield=" << r0.isStarfield
                    << " builtStars=" << r0.galaxyStarCount
                    << " chunkExtent=" << (r0.starChunks.empty() ? -1.0f : r0.starChunks[r0.starChunks.size()/2].extent)
                    << "  => dustInfluence=" << renderer.dustInfluence << "\n";
          // Measured shape driving the dust layer. q = c/a: 1 is a sphere,
          // which must leave the dust term as the identity.
          std::cerr << "[dust] shape q=" << r0.dustAxisQ
                    << " flatten=" << r0.dustFlatten
                    << " scaleH=" << r0.dustScaleH
                    << " axis=(" << r0.dustAxis[0] << "," << r0.dustAxis[1]
                    << "," << r0.dustAxis[2] << ")"
                    << (r0.dustAxisQ > 0.95f ? "  [sphere: dust term is identity]" : "")
                    << "\n";
        }
      }
      // Camera-relative centre (RT objects are pushed camera-relative), so the
      // clump pattern is anchored to the galaxy and doesn't swim with the camera.
      renderer.dustCenter[0] = (float)((dcen.x - gCamAnchor[0]) + renderer.cameraTranslate[0]);
      renderer.dustCenter[1] = (float)((dcen.y - gCamAnchor[1]) + renderer.cameraTranslate[1]);
      renderer.dustCenter[2] = (float)((dcen.z - gCamAnchor[2]) + renderer.cameraTranslate[2]);
      // Fixed dust resolution: sample ~dustDetail points regardless of how many
      // stars are sent to the GPU, so the dust look doesn't change with Star Points.
      int cloudPts = clouds[0]->particleCount();
      if (RenderedObject::rtCloudPointCap < cloudPts) cloudPts = RenderedObject::rtCloudPointCap;
      renderer.dustSampleFrac = std::clamp((float)renderer.dustDetail / (float)std::max(cloudPts, 1), 0.0f, 1.0f);
    }

    PerfMark("j: misc");
    // Atmosphere shells — blended pass after all solid geometry
    for (auto& obj : physicsObjects) {
      renderer.DrawAtmosphere(obj);
      renderer.DrawRings(obj);
    }
    PerfMark("k: atmospheres + rings");
    if (const std::vector<int> nebOrder = NebulaDrawOrder(physicsObjects, renderer); !nebOrder.empty()) {
    renderer.BeginNebulaPass();
    for (int ni : nebOrder) {
      PhysicsObject& obj = physicsObjects[ni];
      const int sc = obj.nebula.sourceCloud;
      const bool ok = sc >= 0 && sc < (int)clouds.size() && clouds[sc];
      renderer.DrawNebula(obj, ok ? &clouds[sc]->renderedObject.particles() : nullptr,
                          ok ? &clouds[sc]->rotationDeg : nullptr);
    }
    renderer.EndNebulaPass();
    }
    PerfMark("l: nebula pass");
    renderer.landMainPass = true;
    renderer.DrawLanding(physicsObjects);
    renderer.landMainPass = false;
    renderer.DrawImpacts(physicsObjects);     // after the ground view's sky, or its air covers them
    PerfMark("m: landing");

    // ── Two-pass black-hole lensing (viewport): the back field is now in the cine

    if (recOverridePause) renderer.paused = savedPaused;

    // ── Propagate RAM budget to all FrameStores ───────────────────────────
    {
      size_t totalBudget = static_cast<size_t>(renderer.ramBudgetGB * (1024.0 * 1024.0 * 1024.0));
      // Weight each store's RAM budget by its per-frame record size, so every
      // store keeps a similar depth of history in RAM. An even split starved the
      // huge galaxy cloud next to tiny (24-byte) physics stores, making it spill
      // and evict almost immediately.
      size_t totalRecordBytes = 0;
      for (auto& obj : physicsObjects) totalRecordBytes += obj.recordBytes();
      for (auto& c : clouds)           totalRecordBytes += c->recordBytes();
      if (totalRecordBytes > 0) {
        for (auto& obj : physicsObjects)
          obj.setRamBudget(totalBudget * obj.recordBytes() / totalRecordBytes);
        for (auto& c : clouds)
          c->setRamBudget(totalBudget * c->recordBytes() / totalRecordBytes);
      }
      // Trim trail lines to match the physics buffer frame count
      // (use first physics object's frame count as the reference)
      if (!physicsObjects.empty()) {
        size_t maxTrailPoints = physicsObjects[0].getBufferSize();
        for (auto& line : lineObjects)
          line.TrimLinePoints(maxTrailPoints);
      }
    }

    background.Update(renderer);

    // If primary view is raytraced, dispatch compute shader + blit to screen
    // (rayTracerView is only set when the Cinematic View is on + Realistic).
    if (renderer.rayTracerView) {
      int rtw = renderer.GetRtLiveWidth();
      int rth = renderer.GetRtLiveHeight();
      if (rtw <= 0 || rth <= 0) {
        rtw = renderer.GetFbWidth();
        rth = renderer.GetFbHeight();
      } else if (renderer.GetFbHeight() > 0) {
        // Preset height = quality; WIDTH follows the actual display aspect so
        // the stretched blit never distorts geometry (a fixed 16:9 RT image in
        // a non-16:9 window shifted everything sideways vs the mouse/overlay).
        rtw = std::max(16, (int)std::lround((double)rth * renderer.GetFbWidth() / renderer.GetFbHeight()));
      }
      // Skip live display update while assembling a recording frame — the scene
      // is frozen during strip assembly so the display wouldn't change anyway,
      // and dispatching here on every strip tick caused ~180x slowdown at 720p.
      if (!renderer.recFrameActive) {
        renderer.DispatchRaytracer(rtw, rth);
        renderer.BlitRaytracerToScreen();
      }
    }

    // Run the black-hole lens + foreground on a CAPTURE buffer (Snap / recording),
    // after the background is drawn, so captures show the lensed hole like the live
    // view. Reuses this frame's lens framing (correct for the current-camera Snap;
    // for a differing record camera the hole's screen position may be approximate).
    auto uploadCloudRO = [&](CloudObject* c){
      c->renderedObject.uploadTemperature(c->drawTemperature());
      c->renderedObject.uploadRenderMode(c->renderMode);
      renderer.UploadCloudLook(c->renderedObject);
    };
    // A far galaxy is skipped or put in the batch before any of its uploads,
    // as CloudObject::Update does: there are thousands, and the uploads are
    // some forty calls each for a galaxy that then draws nothing of its own.
    auto drawCloudRO = [&](CloudObject* c){
      if (renderer.TryFarGalaxy(c->renderedObject)) return;
      const int card = renderer.GalaxyCardState(c->renderedObject);
      if (card == 1) return;
      uploadCloudRO(c);
      if (card == 2) renderer.GalaxyCardBake(c->renderedObject);
      else { gCloudPointsOnly = card == 3; renderer.Draw(c->renderedObject); gCloudPointsOnly = false; }
    };

    // ── Recording: capture the SECONDARY-view camera (freecam or a spawned
    // camera) as an RT frame, independent of the primary view. Re-accumulate
    // the RT objects from that camera each tick (they are camera-relative).
    if (renderer.IsRecording() && renderer.cinematicViewEnabled) {
      renderer.BeginRecordCamera();  // record camera transform + view flags (RT or raster)
      if (renderer.cinematicRaster) {
        // Performant: rasterize the scene from the record camera off-screen, then
        // post + capture. Single pass (no strips) — records in real time.
        int rw = renderer.GetRecordWidth(), rh = renderer.GetRecordHeight();
        computeLensFraming(rh);            // recompute the lens framing for the RECORD camera
        renderer.BeginRecordRaster(rw, rh);
        renderer.DrawSkybox(skybox);
        for (int i = 0; i < (int)physicsObjects.size(); i++) {
          float objType = RtObjectType(physicsObjects[i].shaderType);
          renderer.DrawPhysicsObject(physicsObjects[i].renderedObject,
                                     physicsObjects[i].data.mass,
                                     physicsObjects[i].temperature, objType,
                                     physicsObjects[i].data.velocity,
                                     physicsObjects[i].data.color);
        }
        // Far to near, like the live view: clouds draw with depth writes off,
        // so list order let a distant galaxy LOD paint over a near galaxy in
        // RECORDINGS even after the live fix. cameraTranslate here is already
        // the RECORD camera (BeginRecordCamera swaps it in).
        static std::vector<int> recOrder;
        BuildCloudDrawOrder(clouds, renderer.cameraTranslate, recOrder);
        for (int ci : recOrder) drawCloudRO(clouds[ci].get());
        for (int ci : recOrder) renderer.DrawCloudDust(clouds[ci]->renderedObject);
        for (auto& obj : physicsObjects) {
          renderer.DrawAtmosphere(obj);
          renderer.DrawRings(obj);
        }
        renderer.BeginNebulaPass();
        for (int ni : NebulaDrawOrder(physicsObjects, renderer)) {
          PhysicsObject& obj = physicsObjects[ni];
          const int sc = obj.nebula.sourceCloud;
          const bool ok = sc >= 0 && sc < (int)clouds.size() && clouds[sc];
          renderer.DrawNebula(obj, ok ? &clouds[sc]->renderedObject.particles() : nullptr,
                              ok ? &clouds[sc]->rotationDeg : nullptr);
        }
        renderer.EndNebulaPass();
        renderer.DrawLanding(physicsObjects);
        renderer.DrawImpacts(physicsObjects);     // after the ground view's sky, or its air covers them
        renderer.CaptureRecordRasterVideo(rw, rh);
        renderer.EndRecordRaster();
      } else {
        // Realistic: RT accumulation + compute dispatch (strip-assembled).
        renderer.rayTracedObjects.clear();
        renderer.rtDopplerObjects.clear();
        renderer.rtTriangles.clear();   // re-accumulate mesh data for the record camera
        renderer.rtNodes.clear();
        for (int i = 0; i < (int)physicsObjects.size(); i++) {
          float objType = RtObjectType(physicsObjects[i].shaderType);
          renderer.DrawPhysicsObject(physicsObjects[i].renderedObject,
                                     physicsObjects[i].data.mass,
                                     physicsObjects[i].temperature, objType,
                                     physicsObjects[i].data.velocity,
                                     physicsObjects[i].data.color);
        }
        for (auto& c : clouds) {
          c->renderedObject.uploadTemperature(c->drawTemperature());
          c->renderedObject.uploadRenderMode(c->renderMode);
          renderer.Draw(c->renderedObject);
        }
        renderer.DispatchAndCaptureRecordingFrame();
      }
      renderer.EndRecordCamera();
    }

    // ── Screenshot of the Performant cinematic view (from the current camera) ──
    if (renderer.rasterSnapRequested) {
      renderer.rasterSnapRequested = false;
      bool sRt = renderer.rayTracerView, sRR = renderer.realisticRasterView;
      renderer.rayTracerView = false; renderer.realisticRasterView = true;
      int rw = 0, rh = 0;
      renderer.RasterRenderSize(renderer.GetFbWidth(), renderer.GetFbHeight(), rw, rh);
      computeLensFraming(rh);            // (re)compute framing for the snap (current) camera
      renderer.BeginRecordRaster(rw, rh);
      renderer.DrawSkybox(skybox);
      for (int i = 0; i < (int)physicsObjects.size(); i++) {
        float objType = RtObjectType(physicsObjects[i].shaderType);
        renderer.DrawPhysicsObject(physicsObjects[i].renderedObject,
                                   physicsObjects[i].data.mass,
                                   physicsObjects[i].temperature, objType,
                                   physicsObjects[i].data.velocity,
                                   physicsObjects[i].data.color);
      }
      // Same far-to-near order as the live view and recordings (see above).
      static std::vector<int> snapOrder;
      BuildCloudDrawOrder(clouds, renderer.cameraTranslate, snapOrder);
      for (int ci : snapOrder) drawCloudRO(clouds[ci].get());
      for (int ci : snapOrder) renderer.DrawCloudDust(clouds[ci]->renderedObject);
      for (auto& obj : physicsObjects) {
        renderer.DrawAtmosphere(obj);
        renderer.DrawRings(obj);
      }
      renderer.BeginNebulaPass();
      for (int ni : NebulaDrawOrder(physicsObjects, renderer)) {
        PhysicsObject& obj = physicsObjects[ni];
        const int sc = obj.nebula.sourceCloud;
        const bool ok = sc >= 0 && sc < (int)clouds.size() && clouds[sc];
        renderer.DrawNebula(obj, ok ? &clouds[sc]->renderedObject.particles() : nullptr,
                            ok ? &clouds[sc]->rotationDeg : nullptr);
      }
      renderer.EndNebulaPass();
      renderer.DrawLanding(physicsObjects);
      renderer.DrawImpacts(physicsObjects);     // after the ground view's sky, or its air covers them
      renderer.CaptureRecordRasterImage(rw, rh);
      renderer.EndRecordRaster();
      renderer.rayTracerView = sRt; renderer.realisticRasterView = sRR;
    }

    // ── A/B compare harness (--compare): render both renderers to PNGs, exit ──
    if (compareMode) {
      static int cmpFrame = 0;
      // 90, not 3. The scene is NOT settled after three frames: something
      // flips once at about frame 41 and then holds, and a capture taken
      // before it disagrees with one taken after by 33 549 px on milky_way
      // (59 427 on universe), concentrated on the softest edge in the frame —
      // Saturn's ring boundary. That is large enough to hide a real regression
      // or invent one, and it is exactly the "control drift" that had been
      // blamed on the environment. It is frame-driven, not wall-clock: making
      // frames four times slower does not move it. 90 is past it with margin
      // at every resolution tested, and a settled capture then matches across
      // directories, commits and hours.
      static int cmpWait = std::getenv("COMPARE_FRAMES") ? std::atoi(std::getenv("COMPARE_FRAMES")) : 90;
      ++cmpFrame;
      // Harness gate: PLAY=1 unpauses at frame 1 so physics actually steps
      // between captures (pair COMPARE_FRAMES=n with n+1 to measure temporal
      // flicker: the per-pixel change between adjacent frames).
      if (std::getenv("PLAY") && cmpFrame == 1) { renderer.paused = false; renderer.playingForward = true; }
      if (std::getenv("PAUSE_AT") && cmpFrame == std::atoi(std::getenv("PAUSE_AT"))) renderer.paused = true;
      // Harness gate: LAND_DESCEND=<body> presses l on it in exploration at frame 5
      // (the real fly-down, built on the way), LAND_LEAVE=<frame> presses l again.
      // LAND_HOVER=1: exploration with the view resting on whatever the saved camera faces (the build-ahead path, no landing)
      if (std::getenv("LAND_HOVER") && cmpFrame == 2) renderer.appMode = Renderer::AppMode::Exploration;
      // LAND_HOVER=<body>: the same, parked three radii above that body's sunlit side (from frame 4, once its lights are known)
      if (const char* hv = std::getenv("LAND_HOVER")) if (cmpFrame == 4 && std::strlen(hv) > 1) renderer.HarnessParkAt(physicsObjects, hv, 3.0);
      if (const char* ld = std::getenv("LAND_DESCEND")) {
        if (cmpFrame == 2) renderer.appMode = Renderer::AppMode::Exploration;
        if (cmpFrame == 5) {
          // LAND_DESCEND_SUN=<deg>: come down where the sun stands that high, instead of at the point facing the camera
          for (int i = 0; i < (int)physicsObjects.size(); ++i) {
            if (physicsObjects[(size_t)i].name != ld) continue;
            renderer.landHintObj = i;
            const char* se = std::getenv("LAND_DESCEND_SUN");
            const RenderedObject& ro = physicsObjects[(size_t)i].renderedObject;
            if (se && !ro.litPositions.empty()) {
              const vec3& lp = ro.litPositions[0];
              const double ll = std::sqrt((double)lp.x * lp.x + (double)lp.y * lp.y + (double)lp.z * lp.z);
              const dvec3 sdir{ lp.x / ll, lp.y / ll, lp.z / ll };
              dvec3 perp{ sdir.z, 0.0, -sdir.x };
              const double pl = std::sqrt(perp.x * perp.x + perp.z * perp.z);
              perp = dvec3{ perp.x / pl, 0.0, perp.z / pl };
              const double el = std::atof(se) * M_PI / 180.0;
              if (const char* ae = std::getenv("LAND_AZ")) {
                const double az = std::atof(ae) * M_PI / 180.0;
                const dvec3 c2{ sdir.y * perp.z - sdir.z * perp.y, sdir.z * perp.x - sdir.x * perp.z, sdir.x * perp.y - sdir.y * perp.x };
                perp = dvec3{ perp.x * std::cos(az) + c2.x * std::sin(az), perp.y * std::cos(az) + c2.y * std::sin(az), perp.z * std::cos(az) + c2.z * std::sin(az) };
              }
              const dvec3 dir{ sdir.x * std::sin(el) + perp.x * std::cos(el), sdir.y * std::sin(el) + perp.y * std::cos(el), sdir.z * std::sin(el) + perp.z * std::cos(el) };
              renderer.StartLandDescent(physicsObjects, i, dir);
              renderer.landHintObj = -2;
            }
          }
          if (renderer.landHintObj != -2) renderer.landRequest = 1;
        }
        if (const char* lv = std::getenv("LAND_LEAVE"); lv && cmpFrame == std::atoi(lv)) renderer.landRequest = 1;
        if (cmpFrame % 25 == 0 || cmpFrame == 6)
          std::cerr << "[descend] f " << cmpFrame << " descending " << renderer.landDescentActive << " t " << renderer.landDescentT
                    << " landed " << renderer.Landed() << " ascending " << renderer.landAscentActive << " msg " << renderer.landMessage << "\n";
      }
      // Harness gate: CAM_FLY=x,y,z moves the camera that many AU every frame
      // (after frame 30), for what only a moving camera sets off: the far
      // field kept again, galaxies made real, detail climbing. x,y,z,f stops
      // again f frames later.
      if (const char* ca = std::getenv("CAM_AT"); ca && cmpFrame == 2) {      // harness: put the camera at x,y,z (AU)
        double v[3] = {0, 0, 0};
        std::sscanf(ca, "%lf,%lf,%lf", &v[0], &v[1], &v[2]);
        for (int a = 0; a < 3; ++a) renderer.cameraTranslate[a] = gCamAnchor[a] - v[a];
      }
      static const int camStart = []{ const char* e = std::getenv("CAM_START"); return e ? std::atoi(e) : 30; }();   // CAM_START=<frame>: the frame CAM_FLY and CAM_TURN begin after
      if (const char* cf = std::getenv("CAM_FLY"); cf && cmpFrame > camStart) {
        double v[4] = {0, 0, 0, 1e18};
        std::sscanf(cf, "%lf,%lf,%lf,%lf", &v[0], &v[1], &v[2], &v[3]);
        // CAM_FLY_VIEW=1: x,y,z are the view's right, up and forward, not world axes (a sideways pan)
        static const bool inView = std::getenv("CAM_FLY_VIEW") != nullptr;
        // CAM_PAUSE=a,b: hold still from frame a to frame b, then go on (stop and move again)
        static const std::pair<int, int> pause = []{ int a = 0, b = -1; if (const char* e = std::getenv("CAM_PAUSE")) std::sscanf(e, "%d,%d", &a, &b); return std::make_pair(a, b); }();
        if (cmpFrame <= camStart + v[3] && !(cmpFrame >= pause.first && cmpFrame <= pause.second)) {
          if (inView) {
            const double* m = gViewRotD;
            for (int a = 0; a < 3; ++a) renderer.cameraTranslate[a] -= v[0] * m[a] + v[1] * m[3 + a] - v[2] * m[6 + a];
          } else
          for (int a = 0; a < 3; ++a) renderer.cameraTranslate[a] -= v[a];
        }
      }
      // Harness gate: CAM_TURN=yaw,pitch[,frames] turns the camera that many
      // radians every frame (after frame 30), swinging there and back over
      // `frames` if given: what a turning view costs, which a camera moved in
      // a straight line never shows.
      if (const char* ct = std::getenv("CAM_TURN"); ct && cmpFrame > camStart) {
        float v[3] = {0, 0, 0};                 // yaw, pitch, and frames for one swing there and back (0 = keep turning)
        std::sscanf(ct, "%f,%f,%f", &v[0], &v[1], &v[2]);
        const float k = v[2] > 0.0f ? std::cos(6.2831853f * (float)(cmpFrame - camStart) / v[2]) : 1.0f;
        static const int stopAt = []{ const char* e = std::getenv("CAM_TURN_STOP"); return e ? std::atoi(e) : 0; }();   // CAM_TURN_STOP=<frame>: hold still from that frame
        if (stopAt <= 0 || cmpFrame <= stopAt) renderer.HarnessTurn(v[0] * k, v[1] * k);
      }
      // Harness gate: EXPLORE_GALAXY=1 takes in the last cloud (the galaxy the
      // camera was parked at) and presses p at frame 8.
      if (std::getenv("EXPLORE_GALAXY") && !clouds.empty()) {
        static int gi = -1;
        if (gi < 0 && cmpFrame >= 6) {            // the galaxy the pool's first star belongs to: the one the camera is at
          for (const auto& o : physicsObjects) {
            if (o.inertSlot() || !o.isUniverseSlot() || o.shaderType != ObjectType::Star) continue;
            for (int i = 0; i < (int)clouds.size(); ++i)
              if (clouds[(size_t)i] && clouds[(size_t)i]->uniRecord == o.uniRecord && clouds[(size_t)i]->uniIndex == o.uniGalaxy) { gi = i; break; }
            break;
          }
          if (gi < 0) gi = (int)clouds.size() - 1;
          renderer.appMode = Renderer::AppMode::Exploration;
          renderer.exploreGalaxyView = true; renderer.exploreLockObj = -1;
          renderer.SetExplorePlayCloud(physicsObjects, clouds, gi);
        }
        if (gi >= 0) {
        if (cmpFrame == 10) renderer.explorePlayRequest = 1;
        renderer.StepExplorePlay(physicsObjects, clouds);
        if (cmpFrame == 4 || cmpFrame % 20 == 0) {
          const CloudObject& c = *clouds[(size_t)gi];
          std::cerr << "[gplay] f " << cmpFrame << " cloud " << c.name << " playCloud " << renderer.explorePlayCloud << " rate " << renderer.exploreRate
                    << " paused " << renderer.paused << " sim " << c.simulatePhysics << " starfield " << c.renderedObject.isStarfield
                    << " tf " << c.timeframe << " T " << c.dynT << " rigid " << c.dynRigid << " still " << c.dynStill << " sub " << c.dynSubsteps
                    << " ftick " << renderer.framesThisTick << " simSpeed " << renderer.simSpeed << "\n";
          bool st = false, nb = false;
          { int nS = 0, nG = 0; int g0 = -9, r0 = -9;
            for (const auto& o : physicsObjects) { if (o.inertSlot() || !o.isUniverseSlot()) continue; ++nS; if (g0 == -9) { g0 = o.uniGalaxy; r0 = o.uniRecord; } if (o.uniRecord == c.uniRecord && o.uniGalaxy == c.uniIndex) ++nG; }
            std::cerr << "[gplay]   slots " << nS << " in this galaxy " << nG << " cloud rec/idx " << c.uniRecord << "/" << c.uniIndex << " first slot rec/gal " << r0 << "/" << g0 << "\n"; }
          for (const auto& o : physicsObjects) {
            if (o.inertSlot() || !o.isUniverseSlot() || o.uniRecord != c.uniRecord || o.uniGalaxy != c.uniIndex) continue;
            const bool isStar = o.shaderType == ObjectType::Star && o.name.rfind("Star ", 0) == 0 && o.name.back() != 'B';
            const bool isNeb  = o.shaderType == ObjectType::Nebula;
            if ((isStar && st) || (isNeb && nb) || (!isStar && !isNeb)) continue;
            (isStar ? st : nb) = true;
            const dvec3 d{ o.data.position.x - c.position.x, o.data.position.y - c.position.y, o.data.position.z - c.position.z };
            std::cerr << "[gplay]   " << o.name << " r " << std::sqrt(d.x*d.x + d.y*d.y + d.z*d.z) << " at " << d.x << " " << d.y << " " << d.z;
            if (isStar) {
              const int si = std::atoi(o.name.c_str() + 5);
              const auto& ps = c.renderedObject.particles();
              if (si < (int)ps.size()) std::cerr << " | particle " << ps[(size_t)si].position.x << " " << ps[(size_t)si].position.y << " " << ps[(size_t)si].position.z;
            }
            std::cerr << "\n";
          }
          for (const auto& k : clouds) if (k && k->uniClusterKey > 0 && k->uniRecord == c.uniRecord && k->uniClusterGal == c.uniIndex) {
            const dvec3 d{ k->position.x - c.position.x, k->position.y - c.position.y, k->position.z - c.position.z };
            std::cerr << "[gplay]   " << k->name << " r " << std::sqrt(d.x*d.x + d.y*d.y + d.z*d.z) << " at " << d.x << " " << d.y << " " << d.z << "\n";
            break;
          }
        }
        }
      }
      // Harness gate: EXPLORE_PLAY=<body> plays from that body as exploration's p
      // does, and logs where it and a few others are, each frame.
      if (std::getenv("EXPLORE_MODE") && cmpFrame == 1) { renderer.EnterExploration(true); if (std::getenv("PLAY")) renderer.paused = false; }
      if (const char* ep = std::getenv("EXPLORE_PLAY")) {
        static int lockIdx = -1;
        if (cmpFrame == 1) {
          renderer.appMode = Renderer::AppMode::Exploration;
          for (int i = 0; i < (int)physicsObjects.size(); ++i) if (physicsObjects[(size_t)i].name == ep) lockIdx = i;
          std::cerr << "[xplay] lock " << lockIdx << " ok " << renderer.SetExploreLock(physicsObjects, clouds, lockIdx)
                    << " simSpeed " << renderer.simSpeed << "\n";
        }
        if (cmpFrame == 6 && ep[0] == '@') {      // @: the generated planet nearest the camera
          double best = 1e300;
          for (int i = 0; i < (int)physicsObjects.size(); ++i) {
            const PhysicsObject& o = physicsObjects[(size_t)i];
            if (o.inertSlot() || !o.isUniverseSlot() || o.shaderType != ObjectType::Planet) continue;
            const dvec3 rel{ (o.renderedObject.coordinates.x - gCamAnchor[0]) + renderer.cameraTranslate[0] + o.renderedObject.localOffset.x,
                             (o.renderedObject.coordinates.y - gCamAnchor[1]) + renderer.cameraTranslate[1] + o.renderedObject.localOffset.y,
                             (o.renderedObject.coordinates.z - gCamAnchor[2]) + renderer.cameraTranslate[2] + o.renderedObject.localOffset.z };
            const double d = rel.x * rel.x + rel.y * rel.y + rel.z * rel.z;
            if (d < best) { best = d; lockIdx = i; }
          }
        }
        if (cmpFrame == 8) {       // as p with nothing locked: lock and play in one go
          renderer.exploreLockObj = -1;
          renderer.SetExploreLock(physicsObjects, clouds, lockIdx);
          renderer.paused = false; renderer.playingForward = true;
        }
        if (lockIdx >= 0 && (cmpFrame < 12 || cmpFrame % 10 == 0)) {
          auto pos = [&](const PhysicsObject& o) { return dvec3{ o.data.position.x + o.localOffset.x, o.data.position.y + o.localOffset.y, o.data.position.z + o.localOffset.z }; };
          const PhysicsObject& L = physicsObjects[(size_t)lockIdx];
          const dvec3 rel{ (L.renderedObject.coordinates.x - gCamAnchor[0]) + renderer.cameraTranslate[0] + L.renderedObject.localOffset.x,
                           (L.renderedObject.coordinates.y - gCamAnchor[1]) + renderer.cameraTranslate[1] + L.renderedObject.localOffset.y,
                           (L.renderedObject.coordinates.z - gCamAnchor[2]) + renderer.cameraTranslate[2] + L.renderedObject.localOffset.z };
          std::cerr << "[xplay] f " << cmpFrame << " " << L.name << " rate " << renderer.exploreRate << " cam-rel " << rel.x << " " << rel.y << " " << rel.z << " landed " << renderer.Landed();
          if (L.isUniverseSlot()) {
            const PhysicsObject* pr = nullptr;
            for (const auto& o : physicsObjects) if (!o.inertSlot() && o.physGroup() == L.physGroup() && (!pr || o.data.mass > pr->data.mass)) pr = &o;
            const dvec3 d{ L.localOffset.x - pr->localOffset.x, L.localOffset.y - pr->localOffset.y, L.localOffset.z - pr->localOffset.z };
            std::cerr << " | from " << pr->name << " " << std::sqrt(d.x*d.x + d.y*d.y + d.z*d.z) << " ang " << std::atan2(d.z, d.x) << " spin " << L.spinRad << " T " << L.uniPaceYears << " day " << L.rotationPeriodH;
          }
          for (const auto& o : physicsObjects) {
            if (o.inertSlot() || &o == &L) continue;
            if (o.name == "Sol" || o.name == "Sun" || o.name == "Moon" || o.name == "Earth" || o.name == "Saturn") {
              const dvec3 a = pos(L), b = pos(o);
              std::cerr << " | " << o.name << " " << std::sqrt((a.x-b.x)*(a.x-b.x) + (a.y-b.y)*(a.y-b.y) + (a.z-b.z)*(a.z-b.z)) << (o.dynAnalytic ? " A" : " N");
            }
          }
          std::cerr << "\n";
        }
      }
      // Harness gate: LAND_TEST=<body name> lands on it at frame 3, at the point
      // where the sun stands LAND_SUNELEV degrees up (default 25). LAND_YAW /
      // LAND_PITCH (degrees) aim the view, LAND_POS=x,z walks there (metres),
      // LAND_FOV sets the field of view, LAND_DEBUG=1..3 shows the material,
      // shadow and normal maps.
      if (const char* lt = std::getenv("LAND_TEST"); lt && cmpFrame == 3) {
        for (int i = 0; i < (int)physicsObjects.size(); ++i) {
          if (physicsObjects[i].name != lt) continue;
          const RenderedObject& ro = physicsObjects[i].renderedObject;
          dvec3 s{0.3, 0.8, 0.5};
          if (!ro.litPositions.empty()) {
            const dvec3 c{ (ro.coordinates.x - gCamAnchor[0]) + renderer.cameraTranslate[0] + ro.localOffset.x,
                           (ro.coordinates.y - gCamAnchor[1]) + renderer.cameraTranslate[1] + ro.localOffset.y,
                           (ro.coordinates.z - gCamAnchor[2]) + renderer.cameraTranslate[2] + ro.localOffset.z };
            s = dvec3{ ro.litPositions[0].x - c.x, ro.litPositions[0].y - c.y, ro.litPositions[0].z - c.z };
          }
          const double sl = std::sqrt(s.x * s.x + s.y * s.y + s.z * s.z);
          s = dvec3{ s.x / sl, s.y / sl, s.z / sl };
          dvec3 perp{ s.z, 0.0, -s.x };
          const double pl = std::sqrt(perp.x * perp.x + perp.z * perp.z);
          perp = (pl > 1e-6) ? dvec3{ perp.x / pl, 0.0, perp.z / pl } : dvec3{1, 0, 0};
          const double elev = (std::getenv("LAND_SUNELEV") ? std::atof(std::getenv("LAND_SUNELEV")) : 25.0) * M_PI / 180.0;
          if (const char* e = std::getenv("LAND_AZ")) {       // turn the landing point about the sun's axis
            const double az = std::atof(e) * M_PI / 180.0;
            const dvec3 c2{ s.y * perp.z - s.z * perp.y, s.z * perp.x - s.x * perp.z, s.x * perp.y - s.y * perp.x };
            perp = dvec3{ perp.x * std::cos(az) + c2.x * std::sin(az), perp.y * std::cos(az) + c2.y * std::sin(az),
                          perp.z * std::cos(az) + c2.z * std::sin(az) };
          }
          const dvec3 dir{ s.x * std::sin(elev) + perp.x * std::cos(elev), s.y * std::sin(elev) + perp.y * std::cos(elev),
                           s.z * std::sin(elev) + perp.z * std::cos(elev) };
          renderer.landHeadless = true;
          const auto t0 = std::chrono::steady_clock::now();
          if (renderer.LandOn(physicsObjects, i, dir)) {
            glFinish();
            std::cout << "[land] on " << lt << ", built in "
                      << std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() << " s\n";
            if (const char* e = std::getenv("LAND_YAW"))   renderer.landYaw   = (float)(std::atof(e) * M_PI / 180.0);
            if (const char* e = std::getenv("LAND_PITCH")) renderer.landPitch = (float)(std::atof(e) * M_PI / 180.0);
            if (const char* e = std::getenv("LAND_FOV"))   renderer.zoom = (float)std::atof(e);
            if (const char* e = std::getenv("LAND_EYE"))   renderer.landEyeM = std::atof(e);
            if (const char* e = std::getenv("LAND_DEBUG")) renderer.landDebug = std::atoi(e);
            if (const char* e = std::getenv("LAND_POS")) { double x = 0, z = 0; if (std::sscanf(e, "%lf,%lf", &x, &z) == 2) { renderer.landPos[0] = x; renderer.landPos[2] = z; } }
          }
          break;
        }
      }
      // Harness gates for the time step, which PLAY alone cannot reach: the
      // step is a UI slider behind a Save modal, so a headless run was stuck at
      // the project's saved dt and nothing ever moved far enough to see.
      // SIM_SPEED=<x> sets it directly; SIM_AUTO=1 reproduces the user's flow
      // (select the first simulated cloud, press Auto, Save). Frame 2, because
      // dynT is only known once UpdateSceneDynamics has run.
      if (const char* ss = std::getenv("SIM_SPEED"); ss && cmpFrame == 2) {
        renderer.simSpeed = renderer.pendingSimSpeed =
            (float)std::clamp(std::atof(ss), (double)Renderer::kSimSpeedMin, (double)Renderer::kSimSpeedMax);
        if (cb.clearSimulation) cb.clearSimulation();
        std::cout << "[sim] step " << renderer.simSpeed * units::kDtYears << " yr\n";
      }
      if (std::getenv("SIM_AUTO") && cmpFrame == 2) {
        // No cloud is selected headlessly, so Auto falls through to "largest
        // simulated cloud" — the same cloud the user had selected.
        dyn::UpdateSceneDynamics(physicsObjects, clouds, renderer, objectOrder);
        const double dt = renderer.dynAutoT / std::max(renderer.autoStepsPerOrbit, 10);
        renderer.simSpeed = renderer.pendingSimSpeed =
            (float)std::clamp(dt / units::kDtYears, (double)Renderer::kSimSpeedMin, (double)Renderer::kSimSpeedMax);
        if (cb.clearSimulation) cb.clearSimulation();
        std::cout << "[sim] auto: T " << renderer.dynAutoT << " yr / " << renderer.autoStepsPerOrbit
                  << " -> step " << renderer.simSpeed * units::kDtYears << " yr (speed "
                  << renderer.simSpeed << ")\n";
      }
      // Harness gate: drop physics again at frame 2 so the full promote->demote
      // round-trip (chunks -> particles -> chunks-from-data) runs headlessly.
      // UNI_ORBIT=<every>: the generated system that is stepping, each body's
      // distance from its primary and its regime, every that many frames.
      if (const char* uo = std::getenv("UNI_ORBIT"); uo && cmpFrame % std::max(1, std::atoi(uo)) == 0) {
        const PhysicsObject* prim = nullptr;
        for (const auto& o : physicsObjects)
          if (!o.inertSlot() && o.physGroup() != 0 && !o.playHold && o.simulatePhysics && (!prim || o.data.mass > prim->data.mass)) prim = &o;
        if (prim) for (const auto& o : physicsObjects) {
          if (o.inertSlot() || o.physGroup() != prim->physGroup()) continue;
          const dvec3 r{ o.localOffset.x - prim->localOffset.x, o.localOffset.y - prim->localOffset.y, o.localOffset.z - prim->localOffset.z };
          std::cerr << "[orbit] f" << cmpFrame << " " << o.name << " r " << std::sqrt(r.x*r.x + r.y*r.y + r.z*r.z)
                    << " ang " << std::atan2(r.z, r.x) << " T " << o.uniPaceYears << (o.dynAnalytic ? " analytic" : " numeric")
                    << " parent " << o.dynParent << " tf " << o.timeframe << " m " << o.data.mass << " v "
                    << std::sqrt(std::pow(o.data.velocity.x - prim->data.velocity.x, 2) + std::pow(o.data.velocity.y - prim->data.velocity.y, 2) + std::pow(o.data.velocity.z - prim->data.velocity.z, 2))
                    << " y " << r.y << "\n";
        }
      }
      if (std::getenv("UNIVERSE_DEMOTE") && cmpFrame == 2)
        for (auto& c : clouds) if (c && c->demoteToChunks) c->simulatePhysics = false;
      // Harness gate: "Bring to me" on the first cloud at frame 2, and report
      // the framing it produced.
      // NEAR_STAR_TEST=<AU>: park the camera that far in front of the star
      // particle nearest to it (unrotated clouds only).
      if (const char* ns = std::getenv("NEAR_STAR_TEST"); ns && cmpFrame == 2 && !clouds.empty()) {
        const dvec3 cam{ gCamAnchor[0] - renderer.cameraTranslate[0], gCamAnchor[1] - renderer.cameraTranslate[1],
                         gCamAnchor[2] - renderer.cameraTranslate[2] };
        double best = 1e300; dvec3 bp{0, 0, 0};
        for (auto& c : clouds) {
          if (!c) continue;
          for (const CloudParticle& q : c->renderedObject.particles()) {
            const double x = c->position.x + q.position.x - cam.x, y = c->position.y + q.position.y - cam.y, z = c->position.z + q.position.z - cam.z;
            const double d = x * x + y * y + z * z;
            if (d < best) { best = d; bp = dvec3{ x, y, z }; }
          }
        }
        const vec3 f = renderer.CameraForward();
        const double dist = std::atof(ns);
        renderer.cameraTranslate[0] -= (float)(bp.x - f.x * dist);
        renderer.cameraTranslate[1] -= (float)(bp.y - f.y * dist);
        renderer.cameraTranslate[2] -= (float)(bp.z - f.z * dist);
        std::cerr << "[nearstar] was " << std::sqrt(best) << " AU away, parked at " << dist << "\n";
      }
      if (std::getenv("BRING_TEST") && cmpFrame == 2 && !clouds.empty()) {
        CloudObject& c = *clouds[0];
        dvec3 cen; double rad = 1.0;
        c.boundsEstimate(cen, rad);
        renderer.BringToCamera(nullptr, &c);
        c.boundsEstimate(cen, rad);
        const dvec3 cam{ gCamAnchor[0] - renderer.cameraTranslate[0],
                         gCamAnchor[1] - renderer.cameraTranslate[1],
                         gCamAnchor[2] - renderer.cameraTranslate[2] };
        double dx = cen.x-cam.x, dy = cen.y-cam.y, dz = cen.z-cam.z;
        double d  = std::sqrt(dx*dx+dy*dy+dz*dz);
        vec3 f = renderer.CameraForward();
        double align = (dx*f.x + dy*f.y + dz*f.z) / std::max(d, 1e-12);
        std::cerr << "[bring] radius " << rad << " AU, distance " << d
                  << " AU, ratio " << d/std::max(rad,1e-12)
                  << ", forward-alignment " << align
                  << ", angular size " << 2.0*std::atan2(rad,d)*57.2957795 << " deg\n";
      }
      // Harness gate: recolour every cloud MID-SESSION at frame 2, exactly what
      // the inspector's temperature slider does — verifies live property edits.
      if (const char* et = std::getenv("EDIT_TEMP"); et && cmpFrame == 2)
        for (auto& c : clouds) if (c) c->temperature = (float)std::atof(et);
      // Same, but ONLY clouds outside the universe (member == false).
      if (const char* eo = std::getenv("EDIT_TEMP_OUT"); eo && cmpFrame == 2)
        for (auto& c : clouds) if (c && !c->universeMember)
          c->temperature = (float)std::atof(eo);
      if (cmpFrame == cmpWait) {   // let buffers/scene settle first
        // RT captures stay 360p (the compute path is slow). The RASTER capture is
        // 1280x720 because that is the USER'S VIEWPORT SIZE and the height every
        // project's look is calibrated at (`spriteRefHeight` = 720), so a harness
        // capture and what the user actually sees are the same image.
        //
        // This matters more than it looks. Sprite sizes scale with render height
        // (see "Sprite sizes are a FRACTION OF RENDER HEIGHT" in CLAUDE.md), so a
        // capture at a different height has different sprite OVERLAP — thinner
        // dust, weaker haze — and overlap is most of the look. At the old 1600x900
        // default every capture was judged at 1.25x the user's height, which is
        // part of why artefacts the user could see plainly did not show up in a
        // harness image, and why 360p captures hid the lens's artefacts entirely.
        // CMP_W/CMP_H override the raster size; changing the HEIGHT changes the
        // look, so an A/B must hold it fixed.
        const int W = 640, H = 360;
        const int RW = std::getenv("CMP_W") ? std::atoi(std::getenv("CMP_W")) : 1280;
        const int RH = std::getenv("CMP_H") ? std::atoi(std::getenv("CMP_H")) : 720;
        // Optional camera offset (AU): --compare dx dy dz — for testing whether
        // structures stay attached to the scene (parallax) or swim with the camera.
        if (argc >= 5) {
          renderer.cameraTranslate[0] += std::atof(argv[2]);
          renderer.cameraTranslate[1] += std::atof(argv[3]);
          renderer.cameraTranslate[2] += std::atof(argv[4]);
        }
        // 1) Realistic (RT): accumulate RT objects, dispatch to snapshot, capture.
        renderer.rayTracerView = true;
        renderer.rayTracedObjects.clear(); renderer.rtDopplerObjects.clear();
        renderer.rtTriangles.clear(); renderer.rtNodes.clear();
        for (auto& o : physicsObjects)
          renderer.DrawPhysicsObject(o.renderedObject, o.data.mass, o.temperature,
                                     RtObjectType(o.shaderType), o.data.velocity, o.data.color);
        for (auto& c : clouds) {
          c->renderedObject.uploadTemperature(c->drawTemperature());
          c->renderedObject.uploadRenderMode(c->renderMode);
          renderer.Draw(c->renderedObject);
        }
        if (!std::getenv("RASTER_ONLY")) {
        renderer.DispatchRaytracer(384, 216);      // populate rtLastObjects (res discarded)
        renderer.rayTracerView = false;
        renderer.CaptureRTImageTo(W, H, "/tmp/cmp_rt.png");

        // Geodesic parity pair (same scene, small res — the march is slow): with
        // no black hole the ray escapes to a straight line, so geodesic output
        // must match Simple RT. Captured at matching resolution for diffing.
        if (!std::getenv("SKIP_GEO")) {
          renderer.CaptureRTImageTo(256, 144, "/tmp/cmp_rt_small.png");
          renderer.raytracerMethod = 1;
          renderer.CaptureRTImageTo(256, 144, "/tmp/cmp_geo.png");
          renderer.raytracerMethod = 0;
        }
        } else { renderer.rayTracerView = false; }   // RASTER_ONLY: skip all RT captures

        // 2) Performant (raster): draw the cinematic raster view + capture.
        if (std::getenv("SKIP_RASTER")) { std::cout << "[compare] wrote /tmp/cmp_rt.png (RT only)\n"; std::exit(0); }
        renderer.rayTracerView = false; renderer.realisticRasterView = true;
        computeLensFraming(RH);                // black-hole lens framing for the compare capture
        renderer.BeginRecordRaster(RW, RH);
        renderer.DrawSkybox(skybox);
        for (auto& o : physicsObjects)
          renderer.DrawPhysicsObject(o.renderedObject, o.data.mass, o.temperature,
                                     RtObjectType(o.shaderType), o.data.velocity, o.data.color);
        std::vector<int> cmpOrder;
        BuildCloudDrawOrder(clouds, renderer.cameraTranslate, cmpOrder);
        for (int ci : cmpOrder) drawCloudRO(clouds[ci].get());
        for (int ci : cmpOrder) renderer.DrawCloudDust(clouds[ci]->renderedObject);
        for (auto& obj : physicsObjects) {
          renderer.DrawAtmosphere(obj);
          renderer.DrawRings(obj);
        }
        renderer.BeginNebulaPass();
        for (int ni : NebulaDrawOrder(physicsObjects, renderer)) {
          PhysicsObject& obj = physicsObjects[ni];
          const int sc = obj.nebula.sourceCloud;
          const bool ok = sc >= 0 && sc < (int)clouds.size() && clouds[sc];
          renderer.DrawNebula(obj, ok ? &clouds[sc]->renderedObject.particles() : nullptr,
                              ok ? &clouds[sc]->rotationDeg : nullptr);
        }
        renderer.EndNebulaPass();
        renderer.DrawLanding(physicsObjects);
        renderer.DrawImpacts(physicsObjects);     // after the ground view's sky, or its air covers them
        renderer.SetImagePath("/tmp/cmp_raster.png");
        renderer.CaptureRecordRasterImage(RW, RH);
        renderer.EndRecordRaster();
        std::cout << "[compare] wrote /tmp/cmp_rt.png and /tmp/cmp_raster.png\n";
        // Harness gate: save the scene as a project before exiting, so
        // save/load round-trips can be verified headlessly.
        if (const char* sp = std::getenv("SAVE_PROJECT")) {
          std::strncpy(renderer.projectFileBuf, sp, sizeof(renderer.projectFileBuf) - 1);
          renderer.projectFileBuf[sizeof(renderer.projectFileBuf) - 1] = '\0';
          if (cb.saveProject) cb.saveProject();
          std::cout << "[compare] saved project to " << sp << "\n";
        }
        std::exit(0);
      }
    }

    // UNIVERSE_TEST=<galaxies>: build a procedural universe once at startup so
    // generation can be exercised without the GUI.
    {
      static bool uniTested = false;
      const char* ut = std::getenv("UNIVERSE_TEST");
      if (ut && !uniTested) {
        uniTested = true;
        int n = std::atoi(ut);
        if (n > 0) renderer.universeGalaxyCount = n;
        if (const char* sp = std::getenv("UNIVERSE_STARS"))
          renderer.universeStarsPerGalaxy = std::atoi(sp);
        if (const char* rr = std::getenv("UNIVERSE_RADIUS"))
          renderer.universeForm.radiusGly = (float)std::atof(rr);
        renderer.universeForm.variety = 0.0f;       // the harness universe stays plain unless asked
        renderer.universeForm.clustersPerGalaxy = 0;
        if (const char* cc = std::getenv("UNIVERSE_CLUSTERS"))
          renderer.universeForm.clustersPerGalaxy = std::atoi(cc);
        if (const char* vv = std::getenv("UNIVERSE_VARIETY"))
          renderer.universeForm.variety = (float)std::atof(vv);
        if (renderer.universeCreate) renderer.universeCreate(renderer.universeForm);
        // Park the camera beside the first generated galaxy so the near end of
        // the LOD can be exercised without hunting for one by hand.
        if (!clouds.empty()) {
          // UNIVERSE_PARK=<gi> parks at that generated galaxy instead of the last.
          size_t parkAt = clouds.size() - 1;
          if (const char* pk = std::getenv("UNIVERSE_PARK")) {
            const int want = std::atoi(pk);
            for (size_t q = 0; q < clouds.size(); ++q)
              if (clouds[q]->uniIndex == want && clouds[q]->uniRecord >= 0) parkAt = q;
          }
          const auto& gal = *clouds[parkAt];
          {
            const auto& gd = gal.renderedObject.galaxyDesc;
            std::cout << "[universe] parked galaxy " << gal.uniIndex << " type " << (int)gd.type << " arms " << gd.arms
                      << " incl " << gd.inclination << " radius " << gd.radius << "\n";
          }
          const auto& ch = gal.renderedObject.starChunks;
          if (!ch.empty()) {
            // Galaxy position is the CLOUD's (double); chunk centres are local.
            // UNIVERSE_CAM_DIST=<AU> parks the camera at an ABSOLUTE distance
            // instead (e.g. 8 AU = deep inside the core), which is the regime
            // where camera precision and the near-field passes actually bite.
            double back = ch[0].extent * 2.5;
            if (const char* cd = std::getenv("UNIVERSE_CAM_DIST")) back = std::atof(cd);
            // With UNIVERSE_PARK the aim is the galaxy's own centre and the
            // distance is in its radii; the old path aims at its first chunk.
            const bool aimCentre = std::getenv("UNIVERSE_PARK") != nullptr;
            if (aimCentre) back = (double)gal.renderedObject.galaxyDesc.radius * (std::getenv("UNIVERSE_CAM_DIST") ? back : 2.2);
            const double ax = aimCentre ? 0.0 : (double)ch[0].center.x, ay = aimCentre ? 0.0 : (double)ch[0].center.y,
                         az = aimCentre ? 0.0 : (double)ch[0].center.z;
            renderer.cameraTranslate[0] = gCamAnchor[0] - (gal.position.x + ax);
            renderer.cameraTranslate[1] = gCamAnchor[1] - (gal.position.y + ay);
            renderer.cameraTranslate[2] = gCamAnchor[2] - (gal.position.z + az) - back;
            std::cout << "[universe] camera parked at a galaxy, extent "
                      << ch[0].extent << " AU, dist " << back << " AU\n";
            // UNIVERSE_PHYS enables physics on the FIRST galaxies, which the
            // camera is never parked at — so an A/B of "what does enabling
            // physics do to the picture" compared two frames that did not
            // contain the promoted galaxy at all. This turns it on for the one
            // in frame, after the spawn, exactly as ticking the box does.
            if (std::getenv("UNIVERSE_PHYS_CAM"))
              clouds.back()->simulatePhysics = true;
            // UNIVERSE_SYSTEM=<AU> parks the camera that far from this galaxy's
            // FIRST generated star system instead. Systems sit anywhere in a
            // 1e9 AU disc, so there is no other way to reach one headlessly.
            // UNIVERSE_BODY=<kind>:<AU> parks the camera that far from this
            // galaxy's first body of that kind (star / planet), which is the
            // only way to inspect one headlessly.
            // UNIVERSE_BODY=<star|planet>:<AU> parks the camera that far from
            // this galaxy's FIRST notable star, or that star's first planet —
            // the same bodies the hierarchy offers, so what is tested is what
            // the user can actually reach.
            if (const char* bd = std::getenv("UNIVERSE_BODY")) {
              char kind[16] = {0}; double dist = 1.0;
              std::sscanf(bd, "%15[^:]:%lf", kind, &dist);
              const bool wantPlanet = (kind[0] == 'p');
              // n<k>:<radii> = the k-th body of the system, from that many of
              // its own radii; UNIVERSE_STAR picks which notable star (0-3).
              const int  nth = (kind[0] == 'n') ? std::atoi(kind + 1) : -1;
              int si = 0;
              if (const char* se = std::getenv("UNIVERSE_STAR")) si = std::clamp(std::atoi(se), 0, 3);
              std::vector<vec3> hs;
              GenerateGalaxyStars(gal.renderedObject.galaxyDesc, si + 1, hs, nullptr);
              std::vector<GalaxyContent> cc;
              if ((int)hs.size() > si) {
                GenerateStarSystem(gal.renderedObject.galaxyDesc, si,
                                   dvec3{(double)hs[si].x, (double)hs[si].y, (double)hs[si].z},
                                   4, cc, renderer.universeForm.variety);
              }
              if (nth >= 0)
                for (size_t q = 0; q < cc.size(); ++q)
                  std::cout << "[system] " << q << " kind " << (int)cc[q].kind << " r " << cc[q].radius
                            << " off " << cc[q].offset.x << "," << cc[q].offset.y << "," << cc[q].offset.z
                            << (cc[q].companion ? " companion" : "") << (cc[q].irregular ? " irregular" : "")
                            << (cc[q].moonOf >= 0 ? " moon" : "") << "\n";
              int qi = -1;
              for (const auto& g : cc) {
                ++qi;
                const bool isP = (g.kind == GalaxyContent::Kind::Planet);
                if (nth >= 0 ? (qi != nth) : (isP != wantPlanet)) continue;
                if (nth >= 0) dist *= (double)g.radius;
                // Anchor on the frame ORIGIN and keep the offset in the local
                // part — never collapse them. Summing origin + offset at 2e15
                // AU rounds to the nearest half AU, which is what made this
                // test park half an AU from the planet and see nothing.
                const dvec3 org{ gal.position.x + g.origin.x,
                                 gal.position.y + g.origin.y,
                                 gal.position.z + g.origin.z };
                gCamAnchor[0] = org.x; gCamAnchor[1] = org.y; gCamAnchor[2] = org.z;
                renderer.cameraTranslate[0] = -g.offset.x;
                renderer.cameraTranslate[1] = -g.offset.y;
                renderer.cameraTranslate[2] = -g.offset.z - dist;
                std::cout << "[universe] parked " << dist << " AU from a "
                          << (wantPlanet ? "planet" : "star")
                          << ", radius " << g.radius << " AU\n";
                break;
              }
            }
            if (const char* sd = std::getenv("UNIVERSE_SYSTEM")) {
              UniverseParams cp;
              cp.centralBlackHoles = true; cp.nebulaePerGalaxy = 2;
cp.planetsPerSystem = 4;
              std::vector<GalaxyContent> cc;
              GenerateGalaxyContents(gal.renderedObject.galaxyDesc, cp, cc);
              for (const auto& g : cc) {
                if (g.kind != GalaxyContent::Kind::Star) continue;
                const double d = std::atof(sd);
                gCamAnchor[0] = gal.position.x + g.origin.x;
                gCamAnchor[1] = gal.position.y + g.origin.y;
                gCamAnchor[2] = gal.position.z + g.origin.z;
                renderer.cameraTranslate[0] = 0.0;
                renderer.cameraTranslate[1] = 0.0;
                renderer.cameraTranslate[2] = -d;
                std::cout << "[universe] camera parked " << d
                          << " AU from a star system\n";
                break;
              }
            }
          }
        }
      }
    }

    // Unbind the editor viewport FBO before the secondary pass and UI
    renderer.UnbindViewportFBO();
    PerfMark("resolve + post (main)");

    // ── Secondary (PiP) render pass ─────────────────────────────────────────
    // Renders the OTHER view (rasterizer or raytracer) into the PiP FBO.
    // BeginSecondaryPass flips rayTracerView and binds the FBO.
    if (!renderer.exploring() && renderer.pipVisible) {
    renderer.BeginSecondaryPass();
    computeLensFraming(renderer.GetFbHeight());   // lens framing for the SECONDARY (cinematic) camera

    // Re-draw all objects into the FBO (no physics, just rendering)
    renderer.DrawSkybox(skybox);
    { PerfScope secScope("second view: bodies");
    renderer.BeginImpostorBatch();
    for (int i = 0; i < (int)physicsObjects.size(); i++) {
      float objType = RtObjectType(physicsObjects[i].shaderType);
      renderer.DrawPhysicsObject(physicsObjects[i].renderedObject,
                                 physicsObjects[i].data.mass,
                                 physicsObjects[i].temperature,
                                 objType,
                                 physicsObjects[i].data.velocity,
                                 physicsObjects[i].data.color);
      lineObjects[i].Update(renderer);
    }
    renderer.FlushImpostorBatch();
    }
    if (grid.has_value() && currentGrid.visible)
      grid->Update(renderer, physData);
    static std::vector<int> secOrder;
    { PerfScope secScope("second view: clouds");
    BuildCloudDrawOrder(clouds, renderer.cameraTranslate, secOrder);
    renderer.FarCacheBeginPass(1);
    for (int ci : secOrder) if (!farFrozen(clouds[ci].get())) drawCloudRO(clouds[ci].get());
    farDustLoop(secOrder);
    renderer.FarCacheEndPass();
    }
    { PerfScope secScope("second view: air and rings");
    for (auto& obj : physicsObjects) {
      renderer.DrawAtmosphere(obj);
      renderer.DrawRings(obj);
    }
    renderer.DrawImpacts(physicsObjects);
    }
    if (const std::vector<int> nebOrder = NebulaDrawOrder(physicsObjects, renderer); !nebOrder.empty()) {
    renderer.BeginNebulaPass();
    for (int ni : nebOrder) {
      PhysicsObject& obj = physicsObjects[ni];
      const int sc = obj.nebula.sourceCloud;
      const bool ok = sc >= 0 && sc < (int)clouds.size() && clouds[sc];
      renderer.DrawNebula(obj, ok ? &clouds[sc]->renderedObject.particles() : nullptr,
                          ok ? &clouds[sc]->rotationDeg : nullptr);
    }
    renderer.EndNebulaPass();
    }
    background.Update(renderer);

    // If secondary view is raytraced, dispatch compute + blit into the PiP FBO
    if (renderer.rayTracerView && !renderer.recFrameActive) {
      int pw = renderer.GetRtLiveWidth();
      int ph = renderer.GetRtLiveHeight();
      if (pw <= 0 || ph <= 0) {
        pw = renderer.GetFbWidth();
        ph = renderer.GetFbHeight();
      } else if (renderer.GetFbHeight() > 0) {
        pw = std::max(16, (int)std::lround((double)ph * renderer.GetFbWidth() / renderer.GetFbHeight()));
      }
      renderer.DispatchRaytracer(pw, ph);
      renderer.BlitRaytracerToScreen();
    }

    renderer.EndSecondaryPass();
    }   // !exploring(): exploration has no PiP, so no secondary pass
    PerfMark("cinematic view pass");

    // ── Explore search preview pass ──────────────────────────────────────────
    // The scene from where Travel would put you, for the search's details pane.
    // Only for a few frames after the selection changes (the renderer decides).
    if (renderer.exploring() && renderer.ExplorePreviewWanted() &&
        renderer.BeginExplorePreviewPass(physicsObjects, clouds)) {
      computeLensFraming(renderer.GetFbHeight());
      renderer.DrawSkybox(skybox);
      for (int i = 0; i < (int)physicsObjects.size(); i++) {
        float objType = RtObjectType(physicsObjects[i].shaderType);
        renderer.DrawPhysicsObject(physicsObjects[i].renderedObject,
                                   physicsObjects[i].data.mass,
                                   physicsObjects[i].temperature,
                                   objType,
                                   physicsObjects[i].data.velocity,
                                   physicsObjects[i].data.color);
      }
      static std::vector<int> prevOrder;
      BuildCloudDrawOrder(clouds, renderer.cameraTranslate, prevOrder);
      for (int ci : prevOrder) drawCloudRO(clouds[ci].get());
      for (int ci : prevOrder) renderer.DrawCloudDust(clouds[ci]->renderedObject);
      for (auto& obj : physicsObjects) {
        renderer.DrawAtmosphere(obj);
        renderer.DrawRings(obj);
      }
      renderer.DrawImpacts(physicsObjects);
      renderer.BeginNebulaPass();
      for (int ni : NebulaDrawOrder(physicsObjects, renderer)) {
        PhysicsObject& obj = physicsObjects[ni];
        const int sc = obj.nebula.sourceCloud;
        const bool ok = sc >= 0 && sc < (int)clouds.size() && clouds[sc];
        renderer.DrawNebula(obj, ok ? &clouds[sc]->renderedObject.particles() : nullptr,
                            ok ? &clouds[sc]->rotationDeg : nullptr);
      }
      renderer.EndNebulaPass();
      background.Update(renderer);
      renderer.EndExplorePreviewPass();
    }
    // ── End secondary pass ──────────────────────────────────────────────────

    // ── Cloud creator: cinematic preview ─────────────────────────────────────
    // Only while that view is showing and something changed (the window asks).
    // PROCGEN_TEST=<0 sculpt|1 galaxy|2 file>: open the creator on that mode in
    // its cinematic view and dump the preview to /tmp/procgen_preview_WxH.rgba, so
    // the off-screen pass can be checked without the UI.
    static const char* procTest = std::getenv("PROCGEN_TEST");
    if (procTest) procGen.debugShowCinematic(std::atoi(procTest));
    if (!renderer.exploring() && procGen.wantsCinematic()) {
      if (!previewCloud || previewCloudGen != procGen.previewGeneration()) {
        previewCloud = std::make_unique<CloudObject>(vec3{0, 0, 0}, procGen.previewParticles());
        previewCloudGen = procGen.previewGeneration();
      }
      double camPos[3]; float fov = 45.0f;
      procGen.cinematicCamera(camPos, fov);
      if (renderer.BeginCloudPreviewPass(camPos, fov)) {
        gLfCount = 0;                               // no black hole bends a cloud that is not in the scene
        RenderedObject& ro = previewCloud->renderedObject;
        const float temp = procGen.appearanceTemperature();
        const int   rmode = procGen.appearanceRenderMode();
        ro.coordinates = dvec3{0.0, 0.0, 0.0};
        ro.rotationDeg = vec3{0.0f, 0.0f, 0.0f};
        ro.look        = procGen.appearanceLook();
        ro.cacheAppearance(temp, rmode);
        ro.uploadNebulaScatterScale(previewCloud->nebulaScatterScale);
        ro.uploadParticleSizeSpread(previewCloud->particleSizeSpread);
        ro.uploadTemperature(temp);
        ro.uploadRenderMode(rmode);
        renderer.UploadCloudLook(ro);
        renderer.Draw(ro);
        renderer.DrawCloudDust(ro);
        renderer.EndCloudPreviewPass();
        procGen.cinematicDrawn(renderer.cloudPreviewTex, renderer.cloudPreviewW, renderer.cloudPreviewH);
        if (procTest) {
          std::vector<unsigned char> px((size_t)renderer.cloudPreviewW * renderer.cloudPreviewH * 4);
          glBindTexture(GL_TEXTURE_2D, renderer.cloudPreviewTex);
          glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
          // Raw RGBA, bottom row first, with the size in the name; the test reads it back.
          char nm[96];
          std::snprintf(nm, sizeof(nm), "/tmp/procgen_preview_%dx%d.rgba", renderer.cloudPreviewW, renderer.cloudPreviewH);
          if (FILE* f = std::fopen(nm, "wb")) { std::fwrite(px.data(), 1, px.size(), f); std::fclose(f); }
        }
      }
    }

    // Draw all UI panels
    PerfMark("previews");
    renderer.DrawUI(physicsObjects, clouds, cb);
    history.Draw();
    PerfMark("ui build");

    // Procedural cloud generator (standalone window, opened from Cloud spawn tab)
    if (!renderer.exploring()) {
      if (renderer.showProceduralGen) procGen.open = true;
      procGen.draw();
      renderer.showProceduralGen = procGen.open;
    }

    if (!renderer.UpdateInputs()) {
      std::cout << "Exiting\n";
      return 0;
    }

    // Timeline playhead — owned by the renderer so keyframes can be placed
    // before any simulation has run. It follows the sim while playing.
    unsigned int curFrame = renderer.timelinePlayhead;

    // Selection routing for keyframe capture: a selected non-simulated object
    // or cloud takes priority, then a spawned camera, then the freecam.
    int selCamIdx   = renderer.SelectedCameraIndex();
    int selObjIdx   = renderer.SelectedObjectIndex();
    if (selObjIdx >= (int)physicsObjects.size()) selObjIdx = -1;
    int selCloudIdx = renderer.SelectedCloudIndex();
    bool objKf   = selObjIdx >= 0 && !physicsObjects[selObjIdx].simulatePhysics;
    bool cloudKf = selCloudIdx >= 0 && selCloudIdx < (int)clouds.size() &&
                   clouds[selCloudIdx] && !clouds[selCloudIdx]->simulatePhysics;

    // ── Handle camera keyframe capture request ─────────────────────────────
    if (renderer.captureRequested) {
      renderer.captureRequested = false;
      if (objKf) {
        auto& o = physicsObjects[selObjIdx];
        Renderer::InsertTransformKeyframe(o.keyframes, curFrame, o.data.position, o.rotationDeg);
      } else if (cloudKf) {
        auto* c = clouds[selCloudIdx].get();
        Renderer::InsertTransformKeyframe(c->keyframes, curFrame,
                                          dvec3(c->position.x, c->position.y, c->position.z),
                                          c->rotationDeg);
      } else if (selCamIdx >= 0) {
        renderer.InsertSceneCameraKeyframe(selCamIdx, curFrame, physicsObjects, clouds);
      } else {
        renderer.InsertCameraKeyframe(curFrame, physicsObjects, clouds);
      }
    }

    // ── Handle camera keyframe clear request ────────────────────────────────
    if (renderer.clearCaptureRequested) {
      renderer.clearCaptureRequested = false;
      if (objKf) {
        Renderer::RemoveNearestKeyframe(physicsObjects[selObjIdx].keyframes, curFrame);
      } else if (cloudKf) {
        Renderer::RemoveNearestKeyframe(clouds[selCloudIdx]->keyframes, curFrame);
      } else if (selCamIdx >= 0) {
        renderer.RemoveSceneCameraKeyframe(selCamIdx, curFrame);
      } else {
        renderer.RemoveCameraKeyframe(curFrame);
      }
    }

    // ── Handle recording keyframe requests ─────────────────────────────────
    if (renderer.recStartRequested) {
      renderer.recStartRequested = false;
      renderer.recStartFrame = (int)renderer.timelinePlayhead;
    }
    if (renderer.recStopRequested) {
      renderer.recStopRequested = false;
      renderer.recStopFrame = (int)renderer.timelinePlayhead;
    }

    // ── Record button / R key (unified): start or stop recording ──────────
    // Starting always plays forward; if a start marker is set, jump there first;
    // if a stop marker is set, recording auto-stops there.
    if (renderer.recordToggleRequested) {
      renderer.recordToggleRequested = false;
      if (renderer.IsRecording()) {
        renderer.StopRecording();
      } else {
        if (renderer.recStartFrame >= 0) {
          renderer.GoToFrame(physicsObjects, clouds, (unsigned int)renderer.recStartFrame);
          renderer.timelinePlayhead = (unsigned int)renderer.recStartFrame;
        }
        renderer.StartRecording();
        renderer.paused = false;
        renderer.playingForward = true;
      }
    }

    // ── Auto-stop recording when the playhead reaches the stop marker ──────
    if (!renderer.paused && renderer.IsRecording() && renderer.recStopFrame >= 0
        && (int)renderer.timelinePlayhead >= renderer.recStopFrame) {
      renderer.StopRecording();
      renderer.paused = true;
    }

    audio::Update();
    if (audio::TakeVolumeDirty()) renderer.SaveAppSettings();
    if (!renderer.IsRecording() && !renderer.ExploreRecording()) audio::DrawPlayer(renderer.exploring());
    renderer.EndFrame();
  }

  return 0;
}
