// ─────────────────────────────────────────────────────────────────────────────
// Explore search — find anything in the scene and travel to it (exploration).
// ─────────────────────────────────────────────────────────────────────────────
// K (or the box in the top bar) opens it, Esc closes it. Empty, it lists the
// scene the way the hierarchy does; typing narrows it ("Ea" finds Earth),
// prefix matches first, then word starts, then anywhere, nearer first. A filter
// row picks a kind. Arrow keys or the mouse select; Enter or a double-click
// travels.
//
// While something is selected:
//   * the details pane shows its name, a description (placeholder text until
//     objects carry one), a preview of what Travel would show, and Travel;
//   * the maps on the right widen to include it and draw a blinking green line
//     to it (mapFocus*, read by explorationMap.cpp).
//
// Travel is exactly the inspector's Locate. The preview is the scene rendered
// from the pose Locate WOULD produce (ComputeLocatePose), in its own pass from
// main.cpp, at the main view's size so the shared HDR and post-process targets
// never reallocate, for a few frames after the selection changes and then held.
#include "renderer.h"
#include "uiScale.h"
#include "physicsObject.h"
#include "cloudObject.h"
#include "units.h"

#include "imgui.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace {

enum Kind { kGalaxy = 0, kCloud, kHole, kStar, kPlanet, kNebula, kModel };

const char* KindName(int k) {
  switch (k) {
    case kGalaxy: return "Galaxy";
    case kCloud:  return "Cloud";
    case kHole:   return "Black hole";
    case kStar:   return "Star";
    case kPlanet: return "Planet";
    case kNebula: return "Nebula";
    default:      return "Object";
  }
}
const char* KindIcon(int k) {
  switch (k) {
    case kGalaxy: return "[G]";
    case kCloud:  return "[~]";
    case kHole:   return "[O]";
    case kStar:   return "[*]";
    case kPlanet: return "[o]";
    case kNebula: return "[n]";
    default:      return "[m]";
  }
}
int KindOf(const PhysicsObject& o) {
  switch (o.shaderType) {
    case ObjectType::BlackHole: return kHole;
    case ObjectType::Star:      return kStar;
    case ObjectType::Nebula:    return kNebula;
    case ObjectType::FreeModel: return kModel;
    default:                    return kPlanet;
  }
}
// Filter row: 0 all, 1 galaxies (and clouds), 2 black holes, 3 stars, 4 planets (and models), 5 nebulae.
bool Passes(int filter, int kind) {
  switch (filter) {
    case 1:  return kind == kGalaxy || kind == kCloud;
    case 2:  return kind == kHole;
    case 3:  return kind == kStar;
    case 4:  return kind == kPlanet || kind == kModel;
    case 5:  return kind == kNebula;
    default: return true;
  }
}

std::string Lower(const std::string& s) {
  std::string r(s);
  for (char& ch : r) ch = (char)std::tolower((unsigned char)ch);
  return r;
}
// -1 no match, 0 the name starts with it, 1 a word starts with it, 2 anywhere.
int MatchScore(const std::string& nameLower, const std::string& q) {
  if (q.empty()) return 0;
  const size_t at = nameLower.find(q);
  if (at == std::string::npos) return -1;
  if (at == 0) return 0;
  for (size_t p = nameLower.find(q); p != std::string::npos; p = nameLower.find(q, p + 1))
    if (p > 0 && !std::isalnum((unsigned char)nameLower[p - 1])) return 1;
  return 2;
}

double Len(const dvec3& v) { return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z); }

}  // namespace

void Renderer::OpenExploreSearch() {
  exploreSearchOpen = true;
  exploreSearchWantFocus = true;
}

// Every way out goes through here — Travel, Esc, the top-bar box, leaving
// exploration — so the next search always starts empty.
void Renderer::CloseExploreSearch() {
  exploreSearchOpen = false;
  exploreQuery[0] = '\0';
  mapFocusActive = false;
  explorePreviewFrames = 0;
}

bool Renderer::ExploreTarget(std::vector<PhysicsObject>& physicsObjects,
                             std::vector<std::unique_ptr<CloudObject>>& clouds,
                             int obj, int cloud, dvec3& origin, dvec3& offset, float& effR) {
  if (obj >= 0 && obj < (int)physicsObjects.size()) {
    // Same framing as the inspector's Locate.
    PhysicsObject& o = physicsObjects[obj];
    effR = o.renderRadius() * activeSizeExag();
    if (o.shaderType == ObjectType::BlackHole)
      effR = std::max(effR, o.schwarzschildRadius * 2.6f);   // shadow size
    origin = o.data.position;
    offset = o.localOffset;
    return true;
  }
  if (cloud >= 0 && cloud < (int)clouds.size() && clouds[cloud]) {
    dvec3 center; double radius = 1.0;
    clouds[cloud]->boundsEstimate(center, radius);
    origin = center;
    offset = dvec3{0.0, 0.0, 0.0};
    effR = (float)radius;
    return true;
  }
  return false;
}

// A trip's framing radius (it stops 5.7 of these out). A galaxy's bounds are
// its chunks' box, well past its stars, and 5.7 of those left it a distant
// picture (a card, past 4 of its radii): framed by its own radius instead, it
// stops 2.8 radii out, with the disc filling the view, drawn live.
static float TripRadius(const std::vector<std::unique_ptr<CloudObject>>& clouds, int cloud, float effR) {
  if (cloud < 0 || cloud >= (int)clouds.size() || !clouds[(size_t)cloud]) return effR;
  const RenderedObject& ro = clouds[(size_t)cloud]->renderedObject;
  if (!ro.isGalaxy || !(ro.galaxyDesc.radius > 0.0f)) return effR;
  return (float)(2.8 / 5.7) * ro.galaxyDesc.radius;
}

// ── Travel to the highlighted object ──
// Rotations as quaternions (w, x, y, z) so the turn toward the target is one
// smooth arc whatever the camera's roll was.
static void MatToQuat(const float m[9], double q[4]) {
  const double tr = (double)m[0] + m[4] + m[8];
  if (tr > 0.0) {
    const double s = std::sqrt(tr + 1.0) * 2.0;
    q[0] = 0.25 * s; q[1] = (m[7] - m[5]) / s; q[2] = (m[2] - m[6]) / s; q[3] = (m[3] - m[1]) / s;
  } else if (m[0] > m[4] && m[0] > m[8]) {
    const double s = std::sqrt(1.0 + m[0] - m[4] - m[8]) * 2.0;
    q[0] = (m[7] - m[5]) / s; q[1] = 0.25 * s; q[2] = (m[1] + m[3]) / s; q[3] = (m[2] + m[6]) / s;
  } else if (m[4] > m[8]) {
    const double s = std::sqrt(1.0 + m[4] - m[0] - m[8]) * 2.0;
    q[0] = (m[2] - m[6]) / s; q[1] = (m[1] + m[3]) / s; q[2] = 0.25 * s; q[3] = (m[5] + m[7]) / s;
  } else {
    const double s = std::sqrt(1.0 + m[8] - m[0] - m[4]) * 2.0;
    q[0] = (m[3] - m[1]) / s; q[1] = (m[2] + m[6]) / s; q[2] = (m[5] + m[7]) / s; q[3] = 0.25 * s;
  }
}
static void QuatToMat(const double q[4], float m[9]) {
  const double w = q[0], x = q[1], y = q[2], z = q[3];
  m[0] = (float)(1 - 2*(y*y + z*z)); m[1] = (float)(2*(x*y - w*z));     m[2] = (float)(2*(x*z + w*y));
  m[3] = (float)(2*(x*y + w*z));     m[4] = (float)(1 - 2*(x*x + z*z)); m[5] = (float)(2*(y*z - w*x));
  m[6] = (float)(2*(x*z - w*y));     m[7] = (float)(2*(y*z + w*x));     m[8] = (float)(1 - 2*(x*x + y*y));
}

// Arrived somewhere: show what it is — a body or a galaxy. Something with no
// description still gets a line ("Unknown"), which is drawn where this is read.
void Renderer::ShowArrivalDescription(std::vector<PhysicsObject>& physicsObjects,
                                      std::vector<std::unique_ptr<CloudObject>>& clouds, int obj, int cloud) {
  exploreDescObj = exploreDescCloud = -1;
  if (obj >= 0 && obj < (int)physicsObjects.size()) {
    exploreDescObj  = obj;
    exploreDescName = physicsObjects[(size_t)obj].name;
  } else if (cloud >= 0 && cloud < (int)clouds.size() && clouds[(size_t)cloud]) {
    exploreDescCloud = cloud;
    exploreDescName  = clouds[(size_t)cloud]->name;
  } else return;
  exploreDescAt = ImGui::GetTime();
}

// ── Play from a body's point of view ──
// A simulated body, or a generated one: those ride their orbits by the clock.
static double PlayPeriod(const PhysicsObject& o) {
  if (o.inertSlot()) return 0.0;
  if (o.isUniverseSlot()) return o.uniPaceYears;
  return o.simulatePhysics ? o.dynT : 0.0;
}
static bool CanPlayFrom(const PhysicsObject& o) { return PlayPeriod(o) > 0.0; }

// One turn of a galaxy at the radius most of its stars are at; 0 = nothing to play.
static double CloudPlayPeriod(const CloudObject& c) {
  if (c.uniRecord >= 0 && c.uniIndex < 0) return 0.0;                  // a cluster inside a galaxy
  const RenderedObject& ro = c.renderedObject;
  double r = 0.0, v = 0.0;
  if (ro.isGalaxy && ro.galaxyDesc.radius > 0.0f) {
    r = 0.4 * (double)ro.galaxyDesc.radius;
    v = (double)RenderedObject::HaloVCirc(ro.galaxyDesc.shape.vFlat, ro.galaxyDesc.shape.rCoreFrac * ro.galaxyDesc.radius, (float)r);
  } else if (c.simulatePhysics && c.dynT > 0.0) {
    return c.dynT;
  } else if (c.simulatePhysics && ro.haloVFlat > 0.0f && ro.rmsRadius() > 0.0f) {
    r = (double)ro.rmsRadius();
    v = (double)RenderedObject::HaloVCirc(ro.haloVFlat, ro.haloRCore, (float)r);
  }
  return (r > 0.0 && v > 0.0) ? 6.283185307179586 * r / v : 0.0;
}

void Renderer::SetExplorePlayCloud(std::vector<PhysicsObject>& physicsObjects,
                                   std::vector<std::unique_ptr<CloudObject>>& clouds, int cloud) {
  const bool ok = cloud >= 0 && cloud < (int)clouds.size() && clouds[(size_t)cloud] && CloudPlayPeriod(*clouds[(size_t)cloud]) > 0.0;
  if (!ok) { explorePlayCloud = -1; return; }
  if (cloud == explorePlayCloud && clouds[(size_t)cloud]->name == explorePlayCloudName) return;
  explorePlayCloud = cloud;
  explorePlayCloudName = clouds[(size_t)cloud]->name;
  galaxyPlayable = true;
  exploreLockHasLast = false;
  // One turn in about a minute: slow enough to follow, quick enough to see it wind.
  double rate = CloudPlayPeriod(*clouds[(size_t)cloud]) * 3.15576e7 / 60.0;
  rate = 3600.0 * std::exp2(std::round(std::log2(std::max(rate, 1e-9) / 3600.0)));
  paused = true; playingForward = true;
  SetExploreRate(physicsObjects, clouds, rate);
  explorePlayHintAt = ImGui::GetTime();
}

bool Renderer::SetExploreLock(std::vector<PhysicsObject>& physicsObjects,
                              std::vector<std::unique_ptr<CloudObject>>& clouds, int obj, bool keepPace) {
  // Something that cannot play (a nebula, a lone star) leaves the lock where it was.
  if (obj < 0 || obj >= (int)physicsObjects.size() || !CanPlayFrom(physicsObjects[(size_t)obj])) return false;
  const PhysicsObject& o = physicsObjects[(size_t)obj];
  if (obj == exploreLockObj && o.name == exploreLockName) return true;      // same body: keep the frames
  exploreLockObj = obj;
  exploreLockName = o.name;
  // From where it is now: p can start playing on this same frame, and the first
  // step must carry the camera too, or the body leaves you a whole step behind.
  exploreLockLast = o.data.position; exploreLockLastOff = o.localOffset;
  exploreLockHasLast = true;
  frameSeenStep = o.getTimeframe(); frameSeenClock = simClockYears;
  exploreGalaxyView = false;
  if (keepPace) return true;
  // The pace for this body: a twentieth of the Auto step for its orbit, or one
  // turn about its axis in 24 seconds if that is slower (an hour a second on
  // Earth). Then onto the hour's ladder of doublings, which the arrows walk.
  const double kYear = 3.15576e7;
  double rate = PlayPeriod(o) / (double)std::max(autoStepsPerOrbit, 10) * 60.0 * kYear / 20.0;
  // (A star with no day length of its own is given the Sun's, or its pace would
  // be that of its way round the galaxy.)
  const double dayH = o.rotationPeriodH != 0.0f ? std::fabs((double)o.rotationPeriodH) : o.shaderType == ObjectType::Star ? 609.12 : 0.0;
  if (dayH > 0.0) rate = std::min(rate, dayH * 3600.0 / 24.0);
  // Nothing near it may jump: a body closing on it goes at most a twentieth of
  // the way in a step (an asteroid on its way in at 15 km/s, at the Moon's pace
  // of hours a step, went tens of thousands of km a step and was simply gone).
  double cap = 1e300;
  const double oR = (double)o.renderedObject.sphereRadius();
  for (const PhysicsObject& b : physicsObjects) {
    if (&b == &o || !b.simulatePhysics || b.inertSlot() || b.renderedObject.inert) continue;
    const dvec3 r = b.data.position - o.data.position, v = b.data.velocity - o.data.velocity;
    const double dl = std::sqrt(r.x * r.x + r.y * r.y + r.z * r.z);
    const double gap = dl - oR - (double)b.renderedObject.sphereRadius();
    if (dl <= 0.0 || gap > 30.0 * oR) continue;
    const double vc = -(r.x * v.x + r.y * v.y + r.z * v.z) / dl;       // AU a year, closing
    if (vc > 0.0) cap = std::min(cap, 0.05 * std::max(gap, 0.0) / vc * kYear * 60.0);
  }
  rate = std::min(rate, cap);
  const double lg = std::log2(std::max(rate, 1e-9) / 3600.0);
  rate = 3600.0 * std::exp2(rate < cap * 0.999 ? std::round(lg) : std::floor(lg));   // never rounded up past the cap
  paused = true; playingForward = true;
  SetExploreRate(physicsObjects, clouds, rate);
  explorePlayHintAt = ImGui::GetTime();
  return true;
}

// The step that gives a pace, at one step a frame.
static float StepForRate(double rate) { return (float)(rate / 60.0 / 3.15576e7 / units::kDtYears); }

void Renderer::SetExploreRate(std::vector<PhysicsObject>& physicsObjects,
                              std::vector<std::unique_ptr<CloudObject>>& clouds, double rate) {
  rate = std::clamp(rate, kExploreRateMin, std::max(kExploreRateMax, exploreRate));      // the editor can be past it
  const float step = StepForRate(rate);
  exploreRate = rate;
  if (step == simSpeed && playbackSpeed == minPlaybackSpeed()) return;
  // One step a frame: every step shown is what makes an orbit read as motion.
  playbackSpeed = minPlaybackSpeed();
  if (step == simSpeed) return;
  simSpeed = step;
  pendingSimSpeed = simSpeed;
  // A new step makes the recorded frames meaningless, so they go — but the
  // world stays where it is. (The editor's reset rewinds every body to where
  // the recording began, which here would pull the scene out from under you.)
  ForgetRecording(physicsObjects, clouds);
}

void Renderer::StepExplorePlay(std::vector<PhysicsObject>& physicsObjects,
                               std::vector<std::unique_ptr<CloudObject>>& clouds) {
  const int req = explorePlayRequest;
  explorePlayRequest = 0;
  exploreCanPlay = false;
  if (!exploring()) return;
  // The pace shown is the pace there is, whoever set it.
  if (simSpeed != StepForRate(exploreRate) || playbackSpeed != minPlaybackSpeed())
    exploreRate = (double)simSpeed * units::kDtYears * 3.15576e7 * 60.0 * (double)kBaseFramesPerTick * (double)playbackSpeed;
  // On the ground, play is from the world you stand on.
  const bool onGround = landed && landObj >= 0 && landObj < (int)physicsObjects.size() &&
                        CanPlayFrom(physicsObjects[(size_t)landObj]);
  if (onGround) exploreGalaxyView = false;
  // The arrows.
  auto paceKeys = [&]() {
    if (exploreRateRequest != 0 && exploreFlying()) {
      SetExploreRate(physicsObjects, clouds, exploreRate * (exploreRateRequest > 0 ? 2.0 : 0.5));
      explorePlayHintAt = ImGui::GetTime();
    }
    exploreRateRequest = 0;
  };
  // p plays on the way it was playing, P turns it round and plays.
  auto playKeys = [&]() {
    if (req == 1) paused = !paused;
    else if (req == 3) {                                // l turns it round and leaves it playing or paused; before the first frame there is nothing
      if (!playingForward || timelinePlayhead > 0 || simFrameSeen > 0) playingForward = !playingForward;
    }
    else { playingForward = !playingForward; paused = false; }
    explorePlayHintAt = ImGui::GetTime();
  };
  // A universe galaxy that was given real stars to play: back to its cheap form
  // (it keeps the shape it reached) once play is about something else.
  auto handBack = [&](int keep) {
    if (explorePromotedCloud >= 0 && explorePromotedCloud != keep) {
      if (explorePromotedCloud < (int)clouds.size() && clouds[(size_t)explorePromotedCloud])
        clouds[(size_t)explorePromotedCloud]->simulatePhysics = false;
      explorePromotedCloud = -1;
    }
  };
  CloudObject* pc = nullptr;
  if (FrameCloud() >= 0) {
    pc = (explorePlayCloud < (int)clouds.size()) ? clouds[(size_t)explorePlayCloud].get() : nullptr;
    if (!pc || pc->name != explorePlayCloudName) {
      explorePlayCloud = -1; paused = true; exploreRateRequest = 0;
      handBack(-1);
      return;
    }
    galaxyPlayable = CloudPlayPeriod(*pc) > 0.0;       // else the rest of the scene plays, seen from it
  }
  if (pc && galaxyPlayable) {
    // Seen from outside, a galaxy is what plays: that galaxy alone.
    exploreCanPlay = true;
    paceKeys();
    if (req != 0 && exploreFlying() && !exploreTripActive()) {
      playKeys();
      if (!paused) handBack(explorePlayCloud);
    }
    if (!paused && !pc->simulatePhysics) { pc->simulatePhysics = true; explorePromotedCloud = explorePlayCloud; }      // (or the editor was already playing)
    // Every star's place is recorded each step: left alone a galaxy fills the
    // disk at tens of MB a second. Drop the recording now and then; the galaxy
    // stays exactly as it is.
    if (!paused && playingForward && pc->timeframe > 1800 && cameraKeyframes.empty()) ForgetRecording(physicsObjects, clouds);
    return;
  }
  handBack(-1);

  // The locked body is gone.
  if (exploreLockObj >= 0 &&
      (exploreLockObj >= (int)physicsObjects.size() ||
       physicsObjects[(size_t)exploreLockObj].name != exploreLockName ||
       physicsObjects[(size_t)exploreLockObj].inertSlot())) {
    exploreLockObj = -1;
    paused = true;
  }
  // Nothing locked (a project just loaded, say): the nearest simulated body
  // is what p would lock. By distance to its surface, so beside a moon it is
  // the moon and not its planet.
  // Camera keys were placed at the project's own step: they keep it.
  const bool keepPace = exploreKeepPace || !cameraKeyframes.empty();
  int cand = onGround ? landObj : exploreLockObj;
  if (cand < 0 && !exploreGalaxyView) {
    // At a pace brought from the editor, not a body that would whirl you round
    // with it: the nearest whose turn is more than a few frames long.
    const double frameYears = units::kDtYears * (double)simSpeed * (double)kBaseFramesPerTick * (double)playbackSpeed;
    double best = 1e300;
    for (int i = 0; i < (int)physicsObjects.size(); ++i) {
      const PhysicsObject& o = physicsObjects[(size_t)i];
      if (!CanPlayFrom(o) || (keepPace && PlayPeriod(o) < 100.0 * frameYears)) continue;
      const dvec3 rel = CameraRelative(o.renderedObject.coordinates, o.renderedObject.localOffset);
      const double d = std::sqrt(rel.x * rel.x + rel.y * rel.y + rel.z * rel.z)
                     - (double)o.renderedObject.sphereRadius();
      if (d > 2.0e5) continue;                          // further than any system reaches: not where you are
      if (d < best) { best = d; cand = i; }
    }
  }
  // With no body to play from, the scene itself plays, as in the editor.
  exploreCanPlay = (cand >= 0 && CanPlayFrom(physicsObjects[(size_t)cand])) || simAny || !cameraKeyframes.empty();
  // Nothing locked yet: lock the nearest now, so p only ever plays and pauses.
  // In a world just loaded that sets the pace, the body's own.
  if (exploreLockObj < 0 && cand >= 0 && (paused || keepPace) && !exploreTripActive() && !LaunchBusy())
    SetExploreLock(physicsObjects, clouds, cand, keepPace);

  if (exploreCanPlay) paceKeys(); else exploreRateRequest = 0;
  if (req != 0 && exploreCanPlay && exploreFlying() && !exploreTripActive()) {
    if (paused && cand >= 0 && (exploreLockObj < 0 || (onGround && exploreLockObj != cand)))
      SetExploreLock(physicsObjects, clouds, cand, keepPace);
    playKeys();
  }
}

// What steps this frame. Play is about ONE thing: the system of the body it is
// locked to, or the galaxy being taken in. Everything else waits.
void Renderer::UpdatePlayHolds(std::vector<PhysicsObject>& physicsObjects,
                               std::vector<std::unique_ptr<CloudObject>>& clouds) {
  playHoldClouds = false; playOnlyCloud = nullptr;
  if (!exploring() && explorePromotedCloud >= 0) {
    // Back in the editor: a galaxy that was only simulating for take-in play stops.
    if (explorePromotedCloud < (int)clouds.size() && clouds[(size_t)explorePromotedCloud])
      clouds[(size_t)explorePromotedCloud]->simulatePhysics = false;
    explorePromotedCloud = -1;
  }
  if (ExploreGalaxyPlay() && explorePlayCloud < (int)clouds.size() && clouds[(size_t)explorePlayCloud]) {
    // Bodies inside this galaxy go with it; a generated system does not (it is
    // not carried by the galaxy's stars), and nothing further away moves.
    const CloudObject& pc = *clouds[(size_t)explorePlayCloud];
    playOnlyCloud = &pc;
    const RenderedObject& gro = pc.renderedObject;
    const double reach = 1.5 * (gro.isGalaxy && gro.galaxyDesc.radius > 0.0f ? (double)gro.galaxyDesc.radius : 3.0 * (double)gro.rmsRadius());
    for (PhysicsObject& o : physicsObjects) {
      const double dx = o.data.position.x - pc.position.x, dy = o.data.position.y - pc.position.y, dz = o.data.position.z - pc.position.z;
      o.playHold = o.isUniverseSlot() || dx * dx + dy * dy + dz * dz > reach * reach;
    }
    return;
  }
  long long active = 0;
  bool holdOwn = false;
  if (exploring() && exploreLockObj >= 0) {
    if (exploreLockObj < (int)physicsObjects.size()) active = physicsObjects[(size_t)exploreLockObj].physGroup();
    holdOwn = active != 0;
  } else {
    // The editor, or nothing to play from: the user's own bodies always, and of the generated systems the
    // selected one, else the one the camera is nearest.
    // (First the one the camera goes along with.)
    const int sel = SelectedObjectIndex();
    if (exploreLockObj >= 0 && exploreLockObj < (int)physicsObjects.size() && physicsObjects[(size_t)exploreLockObj].physGroup() != 0)
      active = physicsObjects[(size_t)exploreLockObj].physGroup();
    else if (sel >= 0 && sel < (int)physicsObjects.size() && physicsObjects[(size_t)sel].physGroup() != 0)
      active = physicsObjects[(size_t)sel].physGroup();
    else {
      double best = 1e300;
      for (const PhysicsObject& o : physicsObjects) {
        if (o.inertSlot() || o.physGroup() == 0 || !o.simulatePhysics) continue;
        const dvec3 rel = CameraRelative(o.renderedObject.coordinates, o.renderedObject.localOffset);
        const double d = rel.x * rel.x + rel.y * rel.y + rel.z * rel.z;
        if (d < best) { best = d; active = o.physGroup(); }
      }
    }
  }
  for (PhysicsObject& o : physicsObjects) {
    const long long g = o.physGroup();
    o.playHold = (g == 0) ? holdOwn : (g != active);
  }
  playHoldClouds = holdOwn;
}

// The camera's travel over the shutter time, in view space, for the star
// streaks (cloudVert). From where the camera actually went this frame, so it
// covers free flight and trips alike. One frame's jump (a search jump, b) is
// not travel: the shorter of this frame's and last frame's is used.
void Renderer::UpdateStarStreak() {
  const float dt = ImGui::GetIO().DeltaTime;
  double d[3];
  for (int i = 0; i < 3; ++i)
    d[i] = (gCamAnchor[i] - streakLastAnchor[i]) - (cameraTranslate[i] - streakLastTranslate[i]);
  const bool had = streakHasLast;
  gStreakView[0] = gStreakView[1] = gStreakView[2] = 0.0f;
  const double len = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
  const double prevLen = streakLastLen;
  streakLastLen = (dt > 0.0f) ? len / (double)dt : 0.0;
  // The travel that counts, AU a second, eased: streaks grow as you get going
  // and die away as you stop instead of switching with the first step.
  double want[3] = {0.0, 0.0, 0.0};
  if (had && exploring() && !landed && !frameCamKeyed && starStreak > 0.0f && dt > 0.0f && len > 0.0) {
    const double k = std::min(streakLastLen, prevLen) / len;
    for (int i = 0; i < 3; ++i) want[i] = d[i] * k;
  }
  const double ease = (dt > 0.0f) ? 1.0 - std::exp(-(double)dt / 0.45) : 1.0;
  for (int i = 0; i < 3; ++i) streakVel[i] += (want[i] - streakVel[i]) * ease;
  // Only the build-up is eased. Slowing down, the streaks follow the real speed
  // at once: a trip between galaxies arrives a million times faster than
  // anything near it could be passed, and an eased fall from there left the
  // whole galaxy streaked for seconds after you had stopped.
  {
    const double w2 = want[0] * want[0] + want[1] * want[1] + want[2] * want[2];
    const double s2 = streakVel[0] * streakVel[0] + streakVel[1] * streakVel[1] + streakVel[2] * streakVel[2];
    if (s2 > w2) for (int i = 0; i < 3; ++i) streakVel[i] = want[i];
  }
  if (!exploring() || starStreak <= 0.0f) { streakVel[0] = streakVel[1] = streakVel[2] = 0.0; return; }
  for (int r = 0; r < 3; ++r)
    gStreakView[r] = (float)((gViewRotD[r * 3] * streakVel[0] + gViewRotD[r * 3 + 1] * streakVel[1] + gViewRotD[r * 3 + 2] * streakVel[2]) * (double)starStreak);
}

// Where the camera ended up this frame, once everything that carries it (the
// body it is locked to, a landing) has had its turn. The streak is measured
// from here to where your own flying takes it next frame, so being carried by
// a world in play is not travel: you are not passing anything.
void Renderer::NoteStreakCamera() {
  for (int i = 0; i < 3; ++i) { streakLastAnchor[i] = gCamAnchor[i]; streakLastTranslate[i] = cameraTranslate[i]; }
  streakHasLast = true;
}

// Carry the camera along with the reference frame. Called once every body has
// been stepped and before any is drawn (main.cpp), so nothing is a frame behind.
void Renderer::ApplyExploreLock(std::vector<PhysicsObject>& physicsObjects,
                                std::vector<std::unique_ptr<CloudObject>>& clouds) {
  // In the editor a thing can also be put somewhere by hand, and then it is
  // moving away from you: only what time did to it carries the camera.
  auto byTime = [&](unsigned int step, int sel) {
    const bool t = !paused || step != frameSeenStep || simClockYears != frameSeenClock || playheadMoved;
    return exploring() || (t && !(gizmoDragging && selectedIdx == sel));
  };
  auto carry = [&](const dvec3& d) {
    if (d.x == 0.0 && d.y == 0.0 && d.z == 0.0) return;
    // position = anchor - translate, so moving the camera by +d is translate -= d.
    cameraTranslate[0] -= d.x; cameraTranslate[1] -= d.y; cameraTranslate[2] -= d.z;
    if (!exploring()) invalidateZoomAnchor();
  };
  if (const int ci = FrameCloud(); ci >= 0) {
    if (ci >= (int)clouds.size() || !clouds[(size_t)ci] || clouds[(size_t)ci]->name != explorePlayCloudName) {
      if (!exploring()) ClearReferenceFrame();                                 // (StepExplorePlay drops it)
      return;
    }
    const CloudObject& c = *clouds[(size_t)ci];
    const unsigned int step = c.getTimeframe();
    if (!exploreLockHasLast) frameCloudDrift = dvec3{0.0, 0.0, 0.0};
    else if (!frameCamKeyed && byTime(step, -(ci + 2))) {
      dvec3 d = c.position - frameCloudLast;
      // A cloud whose particles are stepped keeps its origin while they drift
      // away from it together, which they do when another cloud pulls on it.
      int sims = 0;
      for (const auto& k : clouds) if (k && k->simulatePhysics) ++sims;
      dvec3 slide{0.0, 0.0, 0.0};
      if (step == 0) slide = frameCloudDrift * -1.0;                           // put back where the recording began
      else if (sims > 1 && c.simulatePhysics && !c.dynRigid && !c.dynStill)
        slide = c.dynComVel * (((double)step - (double)frameSeenStep) * simClockStep);
      frameCloudDrift += slide;
      carry(d + slide);
    }
    frameCloudLast = c.position; frameSeenStep = step; frameSeenClock = simClockYears;
    exploreLockHasLast = true;
    return;
  }
  if (exploreLockObj < 0) return;
  const bool there = exploreLockObj < (int)physicsObjects.size() && physicsObjects[(size_t)exploreLockObj].name == exploreLockName &&
                     !physicsObjects[(size_t)exploreLockObj].inertSlot();
  if (!there) { if (!exploring()) exploreLockObj = -1; return; }               // (StepExplorePlay drops it)
  const PhysicsObject& o = physicsObjects[(size_t)exploreLockObj];
  if (exploreLockHasLast && !frameCamKeyed && byTime(o.getTimeframe(), exploreLockObj))
    // The big part first, then the place inside it: their sum loses the motion far out.
    carry(dvec3{ (o.data.position.x - exploreLockLast.x) + (o.localOffset.x - exploreLockLastOff.x),
                 (o.data.position.y - exploreLockLast.y) + (o.localOffset.y - exploreLockLastOff.y),
                 (o.data.position.z - exploreLockLast.z) + (o.localOffset.z - exploreLockLastOff.z) });
  exploreLockLast = o.data.position; exploreLockLastOff = o.localOffset;
  frameSeenStep = o.getTimeframe(); frameSeenClock = simClockYears;
  exploreLockHasLast = true;
}

void Renderer::SetReferenceFrame(std::vector<PhysicsObject>& physicsObjects,
                                 std::vector<std::unique_ptr<CloudObject>>& clouds, int sel, bool on) {
  if (!on) { if (IsFrame(sel)) ClearReferenceFrame(); return; }
  const int ci = -(sel + 2);
  if (sel >= 0 && sel < (int)physicsObjects.size() && !physicsObjects[(size_t)sel].inertSlot()) {
    ClearReferenceFrame();
    exploreLockObj = sel; exploreLockName = physicsObjects[(size_t)sel].name;
  } else if (sel <= -2 && ci < (int)clouds.size() && clouds[(size_t)ci]) {
    ClearReferenceFrame();
    exploreGalaxyView = true; explorePlayCloud = ci; explorePlayCloudName = clouds[(size_t)ci]->name;
  } else return;
  exploreLockHasLast = false;                     // from where it is on the next frame
}

void Renderer::FrameListErased(bool cloud, int index) {
  int& f = cloud ? explorePlayCloud : exploreLockObj;
  if (f == index) { if (!cloud || exploreGalaxyView) ClearReferenceFrame(); else f = -1; }
  else if (f > index) --f;
}

Renderer::TravelPose Renderer::CaptureTravelPose() const {
  TravelPose p;
  p.valid = true;
  for (int i = 0; i < 3; ++i) { p.anchor[i] = gCamAnchor[i]; p.translate[i] = cameraTranslate[i]; }
  for (int i = 0; i < 9; ++i) p.rot[i] = camMatrix[i];
  p.zoom  = zoom;
  p.scale = (focusDistance > 0.0f) ? (double)focusDistance : 1.0;
  p.lockObj  = exploreLockObj;
  p.lockName = exploreLockName;
  p.galaxyView = exploreGalaxyView;
  p.playCloud = explorePlayCloud; p.playCloudName = explorePlayCloudName;
  return p;
}

void Renderer::ApplyTravelPose(const TravelPose& p) {
  for (int i = 0; i < 3; ++i) { gCamAnchor[i] = p.anchor[i]; cameraTranslate[i] = p.translate[i]; }
  for (int i = 0; i < 9; ++i) { camMatrix[i] = p.rot[i]; gViewRotD[i] = (double)p.rot[i]; }
  syncEulerFromMatrix();
  zoom = p.zoom;
  rtDirty = true;
  invalidateZoomAnchor();
}

// The trip is a straight line from where you are to the pose Locate would give,
// with the DISTANCE eased in log space: one motion has to cover 1e15 AU down to
// a planet's surface, and only a constant rate per decade shows both the launch
// and the arrival. The camera is re-anchored on the target every frame, so the
// approach is exact at any distance (see "Large-world coordinates").
void Renderer::StepExploreTravel(std::vector<PhysicsObject>& physicsObjects,
                                 std::vector<std::unique_ptr<CloudObject>>& clouds) {
  // A Travel to a body that was not loaded starts when the pool has made it.
  if (uniPinTravel) {
    int found = -1;
    for (int i = 0; i < (int)physicsObjects.size(); ++i) {
      const PhysicsObject& o = physicsObjects[(size_t)i];
      if (o.isUniverseSlot() && o.uniActive && o.uniRecord == uniPin.rec && o.uniGalaxy == uniPin.gal && o.uniContent == uniPin.key) { found = i; break; }
    }
    if (found >= 0) { travelPendObj = found; travelPendCloud = -1; exploreTravelRequest = 1; uniPinTravel = false; }
    else if (++uniPinWait > 240 || !paused) uniPinTravel = false;
  }
  // No travelling while the simulation plays: pause first.
  int req = paused ? exploreTravelRequest : 0;
  exploreTravelRequest = 0;
  int backReq = paused ? exploreBackRequest : 0;
  exploreBackRequest = 0;
  // With nothing to go to, the key does nothing. It used to be taken as a
  // trip all the same as far as the ground went: from a landing, Enter or t
  // with nothing highlighted took off and went nowhere.
  if (req != 0 && travelPendObj < 0 && travelPendCloud < 0 && !aimPinned && exploreFocusObj < 0 && exploreFocusCloud < 0) req = 0;
  if (backReq != 0 && travelBackStack.empty()) backReq = 0;
  // Enter with a trip under way: it arrives now (the next step lands exactly).
  if (exploreSkipRequest != 0) {
    exploreSkipRequest = 0;
    if (travelBackActive)    travelBackT = 1.0;
    if (exploreTravelActive) travelT = 1.0;
  }
  if (!paused) travelPendObj = travelPendCloud = -1;
  landTakeoff.valid = false;
  if (landed && (req != 0 || backReq != 0)) {
    if (req != 0) landTakeoff = CaptureLandMemo(physicsObjects);
    LeaveLanding(physicsObjects, true);   // take off, then go
  }
  if (req != 0 || backReq != 0) { if (landDescentActive || landAscentActive) std::cerr << "[land] flight dropped: travel " << req << " back " << backReq << "\n"; landDescentActive = landAscentActive = false; }
  if (!exploreFlying()) {
    exploreTravelActive = travelBackActive = false;
    travelPendObj = travelPendCloud = -1;
    return;
  }

  // ── Travel back ──
  // There is no target to ease around on the way back, only a point in space,
  // so the distance is eased from BOTH ends: speed builds from the scale of the
  // place you are leaving and falls to the scale of the place you land.
  if (backReq != 0 && !travelBackStack.empty()) {
    exploreKeepPace = false;
    const TravelPose dest = travelBackStack.back();   // the latest place left; the one before it is next
    travelBackStack.pop_back();
    // Going back also goes back to what was locked there, not what you flew to.
    // If that body is gone, or nothing was locked, there is no lock (p then
    // picks the nearest). Frames are cleared only if the lock really changes.
    if (dest.lockObj >= 0 && dest.lockObj < (int)physicsObjects.size() &&
        physicsObjects[(size_t)dest.lockObj].name == dest.lockName)
      SetExploreLock(physicsObjects, clouds, dest.lockObj);
    else if (dest.lockObj < 0)
      exploreLockObj = -1;
    exploreGalaxyView = dest.galaxyView;
    if (exploreGalaxyView)
      SetExplorePlayCloud(physicsObjects, clouds,
                          (dest.playCloud >= 0 && dest.playCloud < (int)clouds.size() && clouds[(size_t)dest.playCloud] &&
                           clouds[(size_t)dest.playCloud]->name == dest.playCloudName) ? dest.playCloud : -1);
    exploreTravelActive = false;
    if (backReq == 2) {
      travelBackActive = false;
      ApplyTravelPose(dest);
      RestoreLanding(physicsObjects, dest.land);
      travelBackHintAt = ImGui::GetTime();
      return;
    }
    travelBackFrom = CaptureTravelPose();
    travelBackTo   = dest;
    travelBackT = 0.0; travelBackHeld = 0.0;
    travelBackActive = true;
    invalidateZoomAnchor();
  }
  if (travelBackActive && req == 0) {
    const TravelPose& A = travelBackFrom;
    const TravelPose& B = travelBackTo;
    const double dt = (double)ImGui::GetIO().DeltaTime;
    if (exploreLodBehind > 0.05f && travelBackHeld < 2.0) travelBackHeld += dt;
    else travelBackT += dt / std::max((double)travelSeconds, 0.1);
    const double t = std::min(travelBackT, 1.0);
    const double e = t * t * t * (t * (6.0 * t - 15.0) + 10.0);

    // From -> to, anchors differenced first (position = anchor - translate).
    const dvec3 D{ (B.anchor[0] - A.anchor[0]) - (B.translate[0] - A.translate[0]),
                   (B.anchor[1] - A.anchor[1]) - (B.translate[1] - A.translate[1]),
                   (B.anchor[2] - A.anchor[2]) - (B.translate[2] - A.translate[2]) };
    const double L = getLength(D);
    auto half = [&](double x, double scale) {         // 0..1 -> 0..L/2, geometric from `scale`
      const double h = (0.5 * L) / std::max(scale, 1e-12);
      if (!(h > 1.0001)) return 0.5 * L * x;
      return 0.5 * L * (std::pow(h, x) - 1.0) / (h - 1.0);
    };
    double f = 1.0;                                   // fraction of the way there
    if (L > 0.0) f = (e < 0.5) ? half(2.0 * e, A.scale) / L
                               : 1.0 - half(2.0 * (1.0 - e), B.scale) / L;
    // Each half is written against its own end, so the small numbers near the
    // start and near the landing are never added to the whole distance.
    if (f < 0.5) for (int i = 0; i < 3; ++i) {
      gCamAnchor[i] = A.anchor[i];
      cameraTranslate[i] = A.translate[i] - (i == 0 ? D.x : i == 1 ? D.y : D.z) * f;
    } else for (int i = 0; i < 3; ++i) {
      gCamAnchor[i] = B.anchor[i];
      cameraTranslate[i] = B.translate[i] + (i == 0 ? D.x : i == 1 ? D.y : D.z) * (1.0 - f);
    }

    double qa[4], qb[4], q[4];
    MatToQuat(A.rot, qa);
    MatToQuat(B.rot, qb);
    double dot = qa[0]*qb[0] + qa[1]*qb[1] + qa[2]*qb[2] + qa[3]*qb[3];
    if (dot < 0.0) { dot = -dot; for (double& v : qb) v = -v; }
    if (dot > 0.9995) {
      for (int i = 0; i < 4; ++i) q[i] = qa[i] + (qb[i] - qa[i]) * e;
    } else {
      const double th = std::acos(std::min(dot, 1.0)), sn = std::sin(th);
      const double wa = std::sin((1.0 - e) * th) / sn, wb = std::sin(e * th) / sn;
      for (int i = 0; i < 4; ++i) q[i] = qa[i] * wa + qb[i] * wb;
    }
    const double ql = std::sqrt(q[0]*q[0] + q[1]*q[1] + q[2]*q[2] + q[3]*q[3]);
    for (double& v : q) v /= std::max(ql, 1e-12);
    QuatToMat(q, camMatrix);
    for (int i = 0; i < 9; ++i) gViewRotD[i] = (double)camMatrix[i];
    syncEulerFromMatrix();
    zoom = (float)std::exp(std::log((double)A.zoom) + (std::log((double)B.zoom) - std::log((double)A.zoom)) * e);
    rtDirty = true;

    if (travelBackT >= 1.0) {
      travelBackActive = false;
      ApplyTravelPose(B);                             // land exactly
      RestoreLanding(physicsObjects, B.land);
      travelBackHintAt = ImGui::GetTime();
    }
    return;
  }

  auto nameOf = [&](int obj, int cloud) -> std::string {
    if (obj >= 0 && obj < (int)physicsObjects.size()) return physicsObjects[(size_t)obj].name;
    if (cloud >= 0 && cloud < (int)clouds.size() && clouds[(size_t)cloud]) return clouds[(size_t)cloud]->name;
    return std::string();
  };

  // The search names its own target; otherwise it is whatever is highlighted
  // (which, inside a galaxy and looking at its centre, is the galaxy itself).
  const bool pend = (travelPendObj >= 0 || travelPendCloud >= 0);
  int  wantObj   = pend ? travelPendObj   : exploreFocusObj;
  int  wantCloud = pend ? travelPendCloud : exploreFocusCloud;
  travelPendObj = travelPendCloud = -1;
  // The search's pick, while pinned, is where t / T / Enter go: not whatever
  // happens to be under the middle of the view in front of it.
  if (req != 0 && !pend && aimPinned) {
    if (!aimIsGhost) { wantObj = aimObj; wantCloud = aimCloud; }
    else if (req == 1) {                 // not loaded yet: the trip starts when it is
      uniPin = aimGhost; uniPinActive = true; uniPinTravel = true; uniPinWait = 0;
      wantObj = wantCloud = -1;
    } else {                             // jump: it loads on arrival
      const UniListed u = aimGhost;
      uniPin = u; uniPinActive = true; uniPinTravel = false;
      aimPinned = aimActive = false;
      travelBackActive = exploreTravelActive = false;
      PushTravelBack();
      travelBackHintAt = ImGui::GetTime();
      exploreLockObj = -1;
      exploreGalaxyView = false;
      float gr = u.radius * activeSizeExag();
      if (u.kind == 1) gr *= 2.6f;
      LocateCameraOn(u.origin, u.offset, std::max(gr, 1e-9f));
      return;
    }
  }
  if (req != 0 || backReq != 0) aimPinned = aimActive = false;

  dvec3 origin, offset; float effR = 0.0f;
  if (req != 0 && (wantObj >= 0 || wantCloud >= 0) &&
      ExploreTarget(physicsObjects, clouds, wantObj, wantCloud, origin, offset, effR)) {
    effR = TripRadius(clouds, wantCloud, effR);
    travelBackActive = false;
    PushTravelBack();                                 // b comes back here
    // Play is now from this body, at its own pace. Something that cannot play
    // (a nebula, a star with nothing round it) leaves nothing locked: play must
    // not stay about a world left behind in another galaxy.
    if (!SetExploreLock(physicsObjects, clouds, wantObj) && wantObj >= 0) { exploreLockObj = -1; paused = true; }
    exploreGalaxyView = (wantObj < 0);
    if (exploreGalaxyView) {
      // Out here there is no body to play from: play is the galaxy itself.
      // Getting back is the same as after any trip, Take in included: b
      // returns you to where you were.
      exploreLockObj = -1;
      SetExplorePlayCloud(physicsObjects, clouds, wantCloud);
    }
    if (req == 2) {                                   // fast travel: the search's own jump
      exploreTravelActive = false;
      LocateCameraOn(origin, offset, effR);
      travelBackHintAt = ImGui::GetTime();
      ShowArrivalDescription(physicsObjects, clouds, wantObj, wantCloud);
      return;
    }
    travelObj = wantObj; travelCloud = wantCloud;
    travelName = nameOf(travelObj, travelCloud);
    // Target -> camera, differenced against the origin first (never an absolute).
    const dvec3 back{ (gCamAnchor[0] - origin.x) - cameraTranslate[0] - offset.x,
                      (gCamAnchor[1] - origin.y) - cameraTranslate[1] - offset.y,
                      (gCamAnchor[2] - origin.z) - cameraTranslate[2] - offset.z };
    const double blen = getLength(back);
    travelDir = (blen > 1e-9) ? dvec3{back.x / blen, back.y / blen, back.z / blen} : dvec3{0.0, 0.0, 1.0};
    travelD0  = std::max(blen, 1e-9);
    LocatePose p;
    ComputeLocatePose(origin, offset, effR, p);
    travelToYaw = p.rotation; travelToPitch = p.pitch;
    for (int i = 0; i < 9; ++i) travelFromRot[i] = camMatrix[i];
    travelFromZoom = zoom;
    travelT = 0.0; travelHeld = 0.0;
    exploreTravelActive = true;
    invalidateZoomAnchor();
  }
  if (!exploreTravelActive) return;

  // Still the same thing? A universe slot can be handed to another body.
  if (nameOf(travelObj, travelCloud) != travelName ||
      !ExploreTarget(physicsObjects, clouds, travelObj, travelCloud, origin, offset, effR)) {
    exploreTravelActive = false;
    return;
  }
  effR = TripRadius(clouds, travelCloud, effR);

  // Do not outrun the stars: while a galaxy of visible size is still behind
  // the detail its size calls for, hold position. Normally a frame or two;
  // capped so nothing can stall the trip for good.
  const double dt = (double)ImGui::GetIO().DeltaTime;
  if (exploreLodBehind > 0.05f && travelHeld < 2.0) travelHeld += dt;
  else travelT += dt / std::max((double)travelSeconds, 0.1);
  const double t = std::min(travelT, 1.0);
  const double e = t * t * t * (t * (6.0 * t - 15.0) + 10.0);          // ease in and out

  const double d1   = std::max((double)effR * 5.7, 1e-8);              // Locate's standoff
  const double dist = std::exp(std::log(travelD0) + (std::log(d1) - std::log(travelD0)) * e);
  gCamAnchor[0] = origin.x; gCamAnchor[1] = origin.y; gCamAnchor[2] = origin.z;
  cameraTranslate[0] = -(offset.x + travelDir.x * dist);
  cameraTranslate[1] = -(offset.y + travelDir.y * dist);
  cameraTranslate[2] = -(offset.z + travelDir.z * dist);

  // Turn to face it early, so most of the trip is spent watching it grow.
  double u = std::min(t / 0.4, 1.0);
  u = u * u * (3.0 - 2.0 * u);
  float toRot[9];
  {
    const float cy = std::cos(travelToYaw), sy = std::sin(travelToYaw);
    const float cp = std::cos(travelToPitch), sp = std::sin(travelToPitch);
    toRot[0] = cy;  toRot[1] = sy * sp; toRot[2] = sy * cp;            // syncMatrixFromEuler, roll 0
    toRot[3] = 0;   toRot[4] = cp;      toRot[5] = -sp;
    toRot[6] = -sy; toRot[7] = cy * sp; toRot[8] = cy * cp;
  }
  double qa[4], qb[4], q[4];
  MatToQuat(travelFromRot, qa);
  MatToQuat(toRot, qb);
  double dot = qa[0]*qb[0] + qa[1]*qb[1] + qa[2]*qb[2] + qa[3]*qb[3];
  if (dot < 0.0) { dot = -dot; for (double& v : qb) v = -v; }
  if (dot > 0.9995) {
    for (int i = 0; i < 4; ++i) q[i] = qa[i] + (qb[i] - qa[i]) * u;
  } else {
    const double th = std::acos(std::min(dot, 1.0)), sn = std::sin(th);
    const double wa = std::sin((1.0 - u) * th) / sn, wb = std::sin(u * th) / sn;
    for (int i = 0; i < 4; ++i) q[i] = qa[i] * wa + qb[i] * wb;
  }
  const double ql = std::sqrt(q[0]*q[0] + q[1]*q[1] + q[2]*q[2] + q[3]*q[3]);
  for (double& v : q) v /= std::max(ql, 1e-12);
  QuatToMat(q, camMatrix);
  for (int i = 0; i < 9; ++i) gViewRotD[i] = (double)camMatrix[i];
  syncEulerFromMatrix();

  const float angDeg = (float)(2.0 * std::atan((double)effR / d1) * 180.0 / M_PI);
  const float toZoom = std::clamp(angDeg / 0.4f, 5.0f, 45.0f);        // as ComputeLocatePose
  zoom = (float)std::exp(std::log((double)travelFromZoom)
                         + (std::log((double)toZoom) - std::log((double)travelFromZoom)) * e);
  rtDirty = true;

  if (travelT >= 1.0) {
    exploreTravelActive = false;
    invalidateZoomAnchor();
    travelBackHintAt = ImGui::GetTime();
    ShowArrivalDescription(physicsObjects, clouds, travelObj, travelCloud);
  }
}

void Renderer::StartExploreAim(int obj, int cloud, const std::string& name, const UniListed* ghost) {
  aimPinned = aimActive = true;
  aimIsGhost = (ghost != nullptr);
  if (ghost) { aimGhost = *ghost; uniPin = *ghost; uniPinActive = true; uniPinTravel = false; }   // have it loaded
  aimObj = ghost ? -1 : obj; aimCloud = ghost ? -1 : cloud;
  aimName = name;
  aimT = 0.0; aimDur = 0.0;
  aimRestSet = false;
}

// The turn toward the search's pick, and how long the pick stays pinned.
void Renderer::StepExploreAim(std::vector<PhysicsObject>& physicsObjects,
                              std::vector<std::unique_ptr<CloudObject>>& clouds) {
  if (!aimPinned) { aimActive = false; return; }
  auto drop = [&] { aimPinned = aimActive = false; };
  if (!exploring() || exploreSearchOpen || exploreTripActive()) { drop(); return; }
  // An unloaded body that the pool has made since: it is an ordinary body now.
  if (aimIsGhost) {
    for (int i = 0; i < (int)physicsObjects.size(); ++i) {
      const PhysicsObject& o = physicsObjects[(size_t)i];
      if (o.isUniverseSlot() && o.uniActive && o.uniRecord == aimGhost.rec && o.uniGalaxy == aimGhost.gal && o.uniContent == aimGhost.key) {
        aimIsGhost = false; aimObj = i; aimCloud = -1; aimName = o.name; break;
      }
    }
  }
  if (aimIsGhost) { aimOrigin = aimGhost.origin; aimOffset = aimGhost.offset; }
  else {
    // Still the same thing? A universe slot can be handed to another body.
    const bool haveObj = aimObj >= 0 && aimObj < (int)physicsObjects.size();
    const bool haveCloud = !haveObj && aimCloud >= 0 && aimCloud < (int)clouds.size() && clouds[(size_t)aimCloud];
    if (!haveObj && !haveCloud) { drop(); return; }
    const std::string& nm = haveObj ? physicsObjects[(size_t)aimObj].name : clouds[(size_t)aimCloud]->name;
    float effR = 0.0f;
    if ((nm.empty() ? std::string("Unnamed") : nm) != aimName || !ExploreTarget(physicsObjects, clouds, aimObj, aimCloud, aimOrigin, aimOffset, effR)) { drop(); return; }
  }
  const dvec3 rel = CameraRelative(aimOrigin, aimOffset);
  const double rl = std::sqrt(rel.x * rel.x + rel.y * rel.y + rel.z * rel.z);
  if (!(rl > 0.0)) { aimActive = false; return; }
  const dvec3 d{ rel.x / rl, rel.y / rl, rel.z / rl };

  if (!aimActive) {
    // Pinned until you look away: 20 pixels, both as the mouse has turned the
    // view and as it sits in it. So it stays when it only drifts by itself
    // (time playing, flying past) and when you follow it with the view.
    // Measured from where it sat when the turn ended, which is the middle
    // unless the turn could not get there (straight down, from the ground).
    const double vx = camMatrix[0] * d.x + camMatrix[1] * d.y + camMatrix[2] * d.z;
    const double vy = camMatrix[3] * d.x + camMatrix[4] * d.y + camMatrix[5] * d.z;
    const double dep = -(camMatrix[6] * d.x + camMatrix[7] * d.y + camMatrix[8] * d.z);
    if (!(dep > 1e-6)) { drop(); return; }
    const double k = 0.5 * (double)ImGui::GetIO().DisplaySize.y / std::tan((double)zoom * M_PI / 360.0);
    const double px = vx / dep * k, py = vy / dep * k;
    if (!aimRestSet) { aimRestX = px; aimRestY = py; aimRestSet = true; aimLookX = aimLookY = 0.0; }
    const double mx = px - aimRestX, my = py - aimRestY;
    const double lx = aimLookX * k, ly = aimLookY * k;
    if (mx * mx + my * my > 20.0 * 20.0 && lx * lx + ly * ly > 20.0 * 20.0) drop();
    return;
  }
  if (!exploreFlying()) { aimActive = false; return; }
  // Standing on a world the view is a heading and a tilt over level ground
  // (StepLanding builds the camera from them every frame), so the turn is
  // made in those: the heading the short way round, the horizon kept level.
  if (landed && landObj >= 0 && landObj < (int)physicsObjects.size()) {
    dvec3 up, east, south;
    LandingAxes(physicsObjects[(size_t)landObj], up, east, south);
    const double lx = d.x * east.x + d.y * east.y + d.z * east.z;
    const double ly = d.x * up.x + d.y * up.y + d.z * up.z;
    const double lz = d.x * south.x + d.y * south.y + d.z * south.z;
    if (aimDur <= 0.0) { aimYaw0 = (double)landYaw; aimPitch0 = (double)landPitch; }
    double dy = std::fmod(std::atan2(lx, -lz) - aimYaw0, 2.0 * M_PI);
    if (dy > M_PI) dy -= 2.0 * M_PI;
    if (dy < -M_PI) dy += 2.0 * M_PI;
    const double dp = std::clamp(std::asin(std::clamp(ly, -1.0, 1.0)), -1.5, 1.5) - aimPitch0;
    if (aimDur <= 0.0) aimDur = 0.35 + 0.75 * std::min(std::sqrt(dy * dy + dp * dp), M_PI) / M_PI;
    aimT = std::min(aimT + (double)std::clamp(ImGui::GetIO().DeltaTime, 0.0f, 0.1f) / aimDur, 1.0);
    const double e = aimT * aimT * aimT * (aimT * (6.0 * aimT - 15.0) + 10.0);
    landYaw = (float)(aimYaw0 + dy * e); landPitch = (float)(aimPitch0 + dp * e);
    rtDirty = true;
    if (aimT >= 1.0) aimActive = false;
    return;
  }
  // As on a trip, the turn has the view until it is done (a second at most).
  if (aimDur <= 0.0) for (int i = 0; i < 9; ++i) aimFromRot[i] = gViewRotD[i];
  // The SHORTEST turn: about the one axis square to where you look and where
  // it is, by the angle between them. No yaw-then-pitch, no roll put right on
  // the way, so the view never swings round the long way or circles.
  const dvec3 f0{ -aimFromRot[6], -aimFromRot[7], -aimFromRot[8] };
  dvec3 ax{ f0.y * d.z - f0.z * d.y, f0.z * d.x - f0.x * d.z, f0.x * d.y - f0.y * d.x };
  const double sn = std::sqrt(ax.x * ax.x + ax.y * ax.y + ax.z * ax.z);
  const double cs = f0.x * d.x + f0.y * d.y + f0.z * d.z;
  double th = std::atan2(sn, cs);
  if (sn > 1e-9) { ax.x /= sn; ax.y /= sn; ax.z /= sn; }
  else { ax = dvec3{ aimFromRot[3], aimFromRot[4], aimFromRot[5] }; th = cs > 0.0 ? 0.0 : M_PI; }   // dead behind: round the view's own up
  if (aimDur <= 0.0) aimDur = 0.35 + 0.75 * th / M_PI;        // a small turn is quick, a half turn about a second
  aimT = std::min(aimT + (double)std::clamp(ImGui::GetIO().DeltaTime, 0.0f, 0.1f) / aimDur, 1.0);
  const double e = aimT * aimT * aimT * (aimT * (6.0 * aimT - 15.0) + 10.0);
  const double a = th * e, ca = std::cos(a), sa = std::sin(a);
  double m[9];
  for (int r = 0; r < 3; ++r) {
    const dvec3 v{ aimFromRot[r * 3], aimFromRot[r * 3 + 1], aimFromRot[r * 3 + 2] };
    const double k = (ax.x * v.x + ax.y * v.y + ax.z * v.z) * (1.0 - ca);
    m[r * 3]     = v.x * ca + (ax.y * v.z - ax.z * v.y) * sa + ax.x * k;
    m[r * 3 + 1] = v.y * ca + (ax.z * v.x - ax.x * v.z) * sa + ax.y * k;
    m[r * 3 + 2] = v.z * ca + (ax.x * v.y - ax.y * v.x) * sa + ax.z * k;
  }
  SetCameraMatrixD(m);
  rtDirty = true;
  if (aimT >= 1.0) { aimActive = false; invalidateZoomAnchor(); }
}

void Renderer::DrawExploreSearch(std::vector<PhysicsObject>& physicsObjects,
                                 std::vector<std::unique_ptr<CloudObject>>& clouds) {
  StepExploreAim(physicsObjects, clouds);
  mapFocusActive = false;
  if (!exploreSearchOpen) {
    // The pinned pick keeps the search's marker: on the maps and in the view.
    if (aimPinned) { mapFocusActive = true; mapFocusName = aimName; mapFocusOrigin = aimOrigin; mapFocusOffset = aimOffset; }
    return;
  }

  // ── Build the list ──
  struct Entry { int obj; int cloud; int kind; double dist; int score; int depth; int ghost{-1}; };
  // Generated bodies that have been named but are not loaded: found by name
  // like anything else, with what is known of them and no picture.
  static std::vector<UniListed> ghosts; ghosts.clear();
  static std::vector<const UniListed*> gp; gp.clear();      // every unloaded match, wherever it is kept
  auto G = [&](int i) -> const UniListed& { return *gp[(size_t)i]; };
  static int selGhost[3] = {-1, -1, -1};          // rec, gal, key of the one selected
  std::vector<Entry> list;
  list.reserve(64);
  const std::string q = [&] {
    std::string s = Lower(exploreQuery);
    const size_t b = s.find_first_not_of(' '), e = s.find_last_not_of(' ');
    return (b == std::string::npos) ? std::string() : s.substr(b, e - b + 1);
  }();
  auto live = [](const PhysicsObject& o) { return !(o.inertSlot() || o.renderedObject.inert); };
  auto objDist = [&](const PhysicsObject& o) {
    return Len(CameraRelative(o.renderedObject.coordinates, o.renderedObject.localOffset));
  };
  auto cloudDist = [&](const CloudObject& c) { return Len(CameraRelative(c.renderedObject.coordinates)); };
  auto cloudKind = [](const CloudObject& c) { return c.renderedObject.isGalaxy ? kGalaxy : kCloud; };

  if (q.empty()) {
    // The hierarchy's order: universe galaxies (nearest first) with their
    // bodies under them, then loose clouds, then the user's own objects.
    std::vector<int> gals;
    for (int i = 0; i < (int)clouds.size(); ++i)
      if (clouds[i] && clouds[i]->universeMember) gals.push_back(i);
    std::sort(gals.begin(), gals.end(), [&](int a, int b) { return cloudDist(*clouds[a]) < cloudDist(*clouds[b]); });
    std::vector<char> placed(physicsObjects.size(), 0);
    for (int g : gals) {
      const CloudObject& gc = *clouds[g];
      std::vector<int> bodies;
      for (int i = 0; i < (int)physicsObjects.size(); ++i) {
        const PhysicsObject& o = physicsObjects[i];
        if (!o.isUniverseSlot() || !o.uniActive || !live(o)) continue;
        if (gc.uniIndex == o.uniGalaxy && gc.uniRecord == o.uniRecord) { bodies.push_back(i); placed[(size_t)i] = 1; }
      }
      std::sort(bodies.begin(), bodies.end(), [&](int a, int b) {
        return objDist(physicsObjects[a]) < objDist(physicsObjects[b]); });
      if (Passes(exploreFilter, cloudKind(gc)))
        list.push_back({-1, g, cloudKind(gc), cloudDist(gc), 0, 0});
      for (int i : bodies)
        if (Passes(exploreFilter, KindOf(physicsObjects[i])))
          list.push_back({i, -1, KindOf(physicsObjects[i]), objDist(physicsObjects[i]), 0, 1});
    }
    for (int i = 0; i < (int)clouds.size(); ++i)
      if (clouds[i] && !clouds[i]->universeMember && Passes(exploreFilter, cloudKind(*clouds[i])))
        list.push_back({-1, i, cloudKind(*clouds[i]), cloudDist(*clouds[i]), 0, 0});
    for (int i = 0; i < (int)physicsObjects.size(); ++i) {
      const PhysicsObject& o = physicsObjects[i];
      if (placed[(size_t)i] || !live(o) || (o.isUniverseSlot() && !o.uniActive)) continue;
      if (Passes(exploreFilter, KindOf(o))) list.push_back({i, -1, KindOf(o), objDist(o), 0, 0});
    }
  } else {
    for (int i = 0; i < (int)clouds.size(); ++i) {
      if (!clouds[i] || !Passes(exploreFilter, cloudKind(*clouds[i]))) continue;
      const int s = MatchScore(Lower(clouds[i]->name), q);
      if (s >= 0) list.push_back({-1, i, cloudKind(*clouds[i]), cloudDist(*clouds[i]), s, 0});
    }
    for (int i = 0; i < (int)physicsObjects.size(); ++i) {
      const PhysicsObject& o = physicsObjects[i];
      if (!live(o) || (o.isUniverseSlot() && !o.uniActive) || !Passes(exploreFilter, KindOf(o))) continue;
      const int s = MatchScore(Lower(o.name), q);
      if (s >= 0) list.push_back({i, -1, KindOf(o), objDist(o), s, 0});
    }
    static std::vector<std::pair<double, int>> gals; gals.clear();
    size_t seededGals = 0;
    if (uniListNamed) uniListNamed(ghosts);
    // Everything else comes from the seed: the galaxy the search names, and
    // the nearest ones for anything looser.
    if (uniListGalaxy) {
      int qGal = -1, qStar = -1;
      ParseUniQuery(q.c_str(), qGal, qStar);
      gals.clear();
      for (int i = 0; i < (int)clouds.size(); ++i) {
        if (!clouds[i] || clouds[i]->uniRecord < 0 || clouds[i]->uniIndex < 0) continue;
        gals.push_back({clouds[i]->uniIndex + 1 == qGal ? -1.0 : cloudDist(*clouds[i]), i});
      }
      const size_t take = std::min(gals.size(), (size_t)32);
      seededGals = take;
      std::partial_sort(gals.begin(), gals.begin() + (long)take, gals.end());
      static std::vector<UniListed> tmp;
      const size_t nNamed = ghosts.size();
      for (size_t g = 0; g < take; ++g) {
        uniListGalaxy(gals[g].second, tmp, qStar);
        for (const auto& u : tmp) {
          if (u.obj >= 0) continue;
          bool dup = false;
          for (size_t k = 0; k < nNamed; ++k)
            if (ghosts[k].rec == u.rec && ghosts[k].gal == u.gal && ghosts[k].key == u.key) { dup = true; break; }
          if (!dup) ghosts.push_back(u);
        }
      }
    }
    auto kindOf = [](const UniListed& u) { return u.kind == 1 ? kHole : u.kind == 2 ? kStar : u.kind == 4 ? kNebula : kPlanet; };
    for (const UniListed& u : ghosts) {
      if (u.obj >= 0 || !Passes(exploreFilter, kindOf(u))) continue;      // loaded: it is in the list as itself
      const int sc = MatchScore(Lower(u.name), q);
      if (sc < 0) continue;
      gp.push_back(&u);
      list.push_back({-1, -1, kindOf(u), Len(CameraRelative(u.origin, u.offset)), sc, 0, (int)gp.size() - 1});
    }
    // And the rest of the universe, from the lists kept for searching.
    if (uniListGalaxy) {
      UniNoteLoaded(physicsObjects);
      for (size_t g = seededGals; g < gals.size(); ++g) {
        const UniSeedList* sl = UniSeedListFor(gals[g].second);
        if (!sl) continue;
        for (size_t k = 0; k < sl->items.size(); ++k) {
          const UniListed& u = sl->items[k];
          if (u.named || !Passes(exploreFilter, kindOf(u))) continue;       // a named one is above already
          const int sc = MatchScore(sl->lower[k], q);
          if (sc < 0 || uniLoadedKeys.count(UniBodyId(u.rec, u.gal, u.key))) continue;
          gp.push_back(&u);
          list.push_back({-1, -1, kindOf(u), Len(CameraRelative(u.origin, u.offset)), sc, 0, (int)gp.size() - 1});
        }
      }
    }
    // Equally good matches: what exists before what is not loaded, so a
    // galaxy's number finds the galaxy ahead of the nebulae and holes in it.
    std::stable_sort(list.begin(), list.end(), [](const Entry& a, const Entry& b) {
      if (a.score != b.score) return a.score < b.score;
      if ((a.ghost >= 0) != (b.ghost >= 0)) return a.ghost < 0;
      return a.dist < b.dist; });
  }

  auto nameOf = [&](const Entry& e) -> const std::string& {
    static const std::string unnamed = "Unnamed";
    if (e.ghost >= 0) return G(e.ghost).name;
    const std::string& n = (e.obj >= 0) ? physicsObjects[(size_t)e.obj].name : clouds[(size_t)e.cloud]->name;
    return n.empty() ? unnamed : n;
  };

  // ── Selection: keep it while it is still listed; typing picks the best match ──
  int sel = -1;
  for (int i = 0; i < (int)list.size(); ++i)
    if ((list[(size_t)i].obj >= 0 && list[(size_t)i].obj == exploreSelObj) ||
        (list[(size_t)i].cloud >= 0 && list[(size_t)i].cloud == exploreSelCloud) ||
        (list[(size_t)i].ghost >= 0 && G(list[(size_t)i].ghost).rec == selGhost[0] &&
         G(list[(size_t)i].ghost).gal == selGhost[1] && G(list[(size_t)i].ghost).key == selGhost[2])) { sel = i; break; }
  static std::string lastQuery;
  if (q != lastQuery) { if (!list.empty() && !q.empty()) sel = 0; lastQuery = q; }
  bool scrollToSel = false;
  bool travel = false;
  bool travelSlow = false;      // fly there instead of jumping
  bool aim = false;             // Enter: turn the view to it, and pin it for t / T / Enter
  // Left and right step through All, Galaxies, Black holes... as up and down step through the list.
  if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) exploreFilter = std::min(exploreFilter + 1, 5);
  if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow))  exploreFilter = std::max(exploreFilter - 1, 0);
  if (!list.empty()) {
    if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) { sel = std::min(sel + 1, (int)list.size() - 1); scrollToSel = true; }
    if (ImGui::IsKeyPressed(ImGuiKey_UpArrow))   { sel = std::max(sel - 1, 0);                    scrollToSel = true; }
    if (sel >= 0 && (ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter)))
      aim = true;
  }

  // ── Window: one column in the space left of the maps. The list, and under
  //    it what is chosen with its picture. Black glass: no borders anywhere. ──
  ImGuiViewport* vp = ImGui::GetMainViewport();
  const float barH = ImGui::GetFrameHeight() + ImGui::GetStyle().WindowPadding.y * 2.0f;
  const float w = std::clamp(vp->WorkSize.x * 0.62f, 560.0f, 1040.0f);
  const float h = std::clamp(vp->WorkSize.y - barH - 28.0f, 360.0f, 900.0f);
  ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + (vp->WorkSize.x - w) * 0.5f, vp->WorkPos.y + barH + 8.0f));   // the middle of the screen
  ImGui::SetNextWindowSize(ImVec2(w, h));
  ImGui::SetNextWindowViewport(vp->ID);
  ImGui::PushStyleVar(ImGuiStyleVar_SelectableTextAlign, ImVec2(0.5f, 0.5f));
  ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 10.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 8.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize,  0.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize,  0.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding,   10.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,    ImVec2(18.0f, 16.0f));
  ImGui::PushStyleColor(ImGuiCol_WindowBg,       ImVec4(0.0f, 0.0f, 0.0f, 0.0f));       // only the list has a background
  ImGui::PushStyleColor(ImGuiCol_ChildBg,        ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
  ImGui::PushStyleColor(ImGuiCol_Border,         ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
  ImGui::PushStyleColor(ImGuiCol_FrameBg,        ImVec4(0.0f, 0.0f, 0.0f, 0.0f));        // the search box is bare: a line under it
  ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
  ImGui::PushStyleColor(ImGuiCol_FrameBgActive,  ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
  ImGui::PushStyleColor(ImGuiCol_Button,         ImVec4(0.0f, 0.0f, 0.0f, 0.74f));
  ImGui::PushStyleColor(ImGuiCol_ButtonHovered,  ImVec4(0.22f, 0.22f, 0.24f, 0.85f));
  ImGui::PushStyleColor(ImGuiCol_ButtonActive,   ImVec4(0.32f, 0.32f, 0.35f, 0.90f));
  ImGui::PushStyleColor(ImGuiCol_Header,         ImVec4(1.0f, 1.0f, 1.0f, 0.14f));
  ImGui::PushStyleColor(ImGuiCol_HeaderHovered,  ImVec4(1.0f, 1.0f, 1.0f, 0.08f));
  ImGui::PushStyleColor(ImGuiCol_HeaderActive,   ImVec4(1.0f, 1.0f, 1.0f, 0.18f));
  ImGui::PushStyleColor(ImGuiCol_ScrollbarBg,    ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
  ImGui::Begin("##ExploreSearch", nullptr,
               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
               ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking);
  ImGui::SetWindowFontScale(1.3f);                 // everything in it, the list and what is under it included
  // The whole screen dims behind the search, so it reads over any scene.
  {
    ImDrawList* dim = ImGui::GetWindowDrawList();
    dim->PushClipRectFullScreen();
    dim->AddRectFilled(vp->Pos, ImVec2(vp->Pos.x + vp->Size.x, vp->Pos.y + vp->Size.y), IM_COL32(0, 0, 0, 189));
    dim->PopClipRect();
  }

  // Input — keeps the keyboard, so typing always goes here and the arrows work.
  if (exploreSearchWantFocus) { ImGui::SetKeyboardFocusHere(); exploreSearchWantFocus = false; }
  // What is typed sits in the middle of the box: the padding is what centres it.
  {
    static const char* kHint = "Explore  -  type a name  (Esc to close)";
    const float boxW = ImGui::GetContentRegionAvail().x;
    const float tw   = ImGui::CalcTextSize(exploreQuery[0] ? exploreQuery : kHint).x;
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(std::max(8.0f, (boxW - tw) * 0.5f), 8.0f));
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##exploreQuery", kHint, exploreQuery, sizeof(exploreQuery));
    ImGui::PopStyleVar();
    const ImVec2 r0 = ImGui::GetItemRectMin(), r1 = ImGui::GetItemRectMax();
    ImGui::GetWindowDrawList()->AddLine(ImVec2(r0.x, r1.y), ImVec2(r1.x, r1.y), IM_COL32(255, 255, 255, 110), 1.5f);
  }
  if (!ImGui::IsItemActive() && !ImGui::IsAnyItemActive() && !ImGui::GetIO().MouseDown[0] &&
      ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows))
    exploreSearchWantFocus = true;

  // Filter row, in the middle, each word in the middle of its own button.
  ImVec2 textMin{1e9f, 1e9f}, textMax{-1e9f, -1e9f};        // what centreText has covered since it was last reset
  auto centreText = [&](const char* t, bool dim) {
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, (ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(t).x) * 0.5f));
    if (dim) ImGui::TextDisabled("%s", t); else ImGui::TextUnformatted(t);
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    textMin.x = std::min(textMin.x, a.x); textMin.y = std::min(textMin.y, a.y);
    textMax.x = std::max(textMax.x, b.x); textMax.y = std::max(textMax.y, b.y);
  };
  {
    static const char* names[] = {"All", "Galaxies", "Black holes", "Stars", "Planets", "Nebulae"};
    const float gap = ImGui::GetStyle().ItemSpacing.x;
    float total = gap * 5.0f;
    for (int i = 0; i < 6; ++i) total += ImGui::CalcTextSize(names[i]).x + 18.0f;
    ImGui::Spacing();
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, (ImGui::GetContentRegionAvail().x - total) * 0.5f));
    for (int i = 0; i < 6; ++i) {
      if (i) ImGui::SameLine();
      const ImVec2 ts = ImGui::CalcTextSize(names[i]);
      // The chosen one is underlined, not boxed; a fainter line follows the mouse.
      ImGui::PushStyleColor(ImGuiCol_Header,        ImVec4(0, 0, 0, 0));
      ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0, 0, 0, 0));
      ImGui::PushStyleColor(ImGuiCol_HeaderActive,  ImVec4(0, 0, 0, 0));
      // The word is drawn here, not by the button, so the chosen one can be
      // bold: there is one weight of the font, so it is struck twice.
      ImGui::PushID(i);
      if (ImGui::Selectable("##filter", exploreFilter == i, 0, ImVec2(ts.x + 18.0f, 0.0f))) {
        exploreFilter = i;
        exploreSearchWantFocus = true;
      }
      ImGui::PopID();
      ImGui::PopStyleColor(3);
      {
        const ImVec2 r0 = ImGui::GetItemRectMin(), r1 = ImGui::GetItemRectMax();
        const ImVec2 tp((r0.x + r1.x - ts.x) * 0.5f, (r0.y + r1.y - ts.y) * 0.5f);
        ImDrawList* fdl = ImGui::GetWindowDrawList();
        const bool on = exploreFilter == i;
        const ImU32 col = on ? IM_COL32(255, 255, 255, 255) : ImGui::GetColorU32(ImGuiCol_Text, 0.80f);
        fdl->AddText(tp, col, names[i]);
        if (on) fdl->AddText(ImVec2(tp.x + 0.9f, tp.y), col, names[i]);
      }
      if (exploreFilter == i || ImGui::IsItemHovered()) {
        const ImVec2 r0 = ImGui::GetItemRectMin(), r1 = ImGui::GetItemRectMax();
        const float cx = (r0.x + r1.x) * 0.5f, y = r1.y + 1.0f;
        ImGui::GetWindowDrawList()->AddLine(ImVec2(cx - ts.x * 0.5f, y), ImVec2(cx + ts.x * 0.5f, y),
                                            exploreFilter == i ? IM_COL32(255, 255, 255, 235) : IM_COL32(255, 255, 255, 90), 2.0f);
      }
    }
    char cnt[48];
    std::snprintf(cnt, sizeof(cnt), "%zu result%s", list.size(), list.size() == 1 ? "" : "s");
    centreText(cnt, true);
  }
  ImGui::Spacing();

  // The picture is as wide as the column, up to a share of its height; the
  // list takes what is left above it.
  const float lineH  = ImGui::GetTextLineHeightWithSpacing();
  const float colW   = ImGui::GetContentRegionAvail().x;
  const float aspect = (explorePreviewW > 0 && explorePreviewH > 0)
                       ? (float)explorePreviewH / (float)explorePreviewW : 9.0f / 16.0f;
  const float ih = std::min(colW * aspect, h * 0.46f);
  const float iw = ih / aspect;
  const float detailH = ih + lineH * 6.5f + ImGui::GetFrameHeightWithSpacing();
  const float listH = std::max(lineH * 5.0f, ImGui::GetContentRegionAvail().y - detailH);

  // ── The list ──
  ImGui::PushStyleVar(ImGuiStyleVar_SelectableTextAlign, ImVec2(0.0f, 0.5f));      // rows read from the left
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 10.0f));
  ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));          // one darkness for the whole screen: no panel of its own
  ImGui::BeginChild("##exploreList", ImVec2(0.0f, listH), ImGuiChildFlags_AlwaysUseWindowPadding);
  if (list.empty()) ImGui::TextDisabled(q.empty() ? "Nothing of that kind in the scene."
                                                  : "No matches.");
  // Only the rows in view are made, so a search can match tens of thousands.
  ImGui::SetWindowFontScale(1.15f);                // the rows are bigger again than the rest
  const float rowH = ImGui::GetTextLineHeight() * 1.7f;
  const float rowStep = rowH + ImGui::GetStyle().ItemSpacing.y;
  if (scrollToSel && sel >= 0)
    ImGui::SetScrollY(std::max(0.0f, rowStep * (float)sel - ImGui::GetWindowHeight() * 0.5f));
  ImGuiListClipper clip;
  clip.Begin((int)list.size(), rowStep);
  while (clip.Step())
  for (int i = clip.DisplayStart; i < clip.DisplayEnd; ++i) {
    const Entry& e = list[(size_t)i];
    ImGui::PushID(i);
    if (e.depth > 0) ImGui::Indent(16.0f);
    char lbl[200];
    std::snprintf(lbl, sizeof(lbl), "%s %s", KindIcon(e.kind), nameOf(e).c_str());
    const bool isSel = (i == sel);
    if (isSel) {                       // the search cursor is light gray; blue is for a selected object
      ImGui::PushStyleColor(ImGuiCol_Header,        ImVec4(0.62f, 0.64f, 0.68f, 0.40f));
      ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0.62f, 0.64f, 0.68f, 0.50f));
      ImGui::PushStyleColor(ImGuiCol_HeaderActive,  ImVec4(0.62f, 0.64f, 0.68f, 0.60f));
    }
    const bool rowClicked = ImGui::Selectable(lbl, isSel, ImGuiSelectableFlags_AllowDoubleClick, ImVec2(0.0f, rowH));
    if (isSel) ImGui::PopStyleColor(3);
    if (rowClicked) {
      sel = i;
      exploreSearchWantFocus = true;
      if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) travel = true;
    }
    {
      const std::string d = units::FormatDistanceAU(e.dist);
      const ImVec2 ds = ImGui::CalcTextSize(d.c_str());
      const ImVec2 r0 = ImGui::GetItemRectMin(), r1 = ImGui::GetItemRectMax();
      ImGui::GetWindowDrawList()->AddText(ImVec2(r1.x - ds.x - 6.0f, r0.y + (r1.y - r0.y - ds.y) * 0.5f),
                                          ImGui::GetColorU32(ImGuiCol_TextDisabled), d.c_str());
    }
    if (e.depth > 0) ImGui::Unindent(16.0f);
    ImGui::PopID();
  }
  ImGui::EndChild();
  ImGui::PopStyleColor();
  ImGui::PopStyleVar(2);

  // ── Under it: what is chosen, in the middle, with nothing behind it ──
  ImGui::BeginChild("##exploreDetails", ImVec2(0.0f, 0.0f), false);
  if (sel >= 0) {
    const Entry& e = list[(size_t)sel];
    textMin = ImVec2(1e9f, 1e9f); textMax = ImVec2(-1e9f, -1e9f);
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    ImGui::SetWindowFontScale(1.35f);
    centreText(nameOf(e).c_str(), false);
    ImGui::SetWindowFontScale(1.0f);
    {
      char meta[160];
      std::snprintf(meta, sizeof(meta), "%s  -  %s away", KindName(e.kind), units::FormatDistanceAU(e.dist).c_str());
      centreText(meta, true);
    }
    {
      const std::string& desc = (e.ghost >= 0) ? G(e.ghost).description
                              : (e.obj >= 0)   ? physicsObjects[(size_t)e.obj].description
                                               : clouds[(size_t)e.cloud]->description;
      if (desc.empty()) centreText(e.ghost >= 0 ? "Unknown" : "No description yet.", true);
      else {
        // Wrapped by hand, a line at a time, so each line can sit in the middle.
        const float maxW = ImGui::GetContentRegionAvail().x;
        std::string line;
        size_t p0 = 0;
        auto flush = [&]() { if (!line.empty()) { centreText(line.c_str(), false); line.clear(); } };
        while (p0 <= desc.size()) {
          size_t p1 = desc.find_first_of(" \n", p0);
          if (p1 == std::string::npos) p1 = desc.size();
          const std::string word = desc.substr(p0, p1 - p0);
          const std::string tryLine = line.empty() ? word : line + " " + word;
          if (!line.empty() && ImGui::CalcTextSize(tryLine.c_str()).x > maxW) { flush(); line = word; }
          else line = tryLine;
          if (p1 < desc.size() && desc[p1] == '\n') flush();
          p0 = p1 + 1;
        }
        flush();
      }
    }
    ImGui::PopStyleColor();
    ImGui::Spacing();

    // What Travel would show.
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, (ImGui::GetContentRegionAvail().x - iw) * 0.5f));
    const bool previewIsThis = e.ghost < 0 && (explorePreviewObj == e.obj && explorePreviewCloud == e.cloud);
    if (explorePreviewReady && explorePreviewTex && previewIsThis) {
      ImGui::Image((ImTextureID)(uintptr_t)explorePreviewTex, ImVec2(iw, ih), ImVec2(0, 1), ImVec2(1, 0));
    } else {
      const ImVec2 a = ImGui::GetCursorScreenPos();
      ImGui::Dummy(ImVec2(iw, ih));
      ImDrawList* dl = ImGui::GetWindowDrawList();
      dl->AddRectFilled(a, ImVec2(a.x + iw, a.y + ih), IM_COL32(0, 0, 0, 255));
      const char* t = e.ghost >= 0 ? "Unknown" : "Rendering preview...";
      const ImVec2 ts = ImGui::CalcTextSize(t);
      dl->AddText(ImVec2(a.x + (iw - ts.x) * 0.5f, a.y + (ih - ts.y) * 0.5f), IM_COL32(150, 160, 180, 200), t);
    }
    ImGui::Spacing();
    {
      // Travel and Fast travel: words with a line under them, side by side in the middle.
      const char* names[2] = { "Travel", "Fast travel" };
      const char* tips[2]  = { "Fly there, at the Travel Speed set in Camera & Movement.", "Jump straight there." };
      const float gap = ImGui::GetFontSize() * 2.5f;
      const ImVec2 t0 = ImGui::CalcTextSize(names[0]), t1 = ImGui::CalcTextSize(names[1]);
      ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, (ImGui::GetContentRegionAvail().x - (t0.x + gap + t1.x)) * 0.5f));
      for (int k = 0; k < 2; ++k) {
        if (k) ImGui::SameLine(0.0f, gap);
        const ImVec2 ts = k ? t1 : t0;
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const bool hit = ImGui::InvisibleButton(names[k], ImVec2(ts.x, ts.y + 6.0f));
        const bool hot = paused && ImGui::IsItemHovered();
        const ImU32 col = !paused ? IM_COL32(255, 255, 255, 90) : hot ? IM_COL32(255, 255, 255, 255) : IM_COL32(255, 255, 255, 215);
        ImDrawList* bdl = ImGui::GetWindowDrawList();
        bdl->AddText(p, col, names[k]);
        if (hot) bdl->AddText(ImVec2(p.x + 0.9f, p.y), col, names[k]);
        bdl->AddLine(ImVec2(p.x, p.y + ts.y + 3.0f), ImVec2(p.x + ts.x, p.y + ts.y + 3.0f), col, hot ? 2.0f : 1.5f);
        if (hit && paused) { if (k == 0) travelSlow = true; else travel = true; }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", paused ? tips[k] : "Pause the simulation (p) to travel.");
      }
    }
    centreText(paused ? "Enter turns the view to it. Double-click fast travels."
                      : "Pause the simulation (p) to travel.", true);
  } else {
    centreText("Nothing selected.", true);
    centreText("Type a name, or use the arrow keys to pick something from the list.", true);
  }
  ImGui::EndChild();
  ImGui::End();
  ImGui::PopStyleColor(13);
  ImGui::PopStyleVar(8);

  // ── Commit the selection: preview, map focus, travel ──
  exploreSelObj   = (sel >= 0) ? list[(size_t)sel].obj : -1;
  exploreSelCloud = (sel >= 0) ? list[(size_t)sel].cloud : -1;
  const int selG = (sel >= 0) ? list[(size_t)sel].ghost : -1;
  selGhost[0] = selG >= 0 ? G(selG).rec : -1;
  selGhost[1] = selG >= 0 ? G(selG).gal : -1;
  selGhost[2] = selG >= 0 ? G(selG).key : -1;
  if (selG >= 0) {
    // Not loaded: nothing to preview. Travel has it loaded first and then
    // flies there as to anything else; fast travel jumps, and it loads on arrival.
    const UniListed& u = G(selG);
    mapFocusActive = true;
    mapFocusName   = u.name;
    mapFocusOrigin = u.origin;
    mapFocusOffset = u.offset;
    if (aim) {
      const UniListed pick = u;          // (closing the search may not keep the list)
      StartExploreAim(-1, -1, pick.name, &pick);
      CloseExploreSearch();
    } else if (paused && travelSlow) {
      uniPin = u; uniPinActive = true; uniPinTravel = true; uniPinWait = 0;
      CloseExploreSearch();
    } else if (paused && travel) {
      uniPin = u; uniPinActive = true; uniPinTravel = false;      // kept loaded so it is there on arrival
      travelBackActive = exploreTravelActive = false;
      PushTravelBack();
      travelBackHintAt = ImGui::GetTime();
      exploreLockObj = -1;
      exploreGalaxyView = false;
      float effR = u.radius * activeSizeExag();
      if (u.kind == 1) effR *= 2.6f;
      LocateCameraOn(u.origin, u.offset, std::max(effR, 1e-9f));
      CloseExploreSearch();
    }
    return;
  }
  if (sel >= 0 && (explorePreviewObj != exploreSelObj || explorePreviewCloud != exploreSelCloud)) {
    explorePreviewObj   = exploreSelObj;
    explorePreviewCloud = exploreSelCloud;
    explorePreviewReady = false;
    explorePreviewFrames = 6;       // a few frames so exposure and LOD settle, then hold
  }
  if (sel >= 0) {
    const Entry& e = list[(size_t)sel];
    mapFocusActive = true;
    mapFocusName   = nameOf(e);
    if (e.obj >= 0) {
      mapFocusOrigin = physicsObjects[(size_t)e.obj].renderedObject.coordinates;
      mapFocusOffset = physicsObjects[(size_t)e.obj].renderedObject.localOffset;
    } else {
      mapFocusOrigin = clouds[(size_t)e.cloud]->renderedObject.coordinates;
      mapFocusOffset = dvec3{0.0, 0.0, 0.0};
    }
  }
  if (!paused) travel = travelSlow = false;       // double-click too
  if (aim && sel >= 0) {
    StartExploreAim(exploreSelObj, exploreSelCloud, mapFocusName, nullptr);
    CloseExploreSearch();
  } else if (travelSlow && sel >= 0) {
    // Hand the target to StepExploreTravel, which runs later this frame once
    // the search is closed and flight is back.
    travelPendObj   = exploreSelObj;
    travelPendCloud = exploreSelCloud;
    exploreTravelRequest = 1;
    CloseExploreSearch();
  } else if (travel && sel >= 0) {
    dvec3 origin, offset; float effR = 0.0f;
    if (ExploreTarget(physicsObjects, clouds, exploreSelObj, exploreSelCloud, origin, offset, effR)) {
      travelBackActive = exploreTravelActive = false;
      PushTravelBack();                               // b comes back here
      travelBackHintAt = ImGui::GetTime();
      if (!SetExploreLock(physicsObjects, clouds, exploreSelObj) && exploreSelObj >= 0) { exploreLockObj = -1; paused = true; }
      exploreGalaxyView = (exploreSelObj < 0);
      if (exploreGalaxyView) { exploreLockObj = -1; SetExplorePlayCloud(physicsObjects, clouds, exploreSelCloud); }     // as in StepExploreTravel
      ShowArrivalDescription(physicsObjects, clouds, exploreSelObj, exploreSelCloud);
      LocateCameraOn(origin, offset, TripRadius(clouds, exploreSelCloud, effR));
      CloseExploreSearch();
    }
  }
}

// ── The preview pass ──
// Called from main.cpp between the primary render and the UI. Swaps the camera
// to the Locate pose, renders the ordinary scene draw into the preview target
// (main.cpp does the drawing), and EndExplorePreviewPass puts everything back.
bool Renderer::BeginExplorePreviewPass(std::vector<PhysicsObject>& physicsObjects,
                                       std::vector<std::unique_ptr<CloudObject>>& clouds) {
  if (!ExplorePreviewWanted()) return false;
  gStreakView[0] = gStreakView[1] = gStreakView[2] = 0.0f;      // a still picture: no travel in it
  dvec3 origin, offset; float effR = 0.0f;
  if (!ExploreTarget(physicsObjects, clouds, explorePreviewObj, explorePreviewCloud, origin, offset, effR)) {
    explorePreviewFrames = 0;
    return false;
  }
  int w = 0, h = 0;
  glfwGetFramebufferSize(window, &w, &h);
  if (w <= 0 || h <= 0) return false;

  // The resolve target: the main view's size, so CineBeginIfActive and the post
  // chain reuse the buffers the primary pass just used instead of reallocating.
  if (!explorePreviewFBO || explorePreviewW != w || explorePreviewH != h) {
    if (explorePreviewFBO)   glDeleteFramebuffers(1, &explorePreviewFBO);
    if (explorePreviewTex)   glDeleteTextures(1, &explorePreviewTex);
    if (explorePreviewDepth) glDeleteRenderbuffers(1, &explorePreviewDepth);
    glGenFramebuffers(1, &explorePreviewFBO);
    glBindFramebuffer(GL_FRAMEBUFFER, explorePreviewFBO);
    glGenTextures(1, &explorePreviewTex);
    glBindTexture(GL_TEXTURE_2D, explorePreviewTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, explorePreviewTex, 0);
    // Depth for the non-cinematic fallback, which draws straight into this target.
    glGenRenderbuffers(1, &explorePreviewDepth);
    glBindRenderbuffer(GL_RENDERBUFFER, explorePreviewDepth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT32F, w, h);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, explorePreviewDepth);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    explorePreviewW = w; explorePreviewH = h;
  }

  // Save the camera, then take the Locate pose.
  for (int i = 0; i < 3; ++i) { epSavedAnchor[i] = gCamAnchor[i]; epSavedTranslate[i] = cameraTranslate[i]; }
  for (int i = 0; i < 9; ++i) { epSavedCamMatrix[i] = camMatrix[i]; epSavedViewRot[i] = gViewRotD[i]; }
  epSavedRotation = rotation; epSavedPitch = pitch; epSavedRoll = roll; epSavedZoom = zoom;
  epSavedNear = RenderedObject::sZNear; epSavedFar = RenderedObject::sZFar;

  LocatePose p;
  ComputeLocatePose(origin, offset, effR, p);
  for (int i = 0; i < 3; ++i) { gCamAnchor[i] = p.anchor[i]; cameraTranslate[i] = p.translate[i]; }
  rotation = p.rotation; pitch = p.pitch; roll = 0.0f;
  syncMatrixFromEuler();
  zoom = p.zoom;
  // Clip planes for the pose: the near plane Locate's own arrival would get,
  // and a far plane at least far enough for the framing distance.
  ClampNearPlaneFor((double)effR);
  RenderedObject::sZFar = std::max(RenderedObject::sZFar, (float)(p.dist * 1e5));

  rimClouds.clear();
  rimOccluders.clear();
  explorePreviewPass = true;
  CineBeginIfActive(explorePreviewFBO, w, h);
  if (!cineActive) {
    glBindFramebuffer(GL_FRAMEBUFFER, explorePreviewFBO);
    glViewport(0, 0, w, h);
    ClearSceneTarget();
  }
  --explorePreviewFrames;
  return true;
}

// ── The cloud creator's cinematic preview ──
// Same shape as the pass above, for a cloud that is not in the scene: the
// camera goes to the creator's orbit position, the raster cinematic pipeline
// is forced on for the duration (the editor may be in the plain view or the
// raytracer), and the result is tonemapped with its own exposure.
bool Renderer::BeginCloudPreviewPass(const double camPos[3], float fovDeg) {
  gStreakView[0] = gStreakView[1] = gStreakView[2] = 0.0f;
  const double dist = std::sqrt(camPos[0] * camPos[0] + camPos[1] * camPos[1] + camPos[2] * camPos[2]);
  if (!(dist > 0.0)) return false;
  // The live cinematic pass's size when there is one, so its buffers are
  // reused instead of reallocated every time the preview redraws.
  int w = lastMainCineW, h = lastMainCineH;
  if (w <= 0 || h <= 0) { w = 960; h = 720; }
  if (!cloudPreviewFBO || cloudPreviewW != w || cloudPreviewH != h) {
    if (cloudPreviewFBO)   glDeleteFramebuffers(1, &cloudPreviewFBO);
    if (cloudPreviewTex)   glDeleteTextures(1, &cloudPreviewTex);
    if (cloudPreviewDepth) glDeleteRenderbuffers(1, &cloudPreviewDepth);
    glGenFramebuffers(1, &cloudPreviewFBO);
    glBindFramebuffer(GL_FRAMEBUFFER, cloudPreviewFBO);
    glGenTextures(1, &cloudPreviewTex);
    glBindTexture(GL_TEXTURE_2D, cloudPreviewTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, cloudPreviewTex, 0);
    glGenRenderbuffers(1, &cloudPreviewDepth);
    glBindRenderbuffer(GL_RENDERBUFFER, cloudPreviewDepth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT32F, w, h);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, cloudPreviewDepth);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    cloudPreviewW = w; cloudPreviewH = h;
  }

  for (int i = 0; i < 3; ++i) { epSavedAnchor[i] = gCamAnchor[i]; epSavedTranslate[i] = cameraTranslate[i]; }
  for (int i = 0; i < 9; ++i) { epSavedCamMatrix[i] = camMatrix[i]; epSavedViewRot[i] = gViewRotD[i]; }
  epSavedRotation = rotation; epSavedPitch = pitch; epSavedRoll = roll; epSavedZoom = zoom;
  epSavedNear = RenderedObject::sZNear; epSavedFar = RenderedObject::sZFar;
  cpSavedFbW = fbWidth; cpSavedFbH = fbHeight;
  cpSavedRt = rayTracerView; cpSavedRaster = realisticRasterView;

  // The cloud sits at the origin; position = anchor - translate.
  for (int i = 0; i < 3; ++i) { gCamAnchor[i] = 0.0; cameraTranslate[i] = -camPos[i]; }
  // Facing the origin (see "Pointing the camera from a script" in CLAUDE.md).
  const double fx = -camPos[0] / dist, fy = -camPos[1] / dist, fz = -camPos[2] / dist;
  rotation = (float)std::asin(std::clamp(fx, -1.0, 1.0));
  pitch    = (float)std::atan2(-fy, -fz);
  roll     = 0.0f;
  syncMatrixFromEuler();
  zoom = fovDeg;
  RenderedObject::sZNear = (float)(dist * 1e-4);
  RenderedObject::sZFar  = (float)(dist * 1e4);
  fbWidth = w; fbHeight = h;
  rayTracerView = false; realisticRasterView = true;

  rimClouds.clear();
  rimOccluders.clear();
  explorePreviewPass = true;                 // Snap exposure: a still, not part of the live transition
  CineBeginIfActive(cloudPreviewFBO, w, h);
  if (!cineActive) {
    glBindFramebuffer(GL_FRAMEBUFFER, cloudPreviewFBO);
    glViewport(0, 0, w, h);
    ClearSceneTarget();
  }
  return true;
}

void Renderer::EndCloudPreviewPass() {
  CineResolveIfActive();
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  int w = 0, h = 0;
  glfwGetFramebufferSize(window, &w, &h);
  glViewport(0, 0, w, h);

  for (int i = 0; i < 3; ++i) { gCamAnchor[i] = epSavedAnchor[i]; cameraTranslate[i] = epSavedTranslate[i]; }
  for (int i = 0; i < 9; ++i) { camMatrix[i] = epSavedCamMatrix[i]; gViewRotD[i] = epSavedViewRot[i]; }
  rotation = epSavedRotation; pitch = epSavedPitch; roll = epSavedRoll; zoom = epSavedZoom;
  RenderedObject::sZNear = epSavedNear; RenderedObject::sZFar = epSavedFar;
  fbWidth = cpSavedFbW; fbHeight = cpSavedFbH;
  rayTracerView = cpSavedRt; realisticRasterView = cpSavedRaster;

  rimClouds.clear();
  rimOccluders.clear();
  explorePreviewPass = false;
}

void Renderer::EndExplorePreviewPass() {
  CineResolveIfActive();                     // tonemaps into explorePreviewFBO (Snap exposure)
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  int w = 0, h = 0;
  glfwGetFramebufferSize(window, &w, &h);
  glViewport(0, 0, w, h);

  for (int i = 0; i < 3; ++i) { gCamAnchor[i] = epSavedAnchor[i]; cameraTranslate[i] = epSavedTranslate[i]; }
  for (int i = 0; i < 9; ++i) { camMatrix[i] = epSavedCamMatrix[i]; gViewRotD[i] = epSavedViewRot[i]; }
  rotation = epSavedRotation; pitch = epSavedPitch; roll = epSavedRoll; zoom = epSavedZoom;
  RenderedObject::sZNear = epSavedNear; RenderedObject::sZFar = epSavedFar;

  rimClouds.clear();
  rimOccluders.clear();
  explorePreviewPass = false;
  explorePreviewReady = true;
}
