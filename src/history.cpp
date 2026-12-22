#include "history.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <ctime>
#include <map>
#include <set>
#include <unordered_map>
#include "imgui.h"
#include "projectJson.h"
#include "uiScale.h"

using json = nlohmann::json;
using Id   = unsigned long long;

namespace {

// ── Comparing ────────────────────────────────────────────────────────────────
bool Same(const vec3& a, const vec3& b)   { return a.x == b.x && a.y == b.y && a.z == b.z; }
bool Same(const dvec3& a, const dvec3& b) { return a.x == b.x && a.y == b.y && a.z == b.z; }
bool Same(const CloudLook& a, const CloudLook& b) { return a == b; }
bool Same(const std::vector<CameraKeyframe>& a, const std::vector<CameraKeyframe>& b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    const CameraKeyframe &p = a[i], &q = b[i];
    if (p.frame != q.frame || p.rotation != q.rotation || p.pitch != q.pitch || p.roll != q.roll ||
        p.zoom != q.zoom || p.smooth != q.smooth || p.mValid != q.mValid ||
        p.tie != q.tie || p.tieName != q.tieName || p.tieNth != q.tieNth || p.grounded != q.grounded) return false;
    for (int k = 0; k < 3; ++k) if (p.rel[k] != q.rel[k]) return false;
    for (int k = 0; k < 3; ++k) if (p.pos[k] != q.pos[k]) return false;
    for (int k = 0; k < 9; ++k) if (p.m[k] != q.m[k]) return false;
  }
  return true;
}
template <class T> bool Same(const T& a, const T& b) { return a == b; }

// ── What a cloud is, as far as the user can change it ────────────────────────
struct CloudState {
  Id       id{0};
  int      idx{-1};
  bool     cluster{false};        // one a universe galaxy contains: comes and goes by itself
  bool     haloResolved{false};
  unsigned stamp{0};              // its recorded frame: a place that differs with this was the physics' doing
  std::string name, description;
  dvec3 position{};
  vec3  rotation{};
  std::vector<CameraKeyframe> keyframes;
  CloudLook look;
  float temperature{0}, scatter{0}, spread{0}, theta{0}, haloV{0}, haloR{0}, massScale{1}, scale{1};
  int   renderMode{0}, method{0};
  bool  halo{false}, simulate{false}, member{false};
};
template <class S, class F> void EachField(S& a, S& b, F&& f) {
  f("position", a.position, b.position);
  f("rotation", a.rotation, b.rotation);
  f("name", a.name, b.name);
  f("description", a.description, b.description);
  f("keyframes", a.keyframes, b.keyframes);
  f("look", a.look, b.look);
  f("temperature", a.temperature, b.temperature);
  f("renderMode", a.renderMode, b.renderMode);
  f("gasDensity", a.scatter, b.scatter);
  f("clumpiness", a.spread, b.spread);
  f("physicsMethod", a.method, b.method);
  f("theta", a.theta, b.theta);
  f("darkMatterHalo", a.halo, b.halo);
  f("haloSpeed", a.haloV, b.haloV);
  f("haloCore", a.haloR, b.haloR);
  f("massScale", a.massScale, b.massScale);
  f("size", a.scale, b.scale);
  f("simulatePhysics", a.simulate, b.simulate);
  f("universeMember", a.member, b.member);
}

struct ObjState {
  Id       id{0};
  int      idx{-1};
  bool     slot{false};           // a universe's generated body: its place and name live in the body edits
  unsigned stamp{0};
  json     j;
};

struct Snapshot {
  std::vector<ObjState>   objs;
  std::vector<CloudState> clouds;
  json                    settings;
  GridData                grid;
  std::shared_ptr<std::vector<UniverseRecord>> records;
  std::vector<UniBodyEdit> edits;
  unsigned                playhead{0};
};

// ── One step ─────────────────────────────────────────────────────────────────
struct ObjDelta   { Id id; int was, now; json before, after; };        // was/now: place in the list, -1 = not there
struct CloudDelta { Id id; int was, now; CloudState before, after; };
struct Delta {
  std::vector<ObjDelta>   objs;
  std::vector<CloudDelta> clouds;
  json settingsBefore, settingsAfter;                                  // the changed keys only; null = the key was absent
  bool gridChanged{false};
  GridData gridBefore, gridAfter;
  std::shared_ptr<std::vector<UniverseRecord>> recsBefore, recsAfter;  // null = unchanged
  std::shared_ptr<std::vector<UniBodyEdit>>    editsBefore, editsAfter;
  bool empty() const {
    return objs.empty() && clouds.empty() && settingsBefore.empty() && settingsAfter.empty() && !gridChanged && !recsAfter && !editsAfter;
  }
};
struct Node {
  int parent{-1};
  std::vector<int> kids;
  int next{-1};                   // the branch redo takes: the one last been on
  std::string label, detail;
  std::time_t at{0};
  Delta d;
};

bool SameRecords(const std::vector<UniverseRecord>& a, const std::vector<UniverseRecord>& b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    const UniverseRecord &p = a[i], &q = b[i];
    if (p.catalog != q.catalog || p.seed != q.seed || p.radiusGly != q.radiusGly || p.galaxyCount != q.galaxyCount ||
        p.starsPerGalaxy != q.starsPerGalaxy || p.clustering != q.clustering || p.popSpiral != q.popSpiral ||
        p.popElliptical != q.popElliptical || p.popIrregular != q.popIrregular || p.centralBlackHoles != q.centralBlackHoles ||
        p.nebulaePerGalaxy != q.nebulaePerGalaxy || p.planetsPerSystem != q.planetsPerSystem || p.variety != q.variety ||
        p.clustersPerGalaxy != q.clustersPerGalaxy || p.nebulaVolumeRes != q.nebulaVolumeRes ||
        p.liveObjectBudget != q.liveObjectBudget) return false;
  }
  return true;
}
// Where it was last seen is bookkeeping, not something anyone edited.
bool SameEdit(const UniBodyEdit& a, const UniBodyEdit& b) {
  return a.rec == b.rec && a.gal == b.gal && a.key == b.key && a.moved == b.moved && a.renamed == b.renamed &&
         a.deleted == b.deleted && a.size == b.size && (!a.moved || (Same(a.origin, b.origin) && Same(a.offset, b.offset))) &&
         a.name == b.name && a.description == b.description;
}
bool Means(const UniBodyEdit& e) { return e.moved || e.renamed || e.deleted || e.size > 0.0f; }
const UniBodyEdit* FindEdit(const std::vector<UniBodyEdit>& v, const UniBodyEdit& k) {
  for (const UniBodyEdit& e : v) if (e.rec == k.rec && e.gal == k.gal && e.key == k.key) return Means(e) ? &e : nullptr;
  return nullptr;
}

// ── Words for what changed ───────────────────────────────────────────────────
std::string Num(double v) { char b[40]; std::snprintf(b, sizeof(b), "%.4g", v); return b; }
std::string Pretty(std::string k) {
  auto strip = [&](const char* pre, const char* with) {
    const size_t n = std::char_traits<char>::length(pre);
    if (k.size() > n && k.compare(0, n, pre) == 0 && std::isupper((unsigned char)k[n])) k = with + k.substr(n);
  };
  strip("ae", "autoExposure"); strip("pp", ""); strip("rt", "raytracer"); strip("cine", "cinematic");
  std::string out;
  for (size_t i = 0; i < k.size(); ++i) {
    const char c = k[i];
    if (c == '_') { out += ' '; continue; }
    if (std::isupper((unsigned char)c) && i > 0 && !std::isupper((unsigned char)k[i - 1])) out += ' ';
    out += (i == 0) ? (char)std::toupper((unsigned char)c) : (char)std::tolower((unsigned char)c);
  }
  return out;
}
std::string Was(const json& a, const json& b) {
  if (a.is_boolean() && b.is_boolean()) return b.get<bool>() ? ": on" : ": off";
  if (a.is_number() && b.is_number())   return ": " + Num(a.get<double>()) + " to " + Num(b.get<double>());
  return "";
}
std::string Was(float a, float b) { return ": " + Num(a) + " to " + Num(b); }
std::string KeyWords(size_t was, size_t now) {
  return now > was ? "Added keyframe" : now < was ? "Removed keyframe" : "Changed keyframe";
}

// The keys of two JSON objects that differ, each side's values. Null = absent.
void DiffKeys(const json& a, const json& b, json& before, json& after) {
  for (auto it = a.begin(); it != a.end(); ++it) {
    const auto o = b.find(it.key());
    if (o == b.end())      { before[it.key()] = it.value(); after[it.key()] = nullptr; }
    else if (*o != *it)    { before[it.key()] = it.value(); after[it.key()] = *o; }
  }
  for (auto it = b.begin(); it != b.end(); ++it)
    if (!a.contains(it.key())) { before[it.key()] = nullptr; after[it.key()] = it.value(); }
}
void DropKey(json& before, json& after, const char* k) { before.erase(k); after.erase(k); }
void Overlay(json& live, const json& patch) {
  for (auto it = patch.begin(); it != patch.end(); ++it) {
    if (it.value().is_null()) live.erase(it.key());
    else                      live[it.key()] = it.value();
  }
}

std::string ObjectWords(const std::string& name, const std::string& key, const json& a, const json& b) {
  if (key == "position" || key == "localOffset") return "Moved " + name;
  if (key == "rotation")     return "Turned " + name;
  if (key == "name")         return "Renamed " + a.get<std::string>() + " to " + b.get<std::string>();
  if (key == "visualRadius") return "Size of " + name + Was(a, b);
  if (key == "shaderType")   return "Type of " + name;
  if (key == "texturePath")  return "Texture of " + name;
  if (key == "normalMapPath") return "Normal map of " + name;
  if (key == "nightMapPath") return "Night lights of " + name;
  if (key == "meshPath")     return "Model of " + name;
  if (key == "keyframes")    return KeyWords(a.size(), b.size()) + " of " + name;
  if (key == "rings") {
    const size_t n = a.is_array() ? a.size() : 0, m = b.is_array() ? b.size() : 0;
    return (m > n ? "Added ring to " : m < n ? "Removed ring from " : "Rings of ") + name;
  }
  if ((key == "surface" || key == "nebula") && a.is_object() && b.is_object()) {
    json x = json::object(), y = json::object();
    DiffKeys(a, b, x, y);
    if (x.size() == 1) return Pretty(x.begin().key()) + " of " + name + Was(x.begin().value(), y.begin().value());
  }
  return Pretty(key) + " of " + name + Was(a, b);
}
std::string SettingWords(const std::string& key, const json& a, const json& b) {
  const size_t n = a.is_array() ? a.size() : 0, m = b.is_array() ? b.size() : 0;
  if (key == "cameraKeyframes") return KeyWords(n, m) + " of the camera";
  if (key == "keypoints")       return m > n ? "Added marker" : m < n ? "Removed marker" : "Changed marker";
  if (key == "recStartFrame")   return "Recording start" + Was(a, b);
  if (key == "recStopFrame")    return "Recording stop" + Was(a, b);
  if (key == "simSpeed")        return "Time step";
  if (key == "sceneCameras") {
    if (m > n) return "Added a camera";
    if (m < n) return "Deleted a camera";
    for (size_t i = 0; i < m; ++i) if (a[i] != b[i]) {
      const std::string nm = b[i].value("name", std::string("camera"));
      json x = json::object(), y = json::object();
      DiffKeys(a[i], b[i], x, y);
      return ObjectWords(nm, x.begin().key(), x.begin().value(), y.begin().value());
    }
  }
  return Pretty(key) + Was(a, b);
}

} // namespace

// ─────────────────────────────────────────────────────────────────────────────
struct EditHistory::Impl {
  Renderer& r;
  std::vector<PhysicsObject>& objects;
  std::vector<LineObject>&    lines;
  std::vector<std::unique_ptr<CloudObject>>& clouds;
  GridData&                    grid;
  std::vector<UniverseRecord>& records;
  std::vector<UniBodyEdit>&    edits;
  EditHistory& h;

  Id nextId{1};
  std::vector<std::unique_ptr<Node>> nodes;      // a number is never used twice; null = forgotten
  int  root{0}, cur{0};
  std::map<Id, std::unique_ptr<CloudObject>>   goneClouds;
  std::map<Id, std::unique_ptr<PhysicsObject>> goneObjs;
  std::shared_ptr<std::vector<UniverseRecord>> recsKept;

  Snapshot base;
  bool tracking{false};           // something is being done: base is the scene before it
  int  quiet{0};                  // frames since the last sign of it
  int  settle{10};                // frames still to let pass after a project was opened
  std::string note; double noteAt{-10.0};
  bool scrollToCur{true};

  Impl(Renderer& r_, std::vector<PhysicsObject>& o, std::vector<LineObject>& l, std::vector<std::unique_ptr<CloudObject>>& c,
       GridData& g, std::vector<UniverseRecord>& rec, std::vector<UniBodyEdit>& e, EditHistory& h_)
    : r(r_), objects(o), lines(l), clouds(c), grid(g), records(rec), edits(e), h(h_) {}

  // ── Reading the scene ──────────────────────────────────────────────────────
  static Id SlotId(const PhysicsObject& o) {     // the body, whichever slot holds it
    return (1ull << 63) | ((Id)(o.uniRecord & 0x3ff) << 53) | ((Id)(o.uniGalaxy & 0x1fffff) << 32) | (Id)(unsigned)o.uniContent;
  }
  // A cluster's slot is handed from one to another, so it goes by which it is.
  static Id CloudId(const CloudObject& c) {
    if (c.uniClusterGal < 0) return c.editId;
    return (1ull << 62) | ((Id)(c.uniRecord & 0xff) << 53) | ((Id)(c.uniClusterGal & 0x1fffff) << 32) | (Id)(unsigned)c.uniClusterKey;
  }
  static CloudState Read(const CloudObject& c, int idx) {
    CloudState s;
    const RenderedObject& ro = c.renderedObject;
    s.id = CloudId(c); s.idx = idx; s.cluster = c.uniClusterGal >= 0; s.haloResolved = c.haloResolved; s.stamp = c.timeframe;
    s.name = c.name; s.description = c.description; s.position = c.position; s.rotation = c.rotationDeg;
    s.keyframes = c.keyframes; s.look = ro.look; s.temperature = c.temperature; s.scatter = c.nebulaScatterScale;
    s.spread = c.particleSizeSpread; s.theta = c.barnesHutTheta; s.haloV = ro.haloVFlat; s.haloR = ro.haloRCore;
    s.massScale = c.massScale; s.scale = c.scale; s.renderMode = c.renderMode; s.method = (int)c.computeMethod;
    s.halo = c.useDarkMatterHalo; s.simulate = c.simulatePhysics; s.member = c.universeMember;
    return s;
  }
  // The settings the project file holds, less the camera and which view is up,
  // plus the few of the editor's own that are not in it.
  json ReadSettings() const {
    json s = SettingsToJson(h.readSettings());
    for (const char* k : {"camX", "camY", "camZ", "camRotation", "camPitch", "camRoll", "camZoom",
                          "editorViewport", "cinematicFullscreen", "cinematicViewEnabled"}) s.erase(k);
    // Exploration sets these for itself.
    if (r.exploring()) for (const char* k : {"cinematicRaster", "simSpeed", "playbackSpeed"}) s.erase(k);
    s["theme"]                 = std::string(r.appTheme);
    s["explorationResolution"] = r.exploreResolutionH;
    s["vimMode"]               = r.vimMode;
    s["moveGizmo"]             = r.showMoveGizmo;
    s["rotateGizmo"]           = r.showRotateGizmo;
    s["stepsPerOrbit"]         = r.autoStepsPerOrbit;
    s["projectName"]           = std::string(r.projectNameBuf);
    s["projectImage"]          = std::string(r.projectImageBuf);
    return s;
  }
  Snapshot Read() {
    Snapshot s;
    const int sel = r.selectedIdx;
    for (int i = 0; i < (int)objects.size(); ++i) {
      PhysicsObject& o = objects[(size_t)i];
      if (o.isUniverseSlot()) {
        // A generated body is only ever edited while it is the one selected.
        if (i == sel && o.uniActive) s.objs.push_back({SlotId(o), i, true, o.getTimeframe(), ObjectToJson(o)});
        continue;
      }
      if (!o.editId) o.editId = nextId++;
      s.objs.push_back({o.editId, i, false, o.getTimeframe(), ObjectToJson(o)});
    }
    s.clouds.reserve(clouds.size());
    for (int i = 0; i < (int)clouds.size(); ++i) {
      if (!clouds[(size_t)i]) continue;
      CloudObject& c = *clouds[(size_t)i];
      if (!c.editId) c.editId = nextId++;
      s.clouds.push_back(Read(c, i));
    }
    s.settings = ReadSettings();
    s.grid     = grid;
    if (!recsKept || !SameRecords(*recsKept, records)) recsKept = std::make_shared<std::vector<UniverseRecord>>(records);
    s.records  = recsKept;
    s.edits    = edits;
    s.playhead = r.timelinePlayhead;
    return s;
  }

  // ── What differs, and how to say it ────────────────────────────────────────
  Delta Diff(const Snapshot& a, const Snapshot& b, std::vector<std::string>& words) const {
    Delta d;
    const bool timeMoved = a.playhead != b.playhead;

    // Universes first: a new one brings its galaxies, which need no line each.
    const bool recs = a.records != b.records;
    if (recs) {
      d.recsBefore = a.records; d.recsAfter = b.records;
      words.push_back(b.records->size() > a.records->size() ? "Created a universe"
                    : b.records->size() < a.records->size() ? "Removed a universe" : "Made the universe again");
    }

    std::unordered_map<Id, const CloudState*> was, now;
    for (const CloudState& c : a.clouds) was[c.id] = &c;
    for (const CloudState& c : b.clouds) now[c.id] = &c;
    std::vector<const CloudState*> came, went;
    for (const CloudState& c : b.clouds) if (!c.cluster && !was.count(c.id)) came.push_back(&c);
    for (const CloudState& c : a.clouds) if (!c.cluster && !now.count(c.id) && goneClouds.count(c.id)) went.push_back(&c);
    auto cloudName = [](const CloudState& c) { return c.name.empty() ? "Cloud " + std::to_string(c.idx) : c.name; };
    for (const CloudState* c : went) d.clouds.push_back({c->id, c->idx, -1, *c, *c});
    for (const CloudState* c : came) d.clouds.push_back({c->id, -1, c->idx, *c, *c});
    if (!recs) {
      for (const CloudState* c : went) {
        bool swapped = false;
        for (const CloudState* n : came) if (n->idx == c->idx) swapped = true;
        words.push_back((swapped ? "Respawned " : "Deleted ") + cloudName(*c));
      }
      for (const CloudState* n : came) {
        bool swapped = false;
        for (const CloudState* c : went) if (n->idx == c->idx) swapped = true;
        if (!swapped) words.push_back("Added " + cloudName(*n));
      }
    }
    bool galaxyResized = false;
    for (const CloudState& q : b.clouds) {
      const auto it = was.find(q.id);
      if (it != was.end() && !q.cluster && it->second->scale != q.scale) galaxyResized = true;
    }
    for (const CloudState& q : b.clouds) {
      const auto it = was.find(q.id);
      if (it == was.end()) continue;
      const CloudState& p = *it->second;
      const std::string nm = cloudName(p);
      CloudState x = p, y = q;
      // Moved by its physics, by its keyframes or round its galaxy, not by hand.
      if (p.stamp != q.stamp || p.cluster || (timeMoved && !p.keyframes.empty())) { y.position = x.position; }
      if (timeMoved && !p.keyframes.empty()) y.rotation = x.rotation;
      if (p.haloResolved != q.haloResolved)  { y.haloV = x.haloV; y.haloR = x.haloR; }
      if (p.scale != q.scale) { y.haloV = x.haloV; y.haloR = x.haloR; }   // the halo goes with the size
      if (p.cluster && galaxyResized) y.scale = x.scale;                   // a cluster follows its galaxy's size by itself
      bool any = false;
      EachField(x, y, [&](const char* key, auto& u, auto& v) {
        if (Same(u, v)) return;
        any = true;
        using T = std::decay_t<decltype(u)>;
        const std::string k = key;
        if constexpr (std::is_same_v<T, dvec3>)            words.push_back("Moved " + nm);
        else if constexpr (std::is_same_v<T, vec3>)        words.push_back("Turned " + nm);
        else if constexpr (std::is_same_v<T, std::vector<CameraKeyframe>>) words.push_back(KeyWords(u.size(), v.size()) + " of " + nm);
        else if constexpr (std::is_same_v<T, std::string>) words.push_back(k == "name" ? "Renamed " + u + " to " + v : Pretty(k) + " of " + nm);
        else if constexpr (std::is_same_v<T, bool>)        words.push_back(Pretty(k) + " of " + nm + (v ? ": on" : ": off"));
        else if constexpr (std::is_same_v<T, CloudLook>) {
          int n = 0; const CloudLookRow* rows = CloudLookRows(n);
          for (int i = 0; i < n; ++i) {
            const int lk = rows[i].key;
            if (u.has(lk) == v.has(lk) && (!u.has(lk) || u.v[lk] == v.v[lk])) continue;
            words.push_back(std::string(rows[i].label) + " of " + nm + (u.has(lk) && v.has(lk) ? Was(u.v[lk], v.v[lk]) : ""));
          }
        }
        else words.push_back(Pretty(k) + " of " + nm + Was((float)u, (float)v));
      });
      if (any) d.clouds.push_back({q.id, q.idx, q.idx, std::move(x), std::move(y)});
    }

    std::unordered_map<Id, const ObjState*> owas, onow;
    for (const ObjState& o : a.objs) owas[o.id] = &o;
    for (const ObjState& o : b.objs) onow[o.id] = &o;
    for (const ObjState& o : a.objs)
      if (!o.slot && !onow.count(o.id) && goneObjs.count(o.id)) {
        d.objs.push_back({o.id, o.idx, -1, {}, {}});
        words.push_back("Deleted " + o.j.value("name", std::string("object")));
      }
    for (const ObjState& o : b.objs) {
      const std::string nm = o.j.value("name", std::string("object"));
      const auto it = owas.find(o.id);
      if (it == owas.end()) {
        if (o.slot) continue;
        d.objs.push_back({o.id, -1, o.idx, {}, {}});
        words.push_back("Added " + nm);
        continue;
      }
      const ObjState& p = *it->second;
      json x = json::object(), y = json::object();
      DiffKeys(p.j, o.j, x, y);
      for (const char* k : {"spin", "cloudPhase"}) DropKey(x, y, k);      // time's doing, never an edit
      if (x.empty()) continue;
      const bool keyed = !p.j["keyframes"].empty();
      if (o.slot || p.stamp != o.stamp || (timeMoved && keyed))
        for (const char* k : {"position", "localOffset", "velocity"}) DropKey(x, y, k);
      if (timeMoved && keyed) DropKey(x, y, "rotation");
      if (o.slot) for (const char* k : {"name", "description", "visualRadius", "schwarzschildRadius"}) DropKey(x, y, k);
      if (x.empty()) continue;
      const std::string old = p.j.value("name", nm);
      // What was asked for comes first, whatever else it brought with it.
      std::vector<std::string> keys;
      for (const char* k : {"shaderType", "name", "position", "simulatePhysics"}) if (x.contains(k)) keys.push_back(k);
      for (auto k = x.begin(); k != x.end(); ++k)
        if (std::find(keys.begin(), keys.end(), k.key()) == keys.end() && !(k.key() == "localOffset" && x.contains("position")))
          keys.push_back(k.key());
      for (const std::string& k : keys) words.push_back(ObjectWords(old, k, x[k], y[k]));
      d.objs.push_back({o.id, o.idx, o.idx, std::move(x), std::move(y)});
    }

    json x = json::object(), y = json::object();
    DiffKeys(a.settings, b.settings, x, y);
    if (timeMoved && x.contains("sceneCameras")) {
      // Cameras riding their keyframes: where they are is the playhead's doing.
      auto still = [](json v) {
        for (json& c : v) if (c.contains("keyframes") && !c["keyframes"].empty()) { c.erase("position"); c.erase("rotation"); c.erase("fov"); }
        return v;
      };
      if (still(x["sceneCameras"]) == still(y["sceneCameras"])) DropKey(x, y, "sceneCameras");
    }
    for (const char* k : {"cinematicRaster", "simSpeed", "playbackSpeed"})      // entering or leaving exploration, not an edit
      if (x.contains(k) && (x[k].is_null() || y[k].is_null())) DropKey(x, y, k);
    for (auto it = x.begin(); it != x.end(); ++it) words.push_back(SettingWords(it.key(), it.value(), y[it.key()]));
    if (!x.empty()) { d.settingsBefore = std::move(x); d.settingsAfter = std::move(y); }

    const GridData &g = a.grid, &q = b.grid;
    if (g.visible != q.visible || g.cellSize != q.cellSize || g.radius != q.radius || g.showX != q.showX ||
        g.showY != q.showY || g.showZ != q.showZ || g.adaptive != q.adaptive) {
      d.gridChanged = true; d.gridBefore = g; d.gridAfter = q;
      words.push_back(g.visible != q.visible ? (q.visible ? "Grid: on" : "Grid: off") : "Changed the grid");
    }

    bool editsDiffer = false;
    auto editName = [&](const UniBodyEdit& e) {
      if (!e.name.empty()) return e.name;
      for (const PhysicsObject& o : objects)
        if (o.isUniverseSlot() && o.uniRecord == e.rec && o.uniGalaxy == e.gal && o.uniContent == e.key && !o.name.empty()) return o.name;
      return std::string("a generated body");
    };
    for (const UniBodyEdit& e : b.edits) {
      if (!Means(e)) continue;
      const UniBodyEdit* o = FindEdit(a.edits, e);
      if (o && SameEdit(*o, e)) continue;
      editsDiffer = true;
      if (e.deleted && !(o && o->deleted)) words.push_back("Deleted " + editName(e));
      else if (e.renamed && (!o || !o->renamed || o->name != e.name)) words.push_back("Renamed " + editName(e));
      else if (e.renamed && o && o->description != e.description)     words.push_back("Description of " + editName(e));
      else if (e.size != (o ? o->size : 0.0f)) words.push_back("Size of " + editName(e));
      else words.push_back("Moved " + editName(e));
    }
    for (const UniBodyEdit& e : a.edits) if (Means(e) && !FindEdit(b.edits, e)) editsDiffer = true;
    if (editsDiffer) {
      d.editsBefore = std::make_shared<std::vector<UniBodyEdit>>(a.edits);
      d.editsAfter  = std::make_shared<std::vector<UniBodyEdit>>(b.edits);
    }
    return d;
  }

  void Commit() {
    tracking = false;
    const Snapshot after = Read();
    std::vector<std::string> words;
    Delta d = Diff(base, after, words);
    base = Snapshot{};
    if (d.empty()) { DropUnused(); return; }
    auto n = std::make_unique<Node>();
    n->parent = cur;
    n->label  = words.empty() ? "Changed the scene" : words[0];
    if (words.size() > 1) n->label += " (+" + std::to_string(words.size() - 1) + ")";
    for (size_t i = 0; i < words.size() && i < 20; ++i) n->detail += (i ? "\n" : "") + words[i];
    if (words.size() > 20) n->detail += "\n...";
    n->at = std::time(nullptr);
    n->d  = std::move(d);
    const int id = (int)nodes.size();
    nodes[(size_t)cur]->kids.push_back(id);
    nodes[(size_t)cur]->next = id;
    nodes.push_back(std::move(n));
    cur = id;
    scrollToCur = true;
    Forget();
    DropUnused();
  }

  // ── Forgetting ─────────────────────────────────────────────────────────────
  int Live() const { int n = 0; for (const auto& p : nodes) n += p ? 1 : 0; return n; }
  void Forget() {
    constexpr int kMost = 400;
    while (Live() > kMost && cur != root) {
      int keep = cur;
      while (nodes[(size_t)keep]->parent != root) keep = nodes[(size_t)keep]->parent;
      std::vector<int> st{root};
      while (!st.empty()) {
        const int i = st.back(); st.pop_back();
        for (int k : nodes[(size_t)i]->kids) if (k != keep) st.push_back(k);
        nodes[(size_t)i].reset();
      }
      root = keep;
      nodes[(size_t)root]->parent = -1;
      nodes[(size_t)root]->d = Delta{};
    }
  }
  // What was deleted is kept only while some step could bring it back.
  void DropUnused() {
    if (goneClouds.empty() && goneObjs.empty()) return;
    std::set<Id> c, o;
    for (const auto& n : nodes) if (n) {
      for (const CloudDelta& x : n->d.clouds) if (x.was < 0 || x.now < 0) c.insert(x.id);
      for (const ObjDelta& x : n->d.objs)     if (x.was < 0 || x.now < 0) o.insert(x.id);
    }
    std::erase_if(goneClouds, [&](const auto& p) { return !c.count(p.first); });
    std::erase_if(goneObjs,   [&](const auto& p) { return !o.count(p.first); });
  }

  // ── Putting it back ────────────────────────────────────────────────────────
  void Write(PhysicsObject& o, const json& patch, bool slot) {
    json live = ObjectToJson(o);
    Overlay(live, patch);
    const PhysicsObjectData d = ObjectFromJson(live);
    auto has = [&](const char* k) { return patch.contains(k); };
    RenderedObject& ro = o.renderedObject;
    if (!slot) {
      o.name = d.name; o.description = d.description;
      o.data.position = d.position; o.localOffset = d.localOffset; o.data.velocity = d.velocity;
      ro.coordinates = d.position; ro.localOffset = d.localOffset;
    }
    o.data.mass = d.mass; o.data.color = d.color; o.temperature = d.temperature;
    o.rotationDeg = d.rotation; o.rotationPeriodH = d.rotationPeriodH;
    if (has("schwarzschildRadius")) o.schwarzschildRadius = d.schwarzschildRadius;
    o.starSurface = {d.starContrast, d.starScale, d.starEvolve, d.starSpots, d.starWarp};
    o.atmosphereEnabled = d.atmosphereEnabled; o.atmosphereHeight = d.atmosphereHeight; o.atmosphereFalloff = d.atmosphereFalloff;
    o.atmosphereIntensity = d.atmosphereIntensity; o.atmosphereScatter = d.atmosphereColor;
    o.cloudsEnabled = d.cloudsEnabled; o.cloudCoverage = d.cloudCoverage; o.cloudScale = d.cloudScale; o.cloudBanded = d.cloudBanded;
    o.cloudTurbulence = d.cloudTurbulence; o.cloudSoftness = d.cloudSoftness; o.cloudAltitude = d.cloudAltitude;
    o.cloudWhiteness = d.cloudWhiteness; o.cloudDrift = d.cloudDrift;
    o.rings = d.rings; o.keyframes = d.keyframes;
    if (has("surface") || live.contains("surface")) o.surface = d.surface;
    o.normalMapStrength = d.normalMapStrength; o.nightMapStrength = d.nightMapStrength;
    o.simulateCollision = d.simulateCollision; o.innerHeat = d.innerHeat; o.airDensity = d.airDensity;
    if (has("simulatePhysics")) { o.simulatePhysics = d.simulatePhysics; o.clearRecording(); }

    if (has("shaderType") || has("visualRadius") || has("meshPath")) {
      if (has("shaderType")) { o.shaderType = (ObjectType)d.shaderType; ApplyShaderForType(ro, o.shaderType); }
      o.visualRadius = d.visualRadius;
      const float rad = o.visualRadius * r.activeSizeExag();
      const bool model = o.shaderType == ObjectType::FreeModel && !d.meshPath.empty();
      if (model && (has("meshPath") || has("shaderType"))) {
        o.meshPath = d.meshPath;
        if (!ro.LoadMeshFromOBJ(o.meshPath, rad)) { o.meshPath.clear(); ro.GenerateMeshSphere(rad, 32, 32); }
      } else if (!has("meshPath") && !has("shaderType") && ro.isFreeMesh()) {
        ro.SetFreeMeshRadius(rad);
      } else {
        o.meshPath = d.meshPath;
        ro.GenerateMeshSphere(rad, 32, 32);      // a small body's own mesh is made again by the surface bake
      }
    }
    // A baked surface has the two texture slots; the files come back when it goes.
    const bool mirror = !ro.isFreeMesh(), baked = o.surfaceBakedHash != 0;
    if (has("texturePath"))   { o.texturePath = d.texturePath;     if (!baked) { if (d.texturePath.empty())   ro.clearTexture();   else ro.loadTexture(d.texturePath, mirror); } }
    if (has("normalMapPath")) { o.normalMapPath = d.normalMapPath; if (!baked) { if (d.normalMapPath.empty()) ro.clearNormalMap(); else ro.loadNormalMap(d.normalMapPath, mirror); } }
    if (has("nightMapPath"))  { o.nightMapPath = d.nightMapPath;   if (d.nightMapPath.empty()) ro.clearNightMap(); else ro.loadNightMap(d.nightMapPath, mirror); }

    if (live.contains("nebula") && (has("nebula") || (o.shaderType == ObjectType::Nebula && (has("shaderType") || has("visualRadius"))))) {
      auto& n = o.nebula;
      n.seed = d.nebulaSeed; n.palette = d.nebulaPalette; n.emission = d.nebulaEmission; n.excitation = d.nebulaExcitation;
      n.dust = d.nebulaDust; n.detail = d.nebulaDetail; n.density = d.nebulaDensity; n.lights = d.nebulaLights; n.steps = d.nebulaSteps;
      for (int k = 0; k < 3; ++k) n.extent[k] = d.nebulaExtent[k];
      n.volumeRes = d.nebulaVolumeRes; n.sourceCloud = d.nebulaSourceCloud;
      o.SyncNebulaToRender();
    }
  }

  void Write(CloudObject& c, const CloudState& from, const CloudState& to) {
    CloudState s = Read(c, 0), f = from, t = to;
    bool moved = false, sim = false;
    float mass = 1.0f;
    // Only what the step changed: the rest of the cloud is left as it stands.
    auto copy = [&](auto member) { if (!Same(f.*member, t.*member)) { s.*member = t.*member; return true; } return false; };
    moved = copy(&CloudState::position);
    copy(&CloudState::rotation); copy(&CloudState::name); copy(&CloudState::description); copy(&CloudState::keyframes);
    copy(&CloudState::temperature); copy(&CloudState::renderMode); copy(&CloudState::scatter); copy(&CloudState::spread);
    copy(&CloudState::method); copy(&CloudState::theta); copy(&CloudState::halo); copy(&CloudState::haloV); copy(&CloudState::haloR);
    copy(&CloudState::member);
    sim = copy(&CloudState::simulate);
    if (f.massScale != t.massScale && f.massScale > 0.0f) mass = t.massScale / f.massScale;
    for (int k = 0; k < CloudLook::Count; ++k)
      if (f.look.has(k) != t.look.has(k) || (t.look.has(k) && f.look.v[k] != t.look.v[k])) {
        if (t.look.has(k)) s.look.set(k, t.look.v[k]); else s.look.clear(k);
      }
    RenderedObject& ro = c.renderedObject;
    c.name = s.name; c.description = s.description; c.rotationDeg = s.rotation; c.keyframes = s.keyframes;
    c.temperature = s.temperature; c.renderMode = s.renderMode; c.nebulaScatterScale = s.scatter; c.particleSizeSpread = s.spread;
    c.computeMethod = (CloudComputeMethod)s.method; c.barnesHutTheta = s.theta; c.useDarkMatterHalo = s.halo;
    ro.haloVFlat = s.haloV; ro.haloRCore = s.haloR; ro.look = s.look; c.universeMember = s.member;
    if (moved) c.position = s.position;
    if (f.scale != t.scale && f.scale > 0.0f && t.scale > 0.0f) { c.Resize(t.scale / f.scale); c.scale = t.scale; }
    if (mass != 1.0f) { c.scaleMasses(mass); c.massScale = t.massScale; c.clearRecording(); }
    if (sim) { c.simulatePhysics = s.simulate; c.clearRecording(); }
  }

  int CloudAt(Id id) const { for (int i = 0; i < (int)clouds.size(); ++i) if (clouds[(size_t)i] && CloudId(*clouds[(size_t)i]) == id) return i; return -1; }
  int ObjAt(Id id) const {
    for (int i = 0; i < (int)objects.size(); ++i) {
      const PhysicsObject& o = objects[(size_t)i];
      if (o.isUniverseSlot() ? (o.uniActive && SlotId(o) == id) : o.editId == id) return i;
    }
    return -1;
  }
  Id ObjIdAt(int i) const {
    if (i < 0 || i >= (int)objects.size()) return 0;
    const PhysicsObject& o = objects[(size_t)i];
    return o.isUniverseSlot() ? SlotId(o) : o.editId;
  }

  void Apply(const Delta& d, bool forward) {
    // Whoever points at a body or cloud by its place in the list is pointed at
    // the same one again afterwards.
    const Id selObj = ObjIdAt(r.selectedIdx), lockObj = ObjIdAt(r.exploreLockObj);
    const int fc = r.FrameCloud();
    const Id lockCloud = (fc >= 0 && fc < (int)clouds.size() && clouds[(size_t)fc]) ? CloudId(*clouds[(size_t)fc]) : 0;
    const int sc = r.SelectedCloudIndex();
    const Id selCloud = (sc >= 0 && sc < (int)clouds.size() && clouds[(size_t)sc]) ? CloudId(*clouds[(size_t)sc]) : 0;

    if (d.recsAfter) {
      records = forward ? *d.recsAfter : *d.recsBefore;
      recsKept = forward ? d.recsAfter : d.recsBefore;
      std::erase_if(clouds, [](const std::unique_ptr<CloudObject>& c) { return c && c->uniClusterGal >= 0; });
      if (h.recordsChanged) h.recordsChanged();
    }

    // Out first, from the end; then in, from the front: each at its old place.
    struct Put { int at; Id id; };
    auto byPlace = [](std::vector<Put>& v) { std::sort(v.begin(), v.end(), [](const Put& a, const Put& b) { return a.at < b.at; }); };
    if (!d.clouds.empty()) {
      std::vector<Put> in; std::set<Id> out;
      for (const CloudDelta& x : d.clouds) {
        const int to = forward ? x.now : x.was, from = forward ? x.was : x.now;
        if (to < 0) out.insert(x.id); else if (from < 0) in.push_back({to, x.id});
      }
      if (!out.empty()) {
        for (auto& c : clouds) if (c && out.count(c->editId)) h.Bury(std::move(c));
        std::erase_if(clouds, [](const std::unique_ptr<CloudObject>& c) { return !c; });
      }
      byPlace(in);
      for (const Put& p : in) {
        const auto it = goneClouds.find(p.id);
        if (it == goneClouds.end()) continue;
        clouds.insert(clouds.begin() + std::min(p.at, (int)clouds.size()), std::move(it->second));
        goneClouds.erase(it);
      }
    }
    if (!d.objs.empty()) {
      std::vector<Put> in;
      for (const ObjDelta& x : d.objs) {
        const int to = forward ? x.now : x.was, from = forward ? x.was : x.now;
        if (to < 0) {
          const int i = ObjAt(x.id);
          if (i < 0) continue;
          h.Bury(std::move(objects[(size_t)i]));
          objects.erase(objects.begin() + i);
          if (i < (int)lines.size()) lines.erase(lines.begin() + i);
        } else if (from < 0) in.push_back({to, x.id});
      }
      byPlace(in);
      for (const Put& p : in) {
        const auto it = goneObjs.find(p.id);
        if (it == goneObjs.end()) continue;
        const int i = std::min(p.at, (int)objects.size());
        const vec3 at = static_cast<vec3>(it->second->data.position);
        objects.insert(objects.begin() + i, std::move(*it->second));
        lines.insert(lines.begin() + std::min(i, (int)lines.size()), LineObject(vec3(at)));
        goneObjs.erase(it);
      }
    }
    for (const CloudDelta& x : d.clouds)
      if (x.was >= 0 && x.now >= 0)
        if (const int i = CloudAt(x.id); i >= 0)
          Write(*clouds[(size_t)i], forward ? x.before : x.after, forward ? x.after : x.before);
    for (const ObjDelta& x : d.objs)
      if (x.was >= 0 && x.now >= 0)
        if (const int i = ObjAt(x.id); i >= 0)
          Write(objects[(size_t)i], forward ? x.after : x.before, objects[(size_t)i].isUniverseSlot());

    if (d.editsAfter) {
      const std::vector<UniBodyEdit>& to = forward ? *d.editsAfter : *d.editsBefore;
      const std::vector<UniBodyEdit> had = edits;
      edits = to;
      // A body whose edit changed gives its slot back; the pool fills it again
      // from the list as it is now.
      for (PhysicsObject& o : objects) {
        if (!o.isUniverseSlot() || !o.uniActive) continue;
        UniBodyEdit k; k.rec = o.uniRecord; k.gal = o.uniGalaxy; k.key = o.uniContent;
        const UniBodyEdit *p = FindEdit(had, k), *q = FindEdit(edits, k);
        if ((!p && !q) || (p && q && SameEdit(*p, *q))) continue;
        o.uniActive = false; o.renderedObject.inert = true;
      }
      ++r.uniListStamp;
    }

    const json& set = forward ? d.settingsAfter : d.settingsBefore;
    if (!set.empty()) {
      const bool full = r.cinematicFullscreen, view = r.cinematicViewEnabled, perf = r.cinematicRaster;
      const bool exag = r.exaggeratedSizes; const float exagBy = r.sizeExagFactor, pending = r.pendingSimSpeed;
      SceneSettings s = h.readSettings();
      json live = SettingsToJson(s);
      Overlay(live, set);
      s = SceneSettings{};
      SettingsFromJson(live, s);
      h.writeSettings(s);
      r.cinematicFullscreen = full; r.cinematicViewEnabled = view;
      if (!set.contains("cinematicRaster") || r.exploring()) r.cinematicRaster = perf;
      if (exag != r.exaggeratedSizes || exagBy != r.sizeExagFactor) r.sizesDirty = true;
      if (set.contains("simSpeed")) h.clearSimulation(); else r.pendingSimSpeed = pending;
      auto text = [&](const char* k, char* buf, size_t n) {
        if (!set.contains(k) || !set[k].is_string()) return false;
        std::snprintf(buf, n, "%s", set[k].get<std::string>().c_str());
        return true;
      };
      if (text("theme", r.appTheme, sizeof(r.appTheme))) r.ApplyTheme(r.appTheme);
      text("projectName",  r.projectNameBuf,  sizeof(r.projectNameBuf));
      text("projectImage", r.projectImageBuf, sizeof(r.projectImageBuf));
      r.exploreResolutionH = set.value("explorationResolution", r.exploreResolutionH);
      r.vimMode            = set.value("vimMode",       r.vimMode);
      r.showMoveGizmo      = set.value("moveGizmo",     r.showMoveGizmo);
      r.showRotateGizmo    = set.value("rotateGizmo",   r.showRotateGizmo);
      r.autoStepsPerOrbit  = set.value("stepsPerOrbit", r.autoStepsPerOrbit);
    }
    if (d.gridChanged) h.writeGrid(forward ? d.gridAfter : d.gridBefore);

    if (selCloud) { const int i = CloudAt(selCloud); r.selectedIdx = i >= 0 ? -(i + 2) : -1; }
    else if (selObj) r.selectedIdx = ObjAt(selObj);
    else if (const int c = r.SelectedCameraIndex(); c >= (int)r.sceneCameras.size()) r.selectedIdx = -1;
    if (r.secondaryCameraSource >= (int)r.sceneCameras.size()) r.secondaryCameraSource = -1;
    if (lockObj) {
      r.exploreLockObj = ObjAt(lockObj);
      if (r.exploreLockObj >= 0) r.exploreLockName = objects[(size_t)r.exploreLockObj].name;
    }
    if (lockCloud) {
      r.explorePlayCloud = CloudAt(lockCloud);
      if (r.explorePlayCloud >= 0) r.explorePlayCloudName = clouds[(size_t)r.explorePlayCloud]->name;
      else r.ClearReferenceFrame();
    }
    r.hoverIdx = -1; r.ctxMenuIdx = -1;
    r.lastCloudIdx = -99;             // the inspector's copy of the cloud's settings is read again
    r.rtDirty = true;
    ++r.galaxyCardEpoch;              // and every kept picture of a galaxy drawn again
    for (Renderer::FarCache& f : r.farCache) f.dirty = true;
  }

  void Go(int target) {
    if (target < 0 || target >= (int)nodes.size() || !nodes[(size_t)target] || target == cur) return;
    std::vector<int> up;                           // target and what it stands on
    for (int i = target; i >= 0; i = nodes[(size_t)i]->parent) up.push_back(i);
    while (std::find(up.begin(), up.end(), cur) == up.end()) {
      const int p = nodes[(size_t)cur]->parent;
      if (p < 0) return;
      Apply(nodes[(size_t)cur]->d, false);
      nodes[(size_t)p]->next = cur;
      cur = p;
    }
    for (auto it = std::find(up.begin(), up.end(), cur); it != up.begin();) {
      --it;
      Apply(nodes[(size_t)*it]->d, true);
      nodes[(size_t)cur]->next = *it;
      cur = *it;
    }
    scrollToCur = true;
  }

  void Tree();
};

// ─────────────────────────────────────────────────────────────────────────────
EditHistory::EditHistory(Renderer& renderer, std::vector<PhysicsObject>& objects, std::vector<LineObject>& lines,
                         std::vector<std::unique_ptr<CloudObject>>& clouds, GridData& grid,
                         std::vector<UniverseRecord>& records, std::vector<UniBodyEdit>& bodyEdits)
  : im(std::make_unique<Impl>(renderer, objects, lines, clouds, grid, records, bodyEdits, *this)) {
  Reset("Start");
}
EditHistory::~EditHistory() = default;

void EditHistory::Reset(const std::string& label) {
  im->nodes.clear();
  im->nodes.push_back(std::make_unique<Node>());
  im->nodes[0]->label = label;
  im->nodes[0]->at    = std::time(nullptr);
  im->root = im->cur = 0;
  im->goneClouds.clear(); im->goneObjs.clear(); im->recsKept.reset();
  im->base = Snapshot{};
  im->tracking = false;
  im->settle = 10;
  wantSteps = 0; wantNode = -1;
}

void EditHistory::Bury(std::unique_ptr<CloudObject> c) {
  if (!c || !c->editId || c->uniClusterGal >= 0) return;      // never seen by a snapshot: no step can bring it back
  c->clearRecording();
  const Id id = c->editId;
  im->goneClouds[id] = std::move(c);
}
void EditHistory::Bury(PhysicsObject&& o) {
  if (!o.editId) return;
  o.clearRecording();
  const Id id = o.editId;
  im->goneObjs[id] = std::make_unique<PhysicsObject>(std::move(o));
}

bool EditHistory::CanUndo() const { return im->cur != im->root; }
bool EditHistory::CanRedo() const { return im->nodes[(size_t)im->cur]->next >= 0; }
std::string EditHistory::UndoLabel() const { return im->nodes[(size_t)im->cur]->label; }
std::string EditHistory::RedoLabel() const {
  const int n = im->nodes[(size_t)im->cur]->next;
  return n >= 0 ? im->nodes[(size_t)n]->label : std::string();
}

void EditHistory::BeginFrame() {
  Impl& m = *im;
  ImGuiIO& io = ImGui::GetIO();
  if (m.settle > 0) { --m.settle; wantSteps = 0; wantNode = -1; m.r.UiPoked(); return; }

  if (io.KeyCtrl && !io.WantTextInput && !m.r.textEditorCaptured && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
    if (ImGui::IsKeyPressed(ImGuiKey_Z, true)) wantSteps += io.KeyShift ? 1 : -1;
    if (ImGui::IsKeyPressed(ImGuiKey_Y, true)) ++wantSteps;
  }
  if (wantSteps != 0 || wantNode >= 0) {
    const int steps = wantSteps, node = wantNode;
    wantSteps = 0; wantNode = -1;
    if (m.r.IsRecording() || m.r.Landed()) {
      m.note = m.r.Landed() ? "Undo works once you have left the ground" : "No undo while recording";
      m.noteAt = ImGui::GetTime();
      return;
    }
    if (m.tracking) m.Commit();                  // what was being done is a step of its own first
    const int before = m.cur;
    std::string last;
    if (node >= 0) { m.Go(node); if (m.cur != before) last = "Went to: " + m.nodes[(size_t)m.cur]->label; }
    for (int i = steps; i < 0 && CanUndo(); ++i) { last = "Undid: " + UndoLabel(); m.Go(m.nodes[(size_t)m.cur]->parent); }
    for (int i = steps; i > 0 && CanRedo(); --i) { last = "Redid: " + RedoLabel(); m.Go(m.nodes[(size_t)m.cur]->next); }
    if (last.empty() && node < 0) last = steps < 0 ? "Nothing to undo" : "Nothing to redo";
    if (!last.empty()) { m.note = last; m.noteAt = ImGui::GetTime(); }
    return;
  }

  // Flying changes nothing in the scene, and has no time to spare for this.
  const bool poked = m.r.UiPoked() && !(m.r.exploreFlying() && !m.tracking);
  if (poked) {
    if (!m.tracking) { m.base = m.Read(); m.tracking = true; }
    m.quiet = 0;
    return;
  }
  if (!m.tracking) return;
  bool held = false;
  for (int b = 0; b < 3; ++b) held = held || ImGui::IsMouseDown(b);
  if (held) { m.quiet = 0; return; }
  // A couple of frames more, for what an edit sets off a frame later.
  if (++m.quiet >= 3) m.Commit();
}

// ── The panel ────────────────────────────────────────────────────────────────
// One row a step, oldest at the top, each joined to the step it was made from.
// An edit made after going back starts a new column; the old one keeps its own.
void EditHistory::Impl::Tree() {
  const int N = (int)nodes.size();
  std::vector<int> row((size_t)N, -1), col((size_t)N, 0), order;
  for (int i = 0; i < N; ++i) if (nodes[(size_t)i]) { row[(size_t)i] = (int)order.size(); order.push_back(i); }
  std::vector<int> busy{1 << 30};                // per column: the row its line runs to
  for (int i : order) {
    const Node& n = *nodes[(size_t)i];
    if (n.parent < 0) continue;
    const Node& p = *nodes[(size_t)n.parent];
    if (p.kids[0] == i) { col[(size_t)i] = col[(size_t)n.parent]; continue; }
    int last = i;
    while (!nodes[(size_t)last]->kids.empty()) last = nodes[(size_t)last]->kids[0];
    int c = col[(size_t)n.parent] + 1;
    while (c < (int)busy.size() && busy[(size_t)c] >= row[(size_t)n.parent]) ++c;
    while (c >= (int)busy.size()) busy.push_back(-1);
    busy[(size_t)c] = row[(size_t)last];
    col[(size_t)i] = c;
  }
  std::vector<char> onPath((size_t)N, 0);        // where the scene stands now, and how it got there
  for (int i = cur; i >= 0; i = nodes[(size_t)i]->parent) onPath[(size_t)i] = 1;

  const float rowH = ImGui::GetTextLineHeight() + Em(7), colW = Em(14), pad = Em(12);
  const ImVec2 o = ImGui::GetCursorScreenPos();
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImU32 cText = ImGui::GetColorU32(ImGuiCol_Text), cDim = ImGui::GetColorU32(ImGuiCol_TextDisabled),
              cCur  = ImGui::GetColorU32(ImGuiCol_CheckMark);
  auto at = [&](int i) { return ImVec2(o.x + pad + colW * (float)col[(size_t)i], o.y + rowH * ((float)row[(size_t)i] + 0.5f)); };
  const float width = std::max(ImGui::GetContentRegionAvail().x, Em(160));

  for (int i : order) {
    const Node& n = *nodes[(size_t)i];
    ImGui::PushID(i);
    ImGui::SetCursorScreenPos(ImVec2(o.x, o.y + rowH * (float)row[(size_t)i]));
    if (ImGui::Selectable("##step", i == cur, 0, ImVec2(width, rowH))) h.wantNode = i;
    if (ImGui::IsItemHovered() && !n.detail.empty()) ImGui::SetTooltip("%s", n.detail.c_str());
    if (i == cur && scrollToCur) { ImGui::SetScrollHereY(0.6f); scrollToCur = false; }
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    if (ImGui::IsItemVisible()) {
      char when[16] = "";
      if (const std::tm* t = std::localtime(&n.at)) std::strftime(when, sizeof(when), "%H:%M", t);
      const float wx = b.x - ImGui::CalcTextSize(when).x - Em(6), ty = a.y + Em(3.5f);
      const float tx = at(i).x + Em(13);
      dl->AddText(ImVec2(wx, ty), cDim, when);
      dl->PushClipRect(ImVec2(tx, a.y), ImVec2(std::max(wx - Em(6), tx), b.y), true);
      dl->AddText(ImVec2(tx, ty), onPath[(size_t)i] ? cText : cDim, n.label.c_str());
      dl->PopClipRect();
    }
    ImGui::PopID();
  }
  for (int i : order) {
    const int p = nodes[(size_t)i]->parent;
    if (p < 0) continue;
    const ImVec2 a = at(p), b = at(i);
    const ImU32 c = onPath[(size_t)i] ? cText : cDim;
    const float w = onPath[(size_t)i] ? Em(1.8f) : Em(1.2f);
    if (a.x == b.x) { dl->AddLine(a, b, c, w); continue; }
    const float bend = std::min(rowH * 0.8f, b.y - a.y);
    dl->AddBezierCubic(a, ImVec2(a.x, a.y + bend * 0.7f), ImVec2(b.x, a.y + bend * 0.3f), ImVec2(b.x, a.y + bend), c, w);
    dl->AddLine(ImVec2(b.x, a.y + bend), b, c, w);
  }
  for (int i : order) {
    if (i == cur) dl->AddCircleFilled(at(i), Em(5.0f), cCur);
    else          dl->AddCircleFilled(at(i), Em(3.4f), onPath[(size_t)i] ? cText : cDim);
  }
  ImGui::SetCursorScreenPos(ImVec2(o.x, o.y + rowH * (float)order.size()));
  ImGui::Dummy(ImVec2(1, 1));
}

void EditHistory::Draw() {
  Impl& m = *im;
  if (panelOpen && !m.r.exploring()) {
    m.r.DockBesideInspector();
    if (panelFocus) { ImGui::SetNextWindowFocus(); m.scrollToCur = true; }
    panelFocus = false;
    ImGui::SetNextWindowSize(ImVec2(Em(320), Em(420)), ImGuiCond_FirstUseEver);
    if (TabBegin("History", &panelOpen, ImGuiWindowFlags_NoCollapse)) {
      ImGui::BeginDisabled(!CanUndo());
      if (ImGui::Button("Undo##hist")) Undo();
      ImGui::EndDisabled();
      ImGui::SameLine();
      ImGui::BeginDisabled(!CanRedo());
      if (ImGui::Button("Redo##hist")) Redo();
      ImGui::EndDisabled();
      ImGui::SameLine();
      ImGui::TextDisabled("Click a step to go to it.");
      ImGui::BeginChild("##steps", ImVec2(0, 0), true);
      m.Tree();
      ImGui::EndChild();
    }
    ImGui::End();
  }

  const double age = ImGui::GetTime() - m.noteAt;
  if (age < 1.8 && !m.note.empty()) {
    const float  k  = (float)std::clamp((1.8 - age) / 0.4, 0.0, 1.0);
    const ImVec2 ts = ImGui::CalcTextSize(m.note.c_str()), ds = ImGui::GetIO().DisplaySize;
    const ImVec2 p(std::floor((ds.x - ts.x) * 0.5f), std::floor(ds.y * 0.86f));
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    dl->AddRectFilled(ImVec2(p.x - Em(12), p.y - Em(7)), ImVec2(p.x + ts.x + Em(12), p.y + ts.y + Em(7)),
                      ImGui::GetColorU32(ImGuiCol_PopupBg, k), Em(5));
    dl->AddText(p, ImGui::GetColorU32(ImGuiCol_Text, k), m.note.c_str());
  }
}
