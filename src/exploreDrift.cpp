// Idle drift: left alone in exploration with time paused, the camera drifts
// round whatever is nearest, slowly, with the UI put away, and the first touch
// of a key, button, wheel or the mouse gives everything back where it is.
#include "renderer.h"
#include "cloudObject.h"
#include "physicsObject.h"
#include "imgui.h"

#include <GLFW/glfw3.h>
#include <algorithm>
#include <cmath>

static bool LiveBody(const PhysicsObject& o) { return !(o.inertSlot() || o.renderedObject.inert); }   // as explorationMap.cpp

namespace {

constexpr double kIdleSeconds = 20.0;   // how long nothing happens before it starts
constexpr double kEaseIn      = 7.0;    // seconds to come up to speed and turn to the subject

double Smooth(double x) { x = std::clamp(x, 0.0, 1.0); return x * x * (3.0 - 2.0 * x); }

dvec3  Add(dvec3 a, dvec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
dvec3  Sub(dvec3 a, dvec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
dvec3  Mul(dvec3 a, double k) { return {a.x * k, a.y * k, a.z * k}; }
double Dot(dvec3 a, dvec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
dvec3  Cross(dvec3 a, dvec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
double Len(dvec3 a) { return std::sqrt(Dot(a, a)); }
dvec3  Norm(dvec3 a) { const double l = Len(a); return l > 0.0 ? Mul(a, 1.0 / l) : dvec3{0, 0, 0}; }

dvec3 Turn(dvec3 v, dvec3 ax, double a) {          // v turned about the unit axis by a (Rodrigues)
  const double c = std::cos(a), s = std::sin(a);
  return Add(Add(Mul(v, c), Mul(Cross(ax, v), s)), Mul(ax, Dot(ax, v) * (1.0 - c)));
}

// The view looking along f with up as near to `up` as it can be: rows right, up, back.
void LookRows(dvec3 f, dvec3 up, double m[9]) {
  f = Norm(f);
  dvec3 r = Cross(f, up);
  if (Len(r) < 1e-9) r = Cross(f, dvec3{0.0, 0.0, 1.0});
  r = Norm(r);
  const dvec3 u = Cross(r, f);
  m[0] = r.x; m[1] = r.y; m[2] = r.z;
  m[3] = u.x; m[4] = u.y; m[5] = u.z;
  m[6] = -f.x; m[7] = -f.y; m[8] = -f.z;
}

}  // namespace

bool Renderer::ExploreInputNow() {
  if (!window) return false;
  bool any = false;
  // M only shows or hides the UI: it is not a move, and the drift goes on.
  for (int k = GLFW_KEY_SPACE; k <= GLFW_KEY_LAST && !any; ++k) any = k != GLFW_KEY_M && glfwGetKey(window, k) == GLFW_PRESS;
  for (int b = 0; b <= GLFW_MOUSE_BUTTON_LAST && !any; ++b) any = glfwGetMouseButton(window, b) == GLFW_PRESS;
  double x = 0.0, y = 0.0;
  glfwGetCursorPos(window, &x, &y);
  if (std::abs(x - drift.cx) > 0.5 || std::abs(y - drift.cy) > 0.5) any = any || drift.cx > -1e8;
  drift.cx = x; drift.cy = y;
  if (scrollEvents != drift.scroll) { drift.scroll = scrollEvents; any = true; }
  return any;
}

void Renderer::StepExploreDrift(std::vector<PhysicsObject>& physicsObjects,
                                std::vector<std::unique_ptr<CloudObject>>& clouds) {
  const double dt = std::clamp((double)ImGui::GetIO().DeltaTime, 0.0, 0.1);
  const bool input = ExploreInputNow();
  // Only while there is nothing to wait for: no trip, no turn to a pick,
  // nothing open, not on the ground, not recording, keys not flying the camera.
  const bool trip = exploreTripActive();
  const bool arrived = drift.tripWas && !trip;   // a trip (there or back) ended this frame
  drift.tripWas = trip;
  const bool base = exploring() && exploreFlying() && !landed && !trip && !frameCamKeyed &&
                    !aimActive && !exploreSearchOpen && !exploreMenuOpen && !launchMenu &&
                    !recording && !ExploreRecording();
  // The drift after a trip keeps going with time playing; the idle one (which
  // hides the UI) is only for a still scene.
  const bool allowed = base && (paused || (drift.on && !drift.hid) || arrived);
  auto stop = [&] {
    if (!drift.on) return;
    drift.on = false;
    if (drift.hid && drift.atlasWas && !atlasVisible) { atlasVisible = true; atlasShownAt = ImGui::GetTime(); }
  };
  if ((input && !arrived) || !allowed) { stop(); drift.idle = 0.0; return; }
  drift.idle += dt;
  if (arrived) drift.idle = 0.0;

  // The UI shown again by hand (M) while drifting: it is the user's now, and
  // stopping leaves it as they set it.
  if (drift.on && drift.hid && atlasVisible) drift.hid = false;
  // Left alone long enough, a drift begun by a trip puts the UI away too.
  if (drift.on && !drift.hid && paused && drift.idle >= kIdleSeconds) {
    drift.hid = true; drift.atlasWas = atlasVisible; atlasVisible = false;
  }

  if (!drift.on) {
    if (!arrived && (drift.idle < kIdleSeconds || !paused)) return;
    // The subject: what looks largest. A body as wide as a degree and a half
    // is circled; else the cloud whose reach is around or near the camera;
    // else (or inside a cloud) the view turns slowly where it is.
    bool lowOver = false;                   // within 5% of a body's radius of its surface
    double bestK = 0.0; int bestObj = -1; dvec3 bestRel{0, 0, 0};
    for (int i = 0; i < (int)physicsObjects.size(); ++i) {
      PhysicsObject& o = physicsObjects[(size_t)i];
      if (!LiveBody(o) || o.catalogueStar()) continue;
      dvec3 origin, offset; float effR = 0.0f;
      if (!ExploreTarget(physicsObjects, clouds, i, -1, origin, offset, effR) || effR <= 0.0f) continue;
      const dvec3 rel = CameraRelative(origin, offset);
      const double d = Len(rel), k = (double)effR / std::max(d, 1e-30);
      if (d <= (double)effR * 1.05) lowOver = true;
      else if (k > bestK) { bestK = k; bestObj = i; bestRel = rel; }
    }
    drift.mode = 3;
    // Just arrived: what the trip went to, whatever else is in the view.
    bool chosen = false;
    if (arrived && !lowOver) {
      dvec3 origin, offset; float effR = 0.0f;
      if (exploreLockObj >= 0 && exploreLockObj < (int)physicsObjects.size() &&
          LiveBody(physicsObjects[(size_t)exploreLockObj]) &&
          ExploreTarget(physicsObjects, clouds, exploreLockObj, -1, origin, offset, effR) && effR > 0.0f) {
        const dvec3 rel = CameraRelative(origin, offset);
        if (Len(rel) > (double)effR * 1.05) { drift.mode = 1; drift.obj = exploreLockObj; drift.cloud = -1; bestRel = rel; chosen = true; }
      } else if (FrameCloud() >= 0 && FrameCloud() < (int)clouds.size() && clouds[(size_t)FrameCloud()] &&
                 ExploreTarget(physicsObjects, clouds, -1, FrameCloud(), origin, offset, effR) && effR > 0.0f) {
        const dvec3 rel = CameraRelative(origin, offset);
        if (Len(rel) > 0.0) { drift.mode = 2; drift.cloud = FrameCloud(); drift.obj = -1; bestRel = rel; chosen = true; }
      }
    }
    // Low over a world (the ground view's reach) a circle at one height could
    // meet a mountain: sway in place there instead.
    if (chosen) {}
    else if (lowOver) drift.mode = 3;
    else if (bestK > 0.026) { drift.mode = 1; drift.obj = bestObj; drift.cloud = -1; }
    else {
      double cK = 0.0; int ci = -1; dvec3 cRel{0, 0, 0};
      for (int i = 0; i < (int)clouds.size(); ++i) {
        if (!clouds[(size_t)i]) continue;
        dvec3 origin, offset; float effR = 0.0f;
        if (!ExploreTarget(physicsObjects, clouds, -1, i, origin, offset, effR) || effR <= 0.0f) continue;
        const dvec3 rel = CameraRelative(origin, offset);
        const double k = (double)effR / std::max(Len(rel), 1e-30);
        if (k > cK) { cK = k; ci = i; cRel = rel; }
      }
      // A cloud that fills a good part of the view, from outside it or from
      // anywhere but deep inside: round its middle. Deep inside there is no
      // outside to see it from: look round where you are.
      if (ci >= 0 && cK > 0.15 && cK < 2.0) { drift.mode = 2; drift.cloud = ci; drift.obj = -1; bestRel = cRel; }
    }
    drift.on = true;
    drift.t = 0.0;
    drift.dir = 1.0;
    for (int i = 0; i < 9; ++i) drift.rot0[i] = gViewRotD[i];
    drift.axis = Norm(dvec3{gViewRotD[3], gViewRotD[4], gViewRotD[5]});   // the view's up
    if (drift.mode != 3) {
      drift.off  = Mul(bestRel, -1.0);
      drift.dist = Len(drift.off);
      drift.minDist = drift.dist;               // never nearer than it began: the subject cannot be met
      // One turn in about four minutes round a body, seven round a galaxy.
      drift.rate = 2.0 * M_PI / (drift.mode == 1 ? 240.0 : 420.0);
    } else {
      drift.rate = 2.0 * M_PI / 360.0;          // looking round in place: a turn in six minutes
    }
    drift.hid = !arrived;                         // a trip's drift leaves the UI as it is
    if (drift.hid) { drift.atlasWas = atlasVisible; atlasVisible = false; }
  }

  drift.t += dt;
  const double t = drift.t, ramp = Smooth(t / kEaseIn);

  if (drift.mode == 3) {
    // Turn about the view's own up, with a slow nod, from the view it began at.
    // A slow sway left and right that comes back, not a turn away for good.
    const double yaw = 0.40 * std::sin(2.0 * M_PI * t / 150.0) * ramp;
    const double nod = 0.06 * std::sin(2.0 * M_PI * t / 95.0) * ramp;
    const dvec3 f0{-drift.rot0[6], -drift.rot0[7], -drift.rot0[8]};
    const dvec3 r0{drift.rot0[0], drift.rot0[1], drift.rot0[2]};
    dvec3 f = Turn(f0, drift.axis, yaw);
    f = Turn(f, Norm(Turn(r0, drift.axis, yaw)), nod);
    double m[9];
    LookRows(f, drift.axis, m);
    SetCameraMatrixD(m);
    invalidateZoomAnchor();
    rtDirty = true;
    return;
  }

  // Round the subject: the camera keeps its distance (a little further now and
  // then, never nearer than where it began), goes round the view's up, rises
  // and sinks a few degrees. The view turns WITH it, so the subject stays where
  // it was in the frame; only one near an edge is eased further in.
  dvec3 origin, offset; float effR = 0.0f;
  if (!ExploreTarget(physicsObjects, clouds, drift.obj, drift.cloud, origin, offset, effR)) { stop(); drift.idle = 0.0; return; }
  const dvec3 relNow = CameraRelative(origin, offset);          // the subject from the camera, now

  const double step = drift.rate * ramp * dt * drift.dir;
  dvec3 off = Turn(drift.off, drift.axis, step);
  const double rise = 0.07 * std::sin(2.0 * M_PI * t / 110.0) * ramp;   // radians above and below where it began
  const double riseWas = 0.07 * std::sin(2.0 * M_PI * (t - dt) / 110.0) * Smooth((t - dt) / kEaseIn);
  const dvec3 side = Norm(Cross(drift.axis, off));
  if (Len(side) > 0.0) off = Turn(off, side, -(rise - riseWas));
  const double want = std::max(drift.minDist, drift.dist * (1.0 + 0.05 * (1.0 - std::cos(2.0 * M_PI * t / 80.0))));
  off = Mul(Norm(off), want);

  // Nothing else may be passed through: if the next place is inside another
  // body's reach, go back the other way.
  {
    const dvec3 subjFromCam = relNow;
    const dvec3 camNew = Add(subjFromCam, off);                  // the camera's move, in camera-relative terms
    bool blocked = false;
    for (int i = 0; i < (int)physicsObjects.size() && !blocked; ++i) {
      if (i == drift.obj) continue;
      PhysicsObject& o = physicsObjects[(size_t)i];
      if (!LiveBody(o)) continue;
      const double r = (double)o.renderRadius() * activeSizeExag();
      if (r <= 0.0) continue;
      const dvec3 p = CameraRelative(o.data.position, o.localOffset);
      const dvec3 d = Sub(p, camNew);
      blocked = Dot(d, d) < (r * 1.6) * (r * 1.6);
    }
    if (blocked) { drift.dir = -drift.dir; off = drift.off; }
  }
  // The view turns as the camera went round: the turn that takes the old
  // offset's direction to the new one, applied to the view's three axes.
  double m[9];
  for (int i = 0; i < 9; ++i) m[i] = gViewRotD[i];
  {
    const dvec3 a = Norm(drift.off), b = Norm(off), c = Cross(a, b);
    const double sn = Len(c), ang = std::atan2(sn, Dot(a, b));
    if (sn > 1e-12)
      for (int r = 0; r < 3; ++r) {
        const dvec3 v = Turn(dvec3{m[r * 3], m[r * 3 + 1], m[r * 3 + 2]}, Mul(c, 1.0 / sn), ang);
        m[r * 3] = v.x; m[r * 3 + 1] = v.y; m[r * 3 + 2] = v.z;
      }
  }
  drift.off = off;

  // Move: the subject is to be at -off from the camera; shift the camera by
  // the difference (camera-relative, so nothing large is added to anything small).
  const dvec3 wantRel = Mul(off, -1.0);
  const dvec3 move = Sub(wantRel, relNow);
  cameraTranslate[0] += move.x; cameraTranslate[1] += move.y; cameraTranslate[2] += move.z;

  // Framing: a subject further from the middle than about half the view is
  // brought in, slowly, to there, never further.
  {
    const dvec3 f{-m[6], -m[7], -m[8]}, d = Norm(wantRel), c = Cross(f, d);
    const double off0 = std::atan2(Len(c), Dot(f, d));
    const double half = (double)zoom * M_PI / 360.0;              // half the view's height, radians
    const double over = off0 - 0.5 * half;
    if (over > 0.0 && Len(c) > 1e-12) {
      const double turn = std::min(over, (0.05 + 0.4 * over) * dt);
      for (int r = 0; r < 3; ++r) {
        const dvec3 v = Turn(dvec3{m[r * 3], m[r * 3 + 1], m[r * 3 + 2]}, Norm(c), turn);
        m[r * 3] = v.x; m[r * 3 + 1] = v.y; m[r * 3 + 2] = v.z;
      }
    }
  }
  SetCameraMatrixD(m);
  invalidateZoomAnchor();
  rtDirty = true;
}
