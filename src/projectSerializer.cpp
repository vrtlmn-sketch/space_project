#include "projectSerializer.h"
#include <fstream>
#include <iostream>
#include <cstring>
#include "projectJson.h"
#include "units.h"

using json = nlohmann::json;

// ─── Helpers ─────────────────────────────────────────────────────────────────

// A cloud's own look: only the settings it has been given are written, so a
// cloud that follows the project writes nothing and old files read back as
// "follows the project".
static nlohmann::json cloudLookToJson(const CloudLook& l) {
  nlohmann::json j = nlohmann::json::object();
  for (int k = 0; k < CloudLook::Count; ++k) if (l.has(k)) j[CloudLookName(k)] = l.v[k];
  return j;
}
static CloudLook jsonToCloudLook(const nlohmann::json& parent) {
  CloudLook l;
  if (!parent.contains("look") || !parent["look"].is_object()) return l;
  const auto& j = parent["look"];
  for (int k = 0; k < CloudLook::Count; ++k)
    if (j.contains(CloudLookName(k)) && j[CloudLookName(k)].is_number()) l.set(k, j[CloudLookName(k)].get<float>());
  return l;
}

static json vec3ToJson(const vec3& v) {
  return json::array({v.x, v.y, v.z});
}
static vec3 jsonToVec3(const json& j) {
  return vec3{j[0].get<float>(), j[1].get<float>(), j[2].get<float>()};
}
// A procedural surface. Every key falls back to the struct default, so a
// recipe saved before a dial existed loads with that dial at its default.
static json surfaceToJson(const SurfaceRecipe& r) {
  return json{
    {"seed", r.seed}, {"enabled", r.enabled},
    {"erosion", r.erosion}, {"sediment", r.sediment}, {"rocks", r.rocks}, {"plants", r.plants},
    {"continents", r.continents}, {"continentScale", r.continentScale},
    {"mountains", r.mountains}, {"mountainScale", r.mountainScale},
    {"roughness", r.roughness}, {"relief", r.relief},
    {"craters", r.craters}, {"craterSize", r.craterSize}, {"craterDepth", r.craterDepth},
    {"bands", r.bands}, {"bandCount", r.bandCount}, {"storms", r.storms},
    {"liquid", r.liquid}, {"seaLevel", r.seaLevel}, {"liquidDepth", r.liquidDepth}, {"ice", r.ice},
    {"colLow", vec3ToJson(r.colLow)}, {"colMid", vec3ToJson(r.colMid)}, {"colHigh", vec3ToJson(r.colHigh)},
    {"colIce", vec3ToJson(r.colIce)}, {"colLiquid", vec3ToJson(r.colLiquid)},
    {"colTint", vec3ToJson(r.colTint)}, {"tint", r.tint}, {"tintScale", r.tintScale},
    {"colHemi", vec3ToJson(r.colHemi)}, {"hemi", r.hemi},
    {"axes", vec3ToJson(r.axes)}, {"lumps", r.lumps}, {"lumpScale", r.lumpScale}, {"ridge", r.ridge}
  };
}
static SurfaceRecipe jsonToSurface(const json& j) {
  SurfaceRecipe r, d;
  r.enabled = j.value("enabled", true);      // false: a pictured planet's ground, used only when landed
  r.erosion = j.value("erosion", d.erosion); r.sediment = j.value("sediment", d.sediment); r.rocks = j.value("rocks", d.rocks); r.plants = j.value("plants", d.plants);
  auto col = [&](const char* k, const vec3& def) { return j.contains(k) ? jsonToVec3(j[k]) : def; };
  r.seed = j.value("seed", d.seed);
  r.continents = j.value("continents", d.continents); r.continentScale = j.value("continentScale", d.continentScale);
  r.mountains = j.value("mountains", d.mountains);    r.mountainScale = j.value("mountainScale", d.mountainScale);
  r.roughness = j.value("roughness", d.roughness);    r.relief = j.value("relief", d.relief);
  r.craters = j.value("craters", d.craters);          r.craterSize = j.value("craterSize", d.craterSize);
  r.craterDepth = j.value("craterDepth", d.craterDepth);
  r.bands = j.value("bands", d.bands); r.bandCount = j.value("bandCount", d.bandCount); r.storms = j.value("storms", d.storms);
  r.liquid = j.value("liquid", d.liquid); r.seaLevel = j.value("seaLevel", d.seaLevel);
  r.liquidDepth = j.value("liquidDepth", d.liquidDepth); r.ice = j.value("ice", d.ice);
  r.colLow = col("colLow", d.colLow); r.colMid = col("colMid", d.colMid); r.colHigh = col("colHigh", d.colHigh);
  r.colIce = col("colIce", d.colIce); r.colLiquid = col("colLiquid", d.colLiquid);
  r.colTint = col("colTint", d.colTint); r.tint = j.value("tint", d.tint); r.tintScale = j.value("tintScale", d.tintScale);
  r.colHemi = col("colHemi", d.colHemi); r.hemi = j.value("hemi", d.hemi);
  r.axes = col("axes", d.axes); r.lumps = j.value("lumps", d.lumps);
  r.lumpScale = j.value("lumpScale", d.lumpScale); r.ridge = j.value("ridge", d.ridge);
  return r;
}

static json dvec3ToJson(const dvec3& v) {
  return json::array({v.x, v.y, v.z});
}
static dvec3 jsonToDVec3(const json& j) {
  return dvec3{j[0].get<double>(), j[1].get<double>(), j[2].get<double>()};
}

// Transform keyframes (shared by cameras and non-simulated objects/clouds).
// ONE writer and ONE reader for every lane. The freecam and spawned-camera
// lanes used to inline their own copies, which is how a new per-key field
// would have silently gone missing from two of the five sites.
static json keyframeToJson(const CameraKeyframe& kf) {
  json j = {
    {"frame",    kf.frame},
    {"pos",      json::array({kf.pos[0], kf.pos[1], kf.pos[2]})},
    {"rotation", kf.rotation}, {"pitch", kf.pitch}, {"roll", kf.roll}, {"zoom", kf.zoom},
    {"smooth",   kf.smooth},
    // Exact aim matrix (row-major 3x3) — restored directly on playback so deep
    // zoom doesn't drift off target via the Euler round-trip.
    {"m", json::array({kf.m[0],kf.m[1],kf.m[2],kf.m[3],kf.m[4],kf.m[5],kf.m[6],kf.m[7],kf.m[8]})}
  };
  if (kf.tie) {                      // what it belongs to; keys of the scene are written as before
    json t = { {"kind", kf.tie == 2 ? "cloud" : "body"}, {"name", kf.tieName}, {"at", json::array({kf.rel[0], kf.rel[1], kf.rel[2]})} };
    if (kf.tieNth) t["nth"] = kf.tieNth;
    if (kf.grounded) t["aim"] = json(std::vector<float>(kf.relM, kf.relM + 9));
    j["with"] = t;
  }
  return j;
}
// `zoomDefault`: cameras fall back to 45 (FOV), object lanes to 0 (unused).
static CameraKeyframe jsonToKeyframe(const json& kf, float zoomDefault) {
  CameraKeyframe cf;
  cf.frame    = kf.value("frame", 0u);
  cf.rotation = kf.value("rotation", 0.0f);
  cf.pitch    = kf.value("pitch", 0.0f);
  cf.roll     = kf.value("roll", 0.0f);
  cf.zoom     = kf.value("zoom", zoomDefault);
  // A key saved before smoothing existed plays back exactly as it did then:
  // 0 = the original linear segment. New keys default to 1 in the struct.
  cf.smooth   = kf.value("smooth", 0.0f);
  if (kf.contains("pos") && kf["pos"].is_array() && kf["pos"].size() >= 3) {
    cf.pos[0] = kf["pos"][0].get<double>();
    cf.pos[1] = kf["pos"][1].get<double>();
    cf.pos[2] = kf["pos"][2].get<double>();
  }
  if (kf.contains("m") && kf["m"].is_array() && kf["m"].size() >= 9) {
    for (int i = 0; i < 9; ++i) cf.m[i] = kf["m"][i].get<float>();
    cf.mValid = true;   // exact aim available (see keyframeToJson)
  }
  if (kf.contains("with") && kf["with"].is_object()) {
    const json& t = kf["with"];
    if (t.contains("at") && t["at"].is_array() && t["at"].size() >= 3) {
      cf.tie     = t.value("kind", "body") == "cloud" ? 2 : 1;
      cf.tieName = t.value("name", "");
      cf.tieNth  = t.value("nth", 0);
      for (int i = 0; i < 3; ++i) cf.rel[i] = t["at"][i].get<double>();
      if (t.contains("aim") && t["aim"].is_array() && t["aim"].size() >= 9) {
        cf.grounded = true;
        for (int i = 0; i < 9; ++i) cf.relM[i] = t["aim"][i].get<float>();
      }
    }
  }
  return cf;
}
static json keyframesToJson(const std::vector<CameraKeyframe>& kfs) {
  json arr = json::array();
  for (const auto& kf : kfs) arr.push_back(keyframeToJson(kf));
  return arr;
}
static std::vector<CameraKeyframe> jsonToKeyframes(const json& arr, float zoomDefault = 0.0f) {
  std::vector<CameraKeyframe> out;
  if (!arr.is_array()) return out;
  for (const auto& kf : arr) out.push_back(jsonToKeyframe(kf, zoomDefault));
  return out;
}

// ─── One object, and the settings, as JSON ─────────────────────────────────────
// Used by Save and Load below, and by the edit history (history.cpp), which
// works out what an edit changed from the same description the file holds.
json ObjectToJson(const PhysicsObject& obj)
{
  json o;
  o["name"]        = obj.name;
  if (!obj.description.empty()) o["description"] = obj.description;
  o["mass"]        = obj.data.mass;
  o["position"]    = dvec3ToJson(obj.data.position);
  // Only written when it is actually used, so ordinary projects are unchanged.
  if (obj.localOffset.x != 0.0 || obj.localOffset.y != 0.0 || obj.localOffset.z != 0.0)
    o["localOffset"] = dvec3ToJson(obj.localOffset);
  o["velocity"]    = dvec3ToJson(obj.data.velocity);
  o["shaderType"]  = static_cast<int>(obj.shaderType);
  o["temperature"] = obj.temperature;
  o["rotation"]    = vec3ToJson(obj.rotationDeg);
  if (obj.rotationPeriodH != 0.0f) o["rotationPeriodH"] = obj.rotationPeriodH;
  if (obj.rotationPeriodH != 0.0f && obj.spinRad != 0.0) o["spin"] = std::fmod(obj.spinRad, 6.283185307179586);      // how far round it is, radians
  o["schwarzschildRadius"] = obj.schwarzschildRadius;
  {
    o["starContrast"] = obj.starSurface.contrast;
    o["starScale"]    = obj.starSurface.scale;
    o["starEvolve"]   = obj.starSurface.evolve;
    o["starSpots"]    = obj.starSurface.spots;
    o["starWarp"]     = obj.starSurface.warp;
  }
  o["color"]        = vec3ToJson(obj.data.color);
  o["texturePath"]  = obj.texturePath;
  o["visualRadius"] = obj.visualRadius;
  o["atmosphereEnabled"]   = obj.atmosphereEnabled;
  o["atmosphereHeight"]    = obj.atmosphereHeight;
  o["atmosphereFalloff"]   = obj.atmosphereFalloff;
  o["atmosphereIntensity"] = obj.atmosphereIntensity;
  o["atmosphereColor"]     = vec3ToJson(obj.atmosphereScatter);
  o["cloudsEnabled"]       = obj.cloudsEnabled;
  o["cloudCoverage"]       = obj.cloudCoverage;
  o["cloudScale"]          = obj.cloudScale;
  o["cloudBanded"]         = obj.cloudBanded;
  o["cloudTurbulence"]     = obj.cloudTurbulence;
  o["cloudSoftness"]       = obj.cloudSoftness;
  o["cloudAltitude"]       = obj.cloudAltitude;
  o["cloudWhiteness"]      = obj.cloudWhiteness;
  o["cloudDrift"]          = obj.cloudDrift;
  if (obj.cloudDrift > 0.0f && obj.cloudPhase != 0.0) o["cloudPhase"] = obj.cloudPhase;      // how far round the weather is, radians
  if (!obj.rings.empty()) {
    json ringsArr = json::array();
    for (const auto& rg : obj.rings) {
      json r;
      r["enabled"]           = rg.enabled;
      r["name"]              = rg.name;
      r["innerRadius"]       = rg.innerRadius;
      r["outerRadius"]       = rg.outerRadius;
      r["orientation"]       = vec3ToJson(rg.orientation);
      r["tilt"]              = rg.tilt;
      r["warp"]              = rg.warp;
      r["thickness"]         = rg.thickness;
      r["verticalFalloff"]   = rg.verticalFalloff;
      r["edgeSoftness"]      = rg.edgeSoftness;
      r["opacity"]           = rg.opacity;
      r["banding"]           = rg.banding;
      r["gapCount"]          = rg.gapCount;
      r["gapWidth"]          = rg.gapWidth;
      r["gapDepth"]          = rg.gapDepth;
      r["zoneContrast"]      = rg.zoneContrast;
      r["detail"]            = rg.detail;
      r["seed"]              = rg.seed;
      r["color"]             = vec3ToJson(rg.color);
      r["colorOuter"]        = vec3ToJson(rg.colorOuter);
      r["eccentricity"]      = rg.eccentricity;
      r["eccentricityAngle"] = rg.eccentricityAngle;
      r["centerOffset"]      = vec3ToJson(rg.centerOffset);
      ringsArr.push_back(r);
    }
    o["rings"] = ringsArr;
  }
  if (obj.shaderType == ObjectType::Nebula) {
    o["nebula"] = {
      {"seed", obj.nebula.seed}, {"palette", obj.nebula.palette}, {"emission", obj.nebula.emission},
      {"excitation", obj.nebula.excitation}, {"dust", obj.nebula.dust}, {"detail", obj.nebula.detail},
      {"density", obj.nebula.density}, {"lights", obj.nebula.lights}, {"steps", obj.nebula.steps},
      {"extent", json::array({obj.nebula.extent[0], obj.nebula.extent[1], obj.nebula.extent[2]})},
      {"volumeRes", obj.nebula.volumeRes}, {"sourceCloud", obj.nebula.sourceCloud}
    };
  }
  o["simulatePhysics"]     = obj.simulatePhysics;
  if (!obj.simulateCollision) o["simulateCollision"] = false;       // on unless turned off
  if (obj.innerHeat >= 0.0f) o["innerHeat"] = obj.innerHeat;
  if (obj.airDensity >= 0.0f) o["airDensity"] = obj.airDensity;
  o["keyframes"]           = keyframesToJson(obj.keyframes);
  o["meshPath"]            = obj.meshPath;
  o["normalMapPath"]       = obj.normalMapPath;
  o["nightMapPath"]        = obj.nightMapPath;
  o["normalMapStrength"]   = obj.normalMapStrength;
  o["nightMapStrength"]    = obj.nightMapStrength;
  {
    SurfaceRecipe a = obj.surface, def; a.enabled = false;
    const bool touched = SurfaceHash(a) != SurfaceHash(def) || a.erosion != def.erosion
                      || a.sediment != def.sediment || a.rocks != def.rocks || a.plants != def.plants;
    if (obj.surface.enabled || touched) o["surface"] = surfaceToJson(obj.surface);
  }
  return o;
}

json SettingsToJson(const SceneSettings& settings)
{
  json s;
  // Camera
  s["camX"]        = settings.camX;
  s["camY"]        = settings.camY;
  s["camZ"]        = settings.camZ;
  s["camRotation"] = settings.camRotation;
  s["camPitch"]    = settings.camPitch;
  s["camRoll"]     = settings.camRoll;
  s["camZoom"]     = settings.camZoom;

  // Render mode
  s["raytracerMethod"]  = settings.raytracerMethod;
  if (settings.editorViewport >= 0) s["editorViewport"] = settings.editorViewport != 0;
  s["cinematicFullscreen"]  = settings.cinematicFullscreen;
  s["cinematicViewEnabled"] = settings.cinematicViewEnabled;
  s["cinematicRaster"]      = settings.cinematicRaster;

  // Doppler
  s["dopplerMode"]         = settings.dopplerMode;
  s["dopplerVelScale"]     = settings.dopplerVelScale;
  s["dopplerBrightnessStr"]= settings.dopplerBrightnessStr;
  s["dopplerColorStr"]     = settings.dopplerColorStr;

  // Spheremap
  s["backgroundColor"]   = vec3ToJson(settings.backgroundColor);
  s["backgroundLevel"]   = settings.backgroundLevel;
  s["spheremapEnabled"]  = settings.spheremapEnabled;
  s["spheremapExposure"] = settings.spheremapExposure;
  s["spheremapPath"]     = settings.spheremapPath;

  // Quality
  s["nebulaDetail"]    = settings.nebulaDetail;
  s["rtMaxBounces"]    = settings.rtMaxBounces;
  s["rtMaxSteps"]      = settings.rtMaxSteps;
  s["rtLiveResPreset"] = settings.rtLiveResPreset;
  s["rtLiveWidth"]     = settings.rtLiveWidth;
  s["rtLiveHeight"]    = settings.rtLiveHeight;
  s["rasterLiveResPreset"] = settings.rasterLiveResPreset;
  s["rasterLiveWidth"]     = settings.rasterLiveWidth;
  s["rasterLiveHeight"]    = settings.rasterLiveHeight;
  s["rtExposure"]        = settings.rtExposure;
  s["bloomStrength"]     = settings.bloomStrength;
  s["bloomThreshold"]    = settings.bloomThreshold;
  s["edgeLightStrength"] = settings.edgeLightStrength;
  s["edgeBody"]   = settings.edgeBody;
  s["edgeReach"]  = settings.edgeReach;
  s["edgeShadow"] = settings.edgeShadow;
  s["spikeStrength"]     = settings.spikeStrength;
  s["spikeCount"]        = settings.spikeCount;
  s["spikeAngle"]        = settings.spikeAngle;
  s["spikeLength"]       = settings.spikeLength;
  s["spikeDecay"]        = settings.spikeDecay;
  s["spikeSecondary"]    = settings.spikeSecondary;
  s["spikeChroma"]       = settings.spikeChroma;
  s["unresolvedStrength"] = settings.unresolvedStrength;
  s["lensingEnabled"]    = settings.lensingEnabled;
  s["lensMaxStretch"]    = settings.lensMaxStretch;
  s["lensMaxSprite"]     = settings.lensMaxSprite;
  s["lensHazeArc"]       = settings.lensHazeArc;
  s["spriteRefHeight"]   = settings.spriteRefHeight;
  s["unresolvedSize"]    = settings.unresolvedSize;
  s["resolvedCut"]       = settings.resolvedCut;
  s["gasStrength"]       = settings.gasStrength;
  s["impostorStrength"]  = settings.impostorStrength;
  s["farFalloff"]        = settings.farFalloff;
  s["rtCloudPointCap"]   = settings.rtCloudPointCap;
  s["dustStrength"]      = settings.dustStrength;
  s["dustReddening"]     = settings.dustReddening;
  s["dustWeave"]         = settings.dustWeave;
  s["armLight"]          = settings.armLight;
  s["laneThin"]          = settings.laneThin;
  s["laneJoin"]          = settings.laneJoin;
  s["glowJoin"]          = settings.glowJoin;
  s["dustFlat"]          = settings.dustFlat;
  s["dustTear"]          = settings.dustTear;
  s["pointSharp"]        = settings.pointSharp;
  s["grain"]             = settings.grain;
  s["coreGlow"]          = settings.coreGlow;
  s["knots"]             = settings.knots;
  s["armBias"]           = settings.armBias;
  s["starsFront"]        = settings.starsFront;
  s["dustDarkest"]       = settings.dustDarkest;
  s["dustSettle"]        = settings.dustSettle;
  s["popColour"]         = settings.popColour;
  s["starLumSpread"]     = settings.starLumSpread;
  s["spikeThreshold"]    = settings.spikeThreshold;
  s["starFieldStops"]    = settings.starFieldStops;
  s["pointObjectStops"]  = settings.pointObjectStops;
  s["hotMatterStops"]    = settings.hotMatterStops;
  s["hotMatterRange"]    = settings.hotMatterRange;
  s["farGalaxyStops"]    = settings.farGalaxyStops;
  s["realStarStops"]     = settings.realStarStops;
  s["nearGalaxyStops"]   = settings.nearGalaxyStops;
  s["collisionParticles"] = settings.collisionParticles;
  s["lightHold"]         = settings.lightHold;
  s["glareLimit"]        = settings.glareLimit;
  s["ppGrain"] = settings.ppGrain;
  s["ppClip"] = settings.ppClip;
  s["ppColour"] = settings.ppColour;
  s["ppContrast"] = settings.ppContrast;
  s["ppShadow"] = settings.ppShadow;
  s["ppPointSoft"] = settings.ppPointSoft;
  s["ppFloor"] = settings.ppFloor;
  s["ppSkyGlow"] = settings.ppSkyGlow;
  s["ppVignette"] = settings.ppVignette;
  s["ppAberration"] = settings.ppAberration;
  s["ppSpikeVary"] = settings.ppSpikeVary;
  s["ppEdgeSoft"] = settings.ppEdgeSoft;
  s["ppDeepSky"] = settings.ppDeepSky;
  s["ppSpikeTexture"] = settings.ppSpikeTexture;
  s["starStreak"]        = settings.starStreak;
  s["reflGlareLimit"]    = settings.reflGlareLimit;
  s["nearStarStops"]     = settings.nearStarStops;
  if (settings.starDepth != 0.0f) s["starDepth"] = settings.starDepth;
  s["autoExposure"]      = settings.autoExposure;
  s["aeLimit"]           = settings.aeLimit;
  s["aeMaxDarkenStops"]  = settings.aeMaxDarkenStops;
  s["aeHiLimit"]         = settings.aeHiLimit;
  s["aeHiSize"]          = settings.aeHiSize;
  s["aeHiPower"]         = settings.aeHiPower;
  s["aeSpeedStops"]      = settings.aeSpeedStops;
  s["dustContrast"]      = settings.dustContrast;
  s["dustCoverage"]      = settings.dustCoverage;
  s["dustClumpScale"]    = settings.dustClumpScale;
  s["starSize"]          = settings.starSize;
  s["starBudget"]        = settings.starBudget;
  s["dustGlow"]          = settings.dustGlow;
  s["dustPhaseG"]        = settings.dustPhaseG;
  s["dustSkinDepth"]     = settings.dustSkinDepth;
  s["dustSkinContrast"]  = settings.dustSkinContrast;
  s["cineSSAA"]          = settings.cineSSAA;
  s["softMotionMin"]     = settings.softMotionMin;
  s["softManual"] = settings.softManual;
  s["softAlways"] = settings.softAlways;
  s["softFade"] = settings.softFade;
  s["softDustFresh"] = settings.softDustFresh;
  s["softDustSize"] = settings.softDustSize;
  s["softGlowSize"] = settings.softGlowSize;
  s["softGlowTurns"] = settings.softGlowTurns;
  s["softPuffMin"] = settings.softPuffMin;
  s["softEdgeMin"] = settings.softEdgeMin;
  s["dustDetail"]        = settings.dustDetail;

  // Simulation
  s["simSpeed"]      = settings.simSpeed;
  s["playbackSpeed"] = settings.playbackSpeed;
  s["haloMergeStrength"] = settings.haloMergeStrength;
  s["exaggeratedSizes"] = settings.exaggeratedSizes;
  s["sizeExagFactor"]   = settings.sizeExagFactor;
  s["ramBudgetGB"] = settings.ramBudgetGB;

  // Recording
  s["recordResPreset"] = settings.recordResPreset;
  s["recordWidth"]     = settings.recordWidth;
  s["recordHeight"]    = settings.recordHeight;
  s["recordFps"]       = settings.recordFps;
  s["recordPath"]      = settings.recordPath;

  // Timeline markers
  s["recStartFrame"] = settings.recStartFrame;
  s["recStopFrame"]  = settings.recStopFrame;

  json kpArr = json::array();
  for (const auto& kp : settings.keypoints)
    kpArr.push_back({{"frame", kp.frame}, {"label", kp.label}});
  s["keypoints"] = kpArr;

  s["cameraKeyframes"] = keyframesToJson(settings.cameraKeyframes);

  // Spawned camera objects (with their own keyframe lanes)
  json camArr = json::array();
  for (const auto& cam : settings.sceneCameras) {
    camArr.push_back({
      {"name",     cam.name},
      {"position", json::array({cam.position.x, cam.position.y, cam.position.z})},
      {"rotation", json::array({cam.rotationDeg.x, cam.rotationDeg.y, cam.rotationDeg.z})},
      {"fov",      cam.fov},
      {"keyframes", keyframesToJson(cam.keyframes)}
    });
  }
  s["sceneCameras"] = camArr;
  return s;
}

PhysicsObjectData ObjectFromJson(const json& o)
{
  PhysicsObjectData pod;
  pod.name        = o.value("name",        "Object");
  pod.description = o.value("description", std::string{});
  pod.mass        = o.value("mass",         1.0);
  pod.position    = jsonToDVec3(o["position"]);
  if (o.contains("localOffset")) pod.localOffset = jsonToDVec3(o["localOffset"]);
  pod.velocity    = jsonToDVec3(o["velocity"]);
  pod.shaderType  = o.value("shaderType",   0);
  pod.temperature = o.value("temperature",  0.0f);
  pod.rotation    = o.contains("rotation") ? jsonToVec3(o["rotation"]) : vec3{0,0,0};
  pod.rotationPeriodH = o.value("rotationPeriodH", 0.0f);
  pod.spinRad = o.value("spin", 0.0);
  pod.cloudPhase = o.value("cloudPhase", 0.0);
  pod.schwarzschildRadius = o.value("schwarzschildRadius",
                                     (float)(units::kRsAUPerMsun * pod.mass));
  // Absent = off, so a project that predates the star surface is unchanged.
  pod.starContrast = o.value("starContrast", 1.0f);
  pod.starScale    = o.value("starScale",    55.0f);
  pod.starEvolve   = o.value("starEvolve",   0.05f);
  pod.starSpots    = o.value("starSpots",    0.35f);
  pod.starWarp     = o.value("starWarp",     1.0f);
  pod.color       = o.contains("color") ? jsonToVec3(o["color"]) : vec3{0.55f, 0.25f, 0.15f};
  pod.texturePath  = o.value("texturePath", std::string{});
  pod.visualRadius = o.value("visualRadius", 0.0f);
  pod.atmosphereEnabled   = o.value("atmosphereEnabled",   false);
  pod.atmosphereHeight    = o.value("atmosphereHeight",    0.06f);
  pod.atmosphereFalloff   = o.value("atmosphereFalloff",   4.0f);
  pod.atmosphereIntensity = o.value("atmosphereIntensity", 1.0f);
  pod.atmosphereColor     = o.contains("atmosphereColor")
                            ? jsonToVec3(o["atmosphereColor"])
                            : vec3{0.175f, 0.41f, 1.0f};
  pod.cloudsEnabled       = o.value("cloudsEnabled",       false);
  pod.cloudCoverage       = o.value("cloudCoverage",       0.45f);
  pod.cloudScale          = o.value("cloudScale",          6.0f);
  pod.cloudBanded         = o.value("cloudBanded",         0.0f);
  pod.cloudTurbulence     = o.value("cloudTurbulence",     0.5f);
  pod.cloudSoftness       = o.value("cloudSoftness",       0.18f);
  pod.cloudAltitude       = o.value("cloudAltitude",       0.02f);
  pod.cloudWhiteness      = o.value("cloudWhiteness",      1.0f);
  pod.cloudDrift          = o.value("cloudDrift",          0.0f);
  if (o.contains("nebula") && o["nebula"].is_object()) {
    const json& nb = o["nebula"];
    pod.nebulaSeed       = nb.value("seed", 7u);
    pod.nebulaPalette    = nb.value("palette", 1);
    pod.nebulaEmission   = nb.value("emission", 1.0f);
    pod.nebulaExcitation = nb.value("excitation", 0.25f);
    pod.nebulaDust       = nb.value("dust", 0.6f);
    pod.nebulaDetail     = nb.value("detail", 1.0f);
    pod.nebulaDensity    = nb.value("density", 1.0f);
    pod.nebulaLights     = nb.value("lights", 3);
    pod.nebulaSteps      = nb.value("steps", 40);
  if (nb.contains("extent") && nb["extent"].is_array() && nb["extent"].size() >= 3)
    for (int k = 0; k < 3; k++) pod.nebulaExtent[k] = nb["extent"][k].get<float>();
  pod.nebulaVolumeRes  = nb.value("volumeRes", 96);
  pod.nebulaSourceCloud= nb.value("sourceCloud", -1);
  }
  if (o.contains("rings") && o["rings"].is_array()) {
    const PlanetRing def{};   // one source of ring defaults (physicsObject.h)
    for (const auto& r : o["rings"]) {
      PlanetRing rg;
      rg.enabled           = r.value("enabled",           def.enabled);
      rg.name              = r.value("name",              std::string{});
      rg.innerRadius       = r.value("innerRadius",       def.innerRadius);
      rg.outerRadius       = r.value("outerRadius",       def.outerRadius);
      rg.orientation       = r.contains("orientation") ? jsonToVec3(r["orientation"]) : def.orientation;
      rg.tilt              = r.value("tilt",              def.tilt);
      rg.warp              = r.value("warp",              def.warp);
      rg.thickness         = r.value("thickness",         def.thickness);
      rg.verticalFalloff   = r.value("verticalFalloff",   def.verticalFalloff);
      rg.edgeSoftness      = r.value("edgeSoftness",      def.edgeSoftness);
      rg.opacity           = r.value("opacity",           def.opacity);
      rg.banding           = r.value("banding",           def.banding);
      rg.gapCount          = r.value("gapCount",          def.gapCount);
      rg.gapWidth          = r.value("gapWidth",          def.gapWidth);
      rg.gapDepth          = r.value("gapDepth",          def.gapDepth);
      rg.zoneContrast      = r.value("zoneContrast",      def.zoneContrast);
      rg.detail            = r.value("detail",            def.detail);
      rg.seed              = r.value("seed",              def.seed);
      rg.color             = r.contains("color") ? jsonToVec3(r["color"]) : def.color;
      // A file written before the ring gained a second colour only has one.
      // Defaulting the outer edge to it keeps that ring looking the same.
      rg.colorOuter        = r.contains("colorOuter") ? jsonToVec3(r["colorOuter"]) : rg.color;
      rg.eccentricity      = r.value("eccentricity",      def.eccentricity);
      rg.eccentricityAngle = r.value("eccentricityAngle", def.eccentricityAngle);
      rg.centerOffset      = r.contains("centerOffset") ? jsonToVec3(r["centerOffset"]) : def.centerOffset;
      pod.rings.push_back(rg);
      if ((int)pod.rings.size() >= kMaxPlanetRings) break;
    }
  }
  pod.simulatePhysics     = o.value("simulatePhysics", true);
  pod.simulateCollision   = o.value("simulateCollision", true);
  pod.innerHeat           = o.value("innerHeat", -1.0f);
  pod.airDensity          = o.value("airDensity", -1.0f);
  if (o.contains("keyframes")) pod.keyframes = jsonToKeyframes(o["keyframes"]);
  pod.meshPath            = o.value("meshPath", std::string{});
  pod.normalMapPath       = o.value("normalMapPath", std::string{});
  pod.nightMapPath        = o.value("nightMapPath", std::string{});
  pod.normalMapStrength   = o.value("normalMapStrength", 1.0f);
  pod.nightMapStrength    = o.value("nightMapStrength", 1.6f);
  if (o.contains("surface") && o["surface"].is_object()) pod.surface = jsonToSurface(o["surface"]);
  return pod;
}

void SettingsFromJson(const json& s, SceneSettings& st)
{

  // Camera
  st.camX        = s.value("camX",        0.0);
  st.camY        = s.value("camY",        0.0);
  st.camZ        = s.value("camZ",        0.0);
  st.camRotation = s.value("camRotation", 0.0f);
  st.camPitch    = s.value("camPitch",    0.0f);
  st.camRoll     = s.value("camRoll",     0.0f);
  st.camZoom     = s.value("camZoom",    45.0f);

  // Render mode
  st.raytracerMethod  = s.value("raytracerMethod",  0);
  if (s.contains("editorViewport")) st.editorViewport = s.value("editorViewport", false) ? 1 : 0;
  // Legacy key names are still read: raytracerIsMain/raytracerEnabled were
  // this pair before they were named after what they do.
  st.cinematicFullscreen  = s.value("cinematicFullscreen",
                                    s.value("raytracerIsMain", false));
  st.cinematicViewEnabled = s.value("cinematicViewEnabled",
                                    s.value("raytracerEnabled", false));
  st.cinematicRaster      = s.value("cinematicRaster", SceneSettings{}.cinematicRaster);

  // Doppler
  st.dopplerMode         = s.value("dopplerMode",         false);
  st.dopplerVelScale     = s.value("dopplerVelScale",     1.581e-5f);
  st.dopplerBrightnessStr= s.value("dopplerBrightnessStr",2.0f);
  st.dopplerColorStr     = s.value("dopplerColorStr",     1.0f);

  // Spheremap
  st.backgroundColor   = s.contains("backgroundColor")
                         ? jsonToVec3(s["backgroundColor"])
                         : SceneSettings{}.backgroundColor;
  st.backgroundLevel   = s.value("backgroundLevel",   SceneSettings{}.backgroundLevel);
  st.spheremapEnabled  = s.value("spheremapEnabled",  false);
  st.spheremapExposure = s.value("spheremapExposure", 5.0f);
  st.spheremapPath     = s.value("spheremapPath",     std::string{"assets/default_spheremap.hdr"});

  // Quality
  st.nebulaDetail    = s.value("nebulaDetail",    0.0f);
  st.rtMaxBounces    = s.value("rtMaxBounces",    1);
  st.rtMaxSteps      = s.value("rtMaxSteps",      256);
  st.rtLiveResPreset = s.value("rtLiveResPreset", 1);
  st.rtLiveWidth     = s.value("rtLiveWidth",     142);
  st.rtLiveHeight    = s.value("rtLiveHeight",    80);
  st.rasterLiveResPreset = s.value("rasterLiveResPreset", SceneSettings{}.rasterLiveResPreset);
  st.rasterLiveWidth     = s.value("rasterLiveWidth",     SceneSettings{}.rasterLiveWidth);
  st.rasterLiveHeight    = s.value("rasterLiveHeight",    SceneSettings{}.rasterLiveHeight);
  st.rtExposure         = s.value("rtExposure",         SceneSettings{}.rtExposure);
  st.bloomStrength      = s.value("bloomStrength",      SceneSettings{}.bloomStrength);
  st.bloomThreshold     = s.value("bloomThreshold",     SceneSettings{}.bloomThreshold);
  st.edgeLightStrength  = s.value("edgeLightStrength",  SceneSettings{}.edgeLightStrength);
  st.edgeBody   = s.value("edgeBody",   SceneSettings{}.edgeBody);
  st.edgeReach  = s.value("edgeReach",  SceneSettings{}.edgeReach);
  st.edgeShadow = s.value("edgeShadow", SceneSettings{}.edgeShadow);
  st.spikeStrength      = s.value("spikeStrength",      SceneSettings{}.spikeStrength);
  st.spikeCount         = s.value("spikeCount",         SceneSettings{}.spikeCount);
  st.spikeAngle         = s.value("spikeAngle",         SceneSettings{}.spikeAngle);
  st.spikeLength        = s.value("spikeLength",        SceneSettings{}.spikeLength);
  st.spikeDecay         = s.value("spikeDecay",         SceneSettings{}.spikeDecay);
  st.spikeSecondary     = s.value("spikeSecondary",     SceneSettings{}.spikeSecondary);
  st.spikeChroma        = s.value("spikeChroma",        SceneSettings{}.spikeChroma);
  st.unresolvedStrength = s.value("unresolvedStrength", SceneSettings{}.unresolvedStrength);
  st.lensingEnabled     = s.value("lensingEnabled",     SceneSettings{}.lensingEnabled);
  st.lensMaxStretch     = s.value("lensMaxStretch",     SceneSettings{}.lensMaxStretch);
  st.lensMaxSprite      = s.value("lensMaxSprite",      SceneSettings{}.lensMaxSprite);
  st.lensHazeArc        = s.value("lensHazeArc",        SceneSettings{}.lensHazeArc);
  st.spriteRefHeight    = s.value("spriteRefHeight",    SceneSettings{}.spriteRefHeight);
  st.unresolvedSize     = s.value("unresolvedSize",     SceneSettings{}.unresolvedSize);
  st.resolvedCut        = s.value("resolvedCut",        SceneSettings{}.resolvedCut);
  st.gasStrength        = s.value("gasStrength",        0.5f);
  st.impostorStrength   = s.value("impostorStrength",   SceneSettings{}.impostorStrength);
  st.farFalloff         = s.value("farFalloff",         SceneSettings{}.farFalloff);
  st.rtCloudPointCap    = s.value("rtCloudPointCap",    2000);
  st.dustStrength       = s.value("dustStrength",       1.0f);
  st.dustReddening      = s.value("dustReddening",      SceneSettings{}.dustReddening);
  st.dustWeave          = s.value("dustWeave",          SceneSettings{}.dustWeave);
  st.armLight           = s.value("armLight",           SceneSettings{}.armLight);
  st.laneThin           = s.value("laneThin",           SceneSettings{}.laneThin);
  st.laneJoin           = s.value("laneJoin",           SceneSettings{}.laneJoin);
  st.glowJoin           = s.value("glowJoin",           SceneSettings{}.glowJoin);
  st.dustFlat           = s.value("dustFlat",           SceneSettings{}.dustFlat);
  st.dustTear           = s.value("dustTear",           SceneSettings{}.dustTear);
  st.pointSharp         = s.value("pointSharp",         SceneSettings{}.pointSharp);
  st.grain              = s.value("grain",              SceneSettings{}.grain);
  st.coreGlow           = s.value("coreGlow",           SceneSettings{}.coreGlow);
  st.knots              = s.value("knots",              SceneSettings{}.knots);
  st.armBias            = s.value("armBias",            SceneSettings{}.armBias);
  st.starsFront         = s.value("starsFront",         SceneSettings{}.starsFront);
  st.dustDarkest        = s.value("dustDarkest",        SceneSettings{}.dustDarkest);
  st.dustSettle         = s.value("dustSettle",         SceneSettings{}.dustSettle);
  st.popColour          = s.value("popColour",          SceneSettings{}.popColour);
  st.starLumSpread      = s.value("starLumSpread",      SceneSettings{}.starLumSpread);
  st.spikeThreshold     = s.value("spikeThreshold",     SceneSettings{}.spikeThreshold);
  st.starFieldStops     = s.value("starFieldStops",     SceneSettings{}.starFieldStops);
  st.pointObjectStops   = s.value("pointObjectStops",   SceneSettings{}.pointObjectStops);
  st.hotMatterStops     = s.value("hotMatterStops",     SceneSettings{}.hotMatterStops);
  st.hotMatterRange     = s.value("hotMatterRange",     SceneSettings{}.hotMatterRange);
  st.farGalaxyStops     = s.value("farGalaxyStops",     SceneSettings{}.farGalaxyStops);
  st.realStarStops      = s.value("realStarStops",      SceneSettings{}.realStarStops);
  st.nearGalaxyStops    = s.value("nearGalaxyStops",    SceneSettings{}.nearGalaxyStops);
  st.collisionParticles = std::clamp(s.value("collisionParticles", SceneSettings{}.collisionParticles), 500, 200000);
  st.lightHold          = s.value("lightHold",          SceneSettings{}.lightHold);
  st.glareLimit         = s.value("glareLimit",         SceneSettings{}.glareLimit);
  st.ppGrain            = s.value("ppGrain",            SceneSettings{}.ppGrain);
  st.ppClip             = s.value("ppClip",             SceneSettings{}.ppClip);
  st.ppColour           = s.value("ppColour",           SceneSettings{}.ppColour);
  st.ppContrast         = s.value("ppContrast",         SceneSettings{}.ppContrast);
  st.ppShadow           = s.value("ppShadow",           SceneSettings{}.ppShadow);
  st.ppPointSoft        = s.value("ppPointSoft",        SceneSettings{}.ppPointSoft);
  st.ppFloor            = s.value("ppFloor",            SceneSettings{}.ppFloor);
  st.ppSkyGlow          = s.value("ppSkyGlow",          SceneSettings{}.ppSkyGlow);
  st.ppVignette         = s.value("ppVignette",         SceneSettings{}.ppVignette);
  st.ppAberration       = s.value("ppAberration",       SceneSettings{}.ppAberration);
  st.ppSpikeVary        = s.value("ppSpikeVary",        SceneSettings{}.ppSpikeVary);
  st.ppEdgeSoft         = s.value("ppEdgeSoft",         SceneSettings{}.ppEdgeSoft);
  st.ppDeepSky          = s.value("ppDeepSky",          SceneSettings{}.ppDeepSky);
  st.ppSpikeTexture     = s.value("ppSpikeTexture",     SceneSettings{}.ppSpikeTexture);
  st.starStreak         = s.value("starStreak",         SceneSettings{}.starStreak);
  st.reflGlareLimit     = s.value("reflGlareLimit",     SceneSettings{}.reflGlareLimit);
  st.nearStarStops      = s.value("nearStarStops",      SceneSettings{}.nearStarStops);
  st.starDepth          = s.value("starDepth",          SceneSettings{}.starDepth);
  st.autoExposure       = s.value("autoExposure",       SceneSettings{}.autoExposure);
  st.aeLimit            = s.value("aeLimit",            SceneSettings{}.aeLimit);
  st.aeMaxDarkenStops   = s.value("aeMaxDarkenStops",   SceneSettings{}.aeMaxDarkenStops);
  st.aeHiLimit          = s.value("aeHiLimit",          SceneSettings{}.aeHiLimit);
  st.aeHiSize           = s.value("aeHiSize",           SceneSettings{}.aeHiSize);
  st.aeHiPower          = s.value("aeHiPower",          SceneSettings{}.aeHiPower);
  st.aeSpeedStops       = s.value("aeSpeedStops",       SceneSettings{}.aeSpeedStops);
  st.dustContrast       = s.value("dustContrast",       1.0f);
  st.dustCoverage       = s.value("dustCoverage",       0.30f);
  st.dustClumpScale     = s.value("dustClumpScale",     0.13f);
  st.starSize           = s.value("starSize",           1.0f);
  st.starBudget         = s.value("starBudget",         80000);
  st.dustGlow           = s.value("dustGlow",           1.4f);
  st.dustPhaseG         = s.value("dustPhaseG",         0.05f);
  st.dustSkinDepth      = s.value("dustSkinDepth",      8.0f);
  st.dustSkinContrast   = s.value("dustSkinContrast",   SceneSettings{}.dustSkinContrast);
  st.cineSSAA           = s.value("cineSSAA",           SceneSettings{}.cineSSAA);
  st.softMotionMin      = s.value("softMotionMin",      SceneSettings{}.softMotionMin);
  st.softManual = s.value("softManual", SceneSettings{}.softManual);
  st.softAlways = s.value("softAlways", SceneSettings{}.softAlways);
  st.softFade = s.value("softFade", SceneSettings{}.softFade);
  st.softDustFresh = s.value("softDustFresh", SceneSettings{}.softDustFresh);
  st.softDustSize = s.value("softDustSize", SceneSettings{}.softDustSize);
  st.softGlowSize = s.value("softGlowSize", SceneSettings{}.softGlowSize);
  st.softGlowTurns = s.value("softGlowTurns", SceneSettings{}.softGlowTurns);
  st.softPuffMin = s.value("softPuffMin", SceneSettings{}.softPuffMin);
  st.softEdgeMin = s.value("softEdgeMin", SceneSettings{}.softEdgeMin);
  st.dustDetail         = s.value("dustDetail",         SceneSettings{}.dustDetail);

  // Simulation
  st.simSpeed      = s.value("simSpeed",      1.0f);
  st.playbackSpeed = s.value("playbackSpeed", SceneSettings{}.playbackSpeed);
  st.haloMergeStrength = s.value("haloMergeStrength", SceneSettings{}.haloMergeStrength);
  st.exaggeratedSizes = s.value("exaggeratedSizes", false);
  st.sizeExagFactor   = s.value("sizeExagFactor",   750.0f);
  st.ramBudgetGB = s.value("ramBudgetGB", 1.0f);

  // Recording
  st.recordResPreset = s.value("recordResPreset", 6);
  st.recordWidth     = s.value("recordWidth",  1920);
  st.recordHeight    = s.value("recordHeight", 1080);
  st.recordFps       = s.value("recordFps",    30);
  st.recordPath      = s.value("recordPath",   std::string{"output.mp4"});

  // Timeline markers
  st.recStartFrame = s.value("recStartFrame", -1);
  st.recStopFrame  = s.value("recStopFrame",  -1);

  if (s.contains("keypoints") && s["keypoints"].is_array()) {
    for (const auto& kp : s["keypoints"]) {
      Keypoint k;
      k.frame = kp.value("frame", 0u);
      k.label = kp.value("label", std::string{"Key"});
      st.keypoints.push_back(k);
    }
  }

  if (s.contains("cameraKeyframes"))
    st.cameraKeyframes = jsonToKeyframes(s["cameraKeyframes"], 45.0f);

  // Spawned camera objects
  if (s.contains("sceneCameras") && s["sceneCameras"].is_array()) {
    for (const auto& c : s["sceneCameras"]) {
      SceneCamera cam;
      cam.name = c.value("name", std::string{"Camera"});
      if (c.contains("position") && c["position"].is_array() && c["position"].size() >= 3) {
        cam.position = dvec3(c["position"][0].get<double>(),
                             c["position"][1].get<double>(),
                             c["position"][2].get<double>());
      }
      if (c.contains("rotation") && c["rotation"].is_array() && c["rotation"].size() >= 3) {
        cam.rotationDeg = vec3{ c["rotation"][0].get<float>(),
                                c["rotation"][1].get<float>(),
                                c["rotation"][2].get<float>() };
      }
      cam.fov = c.value("fov", 45.0f);
      if (c.contains("keyframes"))
        cam.keyframes = jsonToKeyframes(c["keyframes"], 45.0f);
      st.sceneCameras.push_back(cam);
    }
  }
}

// ─── Save ────────────────────────────────────────────────────────────────────
bool ProjectSerializer::Save(const std::string& path,
                             const std::vector<PhysicsObject>& physicsObjects,
                             const GridData& grid,
                             const std::vector<CloudData>& clouds,
                             const SceneSettings& settings,
                             const std::string& projectName,
                             const std::string& imagePath,
                             const std::vector<UniverseRecord>& universes)
{
  json root;
  root["unitsVersion"] = 2;  // v2: AU / solar masses / years, G = 4pi^2
  root["projectName"]  = projectName;
  root["imagePath"]    = imagePath;

  // ── Physics objects ──
  json objsArr = json::array();
  for (const auto& obj : physicsObjects) {
    // Universe-generated content is a pure function of the universe's seed, so
    // it is regenerated on load and never written. That is what keeps a
    // universe shareable as a few bytes however much is inside it, and it is
    // the same rule the generated galaxies already follow.
    if (obj.isUniverseSlot()) continue;
    objsArr.push_back(ObjectToJson(obj));
  }
  root["physicsObjects"] = objsArr;

  // ── Grid ──
  root["grid"] = {
    {"visible",  grid.visible},
    {"cellSize", grid.cellSize},
    {"radius",   grid.radius},
    {"showX",   grid.showX},
    {"showY",   grid.showY},
    {"showZ",   grid.showZ},
    {"adaptive", grid.adaptive}
  };

  // ── Clouds ──
  json cloudsArr = json::array();
  for (const auto& cloud : clouds) {
    cloudsArr.push_back({
      {"enabled",           cloud.enabled},
      {"position",          dvec3ToJson(cloud.position)},
      {"rotation",          vec3ToJson(cloud.rotation)},
      {"count",             cloud.count},
      {"sizeX",             cloud.sizeX},
      {"sizeY",             cloud.sizeY},
      {"sizeZ",             cloud.sizeZ},
      {"formationFile",     cloud.formationFile},
      {"computeMethod",     cloud.computeMethod},
      {"theta",             cloud.theta},
      {"useDarkMatterHalo", cloud.useDarkMatterHalo},
      {"temperature",       cloud.temperature},
      {"renderMode",        cloud.renderMode},
      {"nebulaScatterScale",cloud.nebulaScatterScale},
      {"particleSizeSpread",cloud.particleSizeSpread},
      {"scale",             cloud.scale},
      {"haloVFlat",         cloud.haloVFlat},
      {"haloRCore",         cloud.haloRCore},
      {"simulatePhysics",   cloud.simulatePhysics},
      {"keyframes",         keyframesToJson(cloud.keyframes)},
      {"name",              cloud.name},
      {"description",       cloud.description},
      {"universeMember",    cloud.universeMember},
      {"dataFile",          cloud.dataFile}
    });
    if (cloud.look.any()) cloudsArr.back()["look"] = cloudLookToJson(cloud.look);
    if (cloud.softRef > 0)    cloudsArr.back()["softRef"]    = cloud.softRef;
    if (cloud.lightCount > 0) cloudsArr.back()["lightCount"] = cloud.lightCount;
  }
  root["clouds"] = cloudsArr;

  // ── Universes: recipe + sparse overrides (docs/universe.md) ──
  if (!universes.empty()) {
    json uniArr = json::array();
    for (const auto& u : universes) {
      json beArr = json::array();
      for (const auto& be : u.bodyEdits) {
        json b = {{"galaxy", be.galaxy}, {"key", be.key},
                  {"origin", dvec3ToJson(be.origin)},
                  {"offset", dvec3ToJson(be.offset)}};
        if (!be.moved) b["moved"] = false;
        if (be.deleted) b["deleted"] = true;
        if (be.size > 0.0f) b["size"] = be.size;
        if (be.renamed) {
          b["name"] = be.name; b["description"] = be.description;
          b["kind"] = be.kind; b["radius"] = be.radius;
          b["seenOrigin"] = dvec3ToJson(be.seenOrigin); b["seenOffset"] = dvec3ToJson(be.seenOffset);
        }
        beArr.push_back(b);
      }
      json ovArr = json::array();
      for (const auto& ov : u.overrides) {
        json o = {
          {"index",           ov.index},
          {"deleted",         ov.deleted},
          {"position",        dvec3ToJson(ov.position)},
          {"rotation",        vec3ToJson(ov.rotation)},
          {"name",            ov.name},
          {"member",          ov.member},
          {"temperature",        ov.temperature},
          {"renderMode",         ov.renderMode},
          {"nebulaScatterScale", ov.nebulaScatterScale},
          {"particleSizeSpread", ov.particleSizeSpread},
          {"computeMethod",      ov.computeMethod},
          {"theta",              ov.theta},
          {"fullStars",          ov.fullStars},
          {"simulatePhysics", ov.simulatePhysics},
          {"dataFile",        ov.dataFile},
          {"formationFile",   ov.formationFile},
          {"count",           ov.count},
          {"sizeX",           ov.sizeX},
          {"sizeY",           ov.sizeY},
          {"sizeZ",           ov.sizeZ},
          {"scale",           ov.scale}
        };
        if (!ov.keyframes.empty()) o["keyframes"] = keyframesToJson(ov.keyframes);
        if (ov.look.any())         o["look"]      = cloudLookToJson(ov.look);
        ovArr.push_back(o);
      }
      uniArr.push_back({
        {"seed",           u.seed},
        {"radiusGly",      u.radiusGly},
        {"galaxyCount",    u.galaxyCount},
        {"starsPerGalaxy", u.starsPerGalaxy},
        {"clustering",     u.clustering},
        {"popSpiral",      u.popSpiral},
        {"popElliptical",  u.popElliptical},
        {"popIrregular",   u.popIrregular},
        {"centralBlackHoles", u.centralBlackHoles},
        {"nebulaePerGalaxy",  u.nebulaePerGalaxy},
        {"planetsPerSystem",  u.planetsPerSystem},
        {"variety",           u.variety},
        {"clustersPerGalaxy", u.clustersPerGalaxy},
        {"nebulaVolumeRes",   u.nebulaVolumeRes},
        {"liveObjectBudget",  u.liveObjectBudget},
        {"overrides",      ovArr},
        {"bodyEdits",      beArr}
      });
      if (!u.catalog.empty()) uniArr.back()["catalog"] = u.catalog;
    }
    root["universes"] = uniArr;
  }

  // ── Scene settings ──
  {
    root["settings"] = SettingsToJson(settings);
  }

  std::ofstream f(path);
  if (!f.is_open()) {
    std::cerr << "[ProjectSerializer] Cannot open for write: " << path << "\n";
    return false;
  }
  f << root.dump(2);
  std::cout << "[ProjectSerializer] Saved to " << path << "\n";
  return true;
}

// ─── Load ────────────────────────────────────────────────────────────────────
ProjectData ProjectSerializer::Load(const std::string& path)
{
  ProjectData data;
  std::ifstream f(path);
  if (!f.is_open()) {
    std::cerr << "[ProjectSerializer] Cannot open: " << path << "\n";
    return data;
  }

  json root;
  try { f >> root; }
  catch (const json::exception& e) {
    std::cerr << "[ProjectSerializer] JSON parse error: " << e.what() << "\n";
    return data;
  }

  data.projectName = root.value("projectName", std::string{});
  data.imagePath   = root.value("imagePath",   std::string{});

  if (root.value("unitsVersion", 0) < 2) {
    data.legacyUnits = true;
    std::cerr << "[ProjectSerializer] WARNING: '" << path << "' predates the "
                 "real-unit system (AU / solar masses / years). Its masses, "
                 "distances and velocities will behave incorrectly.\n";
  }

  // ── Physics objects ──
  if (root.contains("physicsObjects")) {
    for (const auto& o : root["physicsObjects"]) {
      data.objects.push_back(ObjectFromJson(o));
    }
  }

  // ── Grid ──
  if (root.contains("grid")) {
    const auto& g  = root["grid"];
    data.grid.visible  = g.value("visible",  true);
    data.grid.cellSize = g.value("cellSize", 1.0f);
    data.grid.radius   = g.value("radius",   10);
    data.grid.showX   = g.value("showX",   true);
    data.grid.showY   = g.value("showY",   true);
    data.grid.showZ   = g.value("showZ",   true);
    data.grid.adaptive = g.value("adaptive", true);
  }

  // ── Clouds ──
  auto parseCloudJson = [](const json& c) -> CloudData {
    CloudData cd;
    cd.enabled       = c.value("enabled",      false);
    if (c.contains("position")) cd.position = jsonToDVec3(c["position"]);
    if (c.contains("rotation")) cd.rotation = jsonToVec3(c["rotation"]);
    cd.count         = c.value("count",        40000);
    cd.sizeX         = c.value("sizeX",         5.f);
    cd.sizeY         = c.value("sizeY",         5.f);
    cd.sizeZ         = c.value("sizeZ",         5.f);
    cd.formationFile = c.value("formationFile", std::string{});
    cd.computeMethod = c.value("computeMethod", 1);
    cd.theta         = c.value("theta",         CloudData{}.theta);
    cd.useDarkMatterHalo = c.value("useDarkMatterHalo", CloudData{}.useDarkMatterHalo);
    cd.temperature        = c.value("temperature",        4500.f);
    cd.renderMode         = c.value("renderMode",         0);
    cd.nebulaScatterScale = c.value("nebulaScatterScale", 0.4f);
    cd.particleSizeSpread = c.value("particleSizeSpread", 0.0f);
    cd.look               = jsonToCloudLook(c);
    cd.scale              = c.value("scale",              1.0f);
    cd.haloSet            = c.contains("haloVFlat");
    cd.haloVFlat          = c.value("haloVFlat",          0.0f);
    cd.haloRCore          = c.value("haloRCore",          0.0f);
    cd.softRef            = c.value("softRef",            0);
    cd.lightCount         = c.value("lightCount",         0);
    cd.simulatePhysics    = c.value("simulatePhysics",    true);
    if (c.contains("keyframes")) cd.keyframes = jsonToKeyframes(c["keyframes"]);
    cd.name           = c.value("name",           std::string{});
    cd.description    = c.value("description",    std::string{});
    cd.universeMember = c.value("universeMember", false);
    cd.dataFile       = c.value("dataFile",       std::string{});
    return cd;
  };

  if (root.contains("clouds") && root["clouds"].is_array()) {
    for (const auto& c : root["clouds"])
      data.clouds.push_back(parseCloudJson(c));
  } else if (root.contains("cloud")) {
    // Backward compat: old single-cloud format
    CloudData cd = parseCloudJson(root["cloud"]);
    if (cd.enabled) data.clouds.push_back(cd);
  }

  // ── Universes ──
  if (root.contains("universes") && root["universes"].is_array()) {
    for (const auto& u : root["universes"]) {
      UniverseRecord rec;
      rec.catalog        = u.value("catalog",        std::string{});
      rec.seed           = u.value("seed",           82947291u);
      rec.radiusGly      = u.value("radiusGly",      46.0f);
      rec.galaxyCount    = u.value("galaxyCount",    200);
      rec.starsPerGalaxy = u.value("starsPerGalaxy", 50000);
      rec.clustering     = u.value("clustering",     1.0f);
      rec.popSpiral      = u.value("popSpiral",      0.58f);
      rec.popElliptical  = u.value("popElliptical",  0.27f);
      rec.popIrregular   = u.value("popIrregular",   0.15f);
      // A universe SAVED BEFORE contents existed has none. Its keys are absent,
      // and absent must mean OFF here — not the struct default — or every
      // existing project silently grows black holes and nebulae it never had.
      // Same split as keyframe smoothing: the loader's fallback and the
      // struct's default are deliberately DIFFERENT numbers, because one
      // answers "what did this file mean" and the other "what should a new one
      // be". Do not unify them.
      rec.centralBlackHoles = u.value("centralBlackHoles", false);
      rec.nebulaePerGalaxy  = u.value("nebulaePerGalaxy",  0);
      // Absent means OFF, as for the other content keys: a universe saved
      // before systems existed must not grow them. -1 = no systems at all,
      // which is NOT the struct default (that answers "what should a NEW
      // universe be"). Do not unify the two.
      rec.planetsPerSystem  = u.value("planetsPerSystem",  -1);
      rec.variety           = u.value("variety",           0.0f);   // absent = the plain systems it was saved with
      rec.clustersPerGalaxy = u.value("clustersPerGalaxy", 0);      // absent = none
      rec.nebulaVolumeRes   = u.value("nebulaVolumeRes",   UniverseRecord{}.nebulaVolumeRes);
      rec.liveObjectBudget  = u.value("liveObjectBudget",  UniverseRecord{}.liveObjectBudget);
      if (u.contains("bodyEdits") && u["bodyEdits"].is_array()) {
        for (const auto& b : u["bodyEdits"]) {
          UniverseBodyEdit be;
          be.galaxy = b.value("galaxy", -1);
          be.key    = b.value("key",    -1);
          if (b.contains("origin")) be.origin = jsonToDVec3(b["origin"]);
          if (b.contains("offset")) be.offset = jsonToDVec3(b["offset"]);
          be.moved = b.value("moved", true);
          be.deleted = b.value("deleted", false);
          be.size = b.value("size", 0.0f);
          if (b.contains("name")) {
            be.renamed = true;
            be.name = b.value("name", std::string()); be.description = b.value("description", std::string());
            be.kind = b.value("kind", 0); be.radius = b.value("radius", 0.0f);
            if (b.contains("seenOrigin")) be.seenOrigin = jsonToDVec3(b["seenOrigin"]);
            if (b.contains("seenOffset")) be.seenOffset = jsonToDVec3(b["seenOffset"]);
          }
          if (be.galaxy >= 0 && be.key >= 0) rec.bodyEdits.push_back(be);
        }
      }
      if (u.contains("overrides") && u["overrides"].is_array()) {
        for (const auto& o : u["overrides"]) {
          UniverseOverride ov;
          ov.index           = o.value("index",           -1);
          ov.deleted         = o.value("deleted",         false);
          if (o.contains("position")) ov.position = jsonToDVec3(o["position"]);
          if (o.contains("rotation")) ov.rotation = jsonToVec3(o["rotation"]);
          ov.name            = o.value("name",            std::string{});
          ov.member          = o.value("member",          true);
          ov.temperature        = o.value("temperature",        4500.f);
          ov.renderMode         = o.value("renderMode",         0);
          ov.nebulaScatterScale = o.value("nebulaScatterScale", 0.4f);
          ov.particleSizeSpread = o.value("particleSizeSpread", 0.0f);
          ov.look               = jsonToCloudLook(o);
          ov.computeMethod      = o.value("computeMethod",      1);
          ov.theta              = o.value("theta",              UniverseOverride{}.theta);
          ov.fullStars          = o.value("fullStars",          0);
          ov.simulatePhysics = o.value("simulatePhysics", false);
          ov.dataFile        = o.value("dataFile",        std::string{});
          ov.formationFile   = o.value("formationFile",   std::string{});
          ov.count           = o.value("count",           0);
          ov.sizeX           = o.value("sizeX",           3.f);
          ov.sizeY           = o.value("sizeY",           3.f);
          ov.sizeZ           = o.value("sizeZ",           3.f);
          ov.scale           = o.value("scale",           1.0f);
          if (o.contains("keyframes")) ov.keyframes = jsonToKeyframes(o["keyframes"]);
          if (ov.index >= 0) rec.overrides.push_back(ov);
        }
      }
      data.universes.push_back(rec);
    }
  }

  // ── Scene settings ──
  if (root.contains("settings")) {
    SettingsFromJson(root["settings"], data.settings);
  }

  std::cout << "[ProjectSerializer] Loaded " << data.objects.size()
            << " objects from " << path << "\n";
  return data;
}

// ─── Particle sidecars ───────────────────────────────────────────────────────
// The exact particles of a cloud whose identity is DATA (simulated galaxies,
// hand-sculpted procedural clouds). Binary on purpose: 100k particles are
// ~2.8 MB here vs ~10x that as JSON, and they round-trip bit-exactly.
static constexpr char     kPclMagic[8] = {'S','P','C','L','P','T','0','1'};

bool ProjectSerializer::SaveCloudParticles(const std::string& path,
                                           const std::vector<CloudParticle>& particles)
{
  std::ofstream f(path, std::ios::binary);
  if (!f) { std::cerr << "[ProjectSerializer] cannot write " << path << "\n"; return false; }
  f.write(kPclMagic, 8);
  uint32_t n = (uint32_t)particles.size();
  f.write(reinterpret_cast<const char*>(&n), 4);
  for (const auto& p : particles) {
    float rec[7] = { p.position.x, p.position.y, p.position.z,
                     p.velocity.x, p.velocity.y, p.velocity.z, p.mass };
    f.write(reinterpret_cast<const char*>(rec), sizeof(rec));
  }
  return (bool)f;
}

bool ProjectSerializer::LoadCloudParticles(const std::string& path,
                                           std::vector<CloudParticle>& out)
{
  out.clear();
  std::ifstream f(path, std::ios::binary);
  if (!f) { std::cerr << "[ProjectSerializer] cannot read " << path << "\n"; return false; }
  char magic[8];
  f.read(magic, 8);
  if (!f || std::memcmp(magic, kPclMagic, 8) != 0) {
    std::cerr << "[ProjectSerializer] bad particle file " << path << "\n";
    return false;
  }
  uint32_t n = 0;
  f.read(reinterpret_cast<char*>(&n), 4);
  if (!f || n > 200000000u) return false;
  out.reserve(n);
  for (uint32_t i = 0; i < n; ++i) {
    float rec[7];
    f.read(reinterpret_cast<char*>(rec), sizeof(rec));
    if (!f) { out.clear(); return false; }
    CloudParticle p;
    p.position = {rec[0], rec[1], rec[2]};
    p.velocity = {rec[3], rec[4], rec[5]};
    p.acceleration = {0, 0, 0};
    p.mass = rec[6];
    out.push_back(p);
  }
  return true;
}
