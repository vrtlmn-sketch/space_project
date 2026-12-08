#include "renderer.h"
#include "landing.h"
#include "physicsObject.h"
#include "units.h"
#include "imgui.h"
#include <GLFW/glfw3.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>

// ─── Landing: standing on a planet ───────────────────────────────────────────
// Look at a body in exploration and press l. The camera is put on its surface
// and from then on is OWNED here: its place in space is recomputed every frame
// from the body's position and rotation (so it rides along if time is running),
// and the mouse and WASD walk it over the site's ground. The space renderer
// draws everything except the body you are standing on; the ground goes on top
// (LandingSite::Render). l again leaves, back to where you were.
namespace {
LandingSite gSite;

// The colour of a texture at (u, v), read from a small mip.
bool TexelAt(GLuint tex, double u, double v, vec3& out) {
  if (!tex) return false;
  glBindTexture(GL_TEXTURE_2D, tex);
  GLint w = 0, h = 0, level = 0;
  glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &w);
  glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &h);
  while (w > 1024 && h > 1) { w /= 2; h /= 2; ++level; }
  GLint lw = 0, lh = 0;
  glGetTexLevelParameteriv(GL_TEXTURE_2D, level, GL_TEXTURE_WIDTH, &lw);
  glGetTexLevelParameteriv(GL_TEXTURE_2D, level, GL_TEXTURE_HEIGHT, &lh);
  if (lw <= 0 || lh <= 0) return false;
  std::vector<unsigned char> px((size_t)lw * (size_t)lh * 4);
  glPixelStorei(GL_PACK_ALIGNMENT, 1);
  glGetTexImage(GL_TEXTURE_2D, level, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
  glPixelStorei(GL_PACK_ALIGNMENT, 4);
  const int x = std::clamp((int)(u * lw), 0, lw - 1), y = std::clamp((int)(v * lh), 0, lh - 1);
  const unsigned char* p = &px[((size_t)y * (size_t)lw + (size_t)x) * 4];
  out = vec3{ (float)p[0] / 255.0f, (float)p[1] / 255.0f, (float)p[2] / 255.0f };
  return true;
}
dvec3 Cross(const dvec3& a, const dvec3& b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
double Dot(const dvec3& a, const dvec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
dvec3 Norm(const dvec3& a) { const double l = std::sqrt(Dot(a, a)); return l > 0 ? dvec3{ a.x / l, a.y / l, a.z / l } : dvec3{0, 1, 0}; }
dvec3 Mul(const double R[9], const dvec3& v) {
  return { R[0] * v.x + R[1] * v.y + R[2] * v.z, R[3] * v.x + R[4] * v.y + R[5] * v.z, R[6] * v.x + R[7] * v.y + R[8] * v.z };
}
dvec3 MulT(const double R[9], const dvec3& v) {
  return { R[0] * v.x + R[3] * v.y + R[6] * v.z, R[1] * v.x + R[4] * v.y + R[7] * v.z, R[2] * v.x + R[5] * v.y + R[8] * v.z };
}
bool CanLandOn(const PhysicsObject& o) {
  if (o.inertSlot()) return false;
  return o.shaderType == ObjectType::Planet || o.shaderType == ObjectType::SmallBody;
}
}  // namespace

bool Renderer::CanLand(const PhysicsObject& o) const {
  return CanLandOn(o) && o.surface.bands <= 0.5f && (double)o.renderRadius() * units::kKmPerAU * 1000.0 <= 1.5e7;
}

// The site's frame in space this frame: up, east and south as world vectors.
void Renderer::LandingAxes(const PhysicsObject& o, dvec3& up, dvec3& east, dvec3& south) const {
  double R[9];
  EulerDegToMat3d(o.renderedObject.rotationDeg, R);
  up = Mul(R, landP0); east = Mul(R, landE);
  const dvec3 n = Mul(R, landN);
  south = dvec3{ -n.x, -n.y, -n.z };
}

// What the camera is aimed at: the nearest landable body its forward ray hits.
int Renderer::LandingPick(std::vector<PhysicsObject>& physicsObjects, dvec3& dirWorld) const {
  const dvec3 fwd{ -(double)camMatrix[6], -(double)camMatrix[7], -(double)camMatrix[8] };
  int best = -1; double bestT = 1e300;
  for (int i = 0; i < (int)physicsObjects.size(); ++i) {
    const PhysicsObject& o = physicsObjects[(size_t)i];
    if (!CanLandOn(o)) continue;
    const dvec3 c = CameraRelative(o.renderedObject.coordinates, o.renderedObject.localOffset);
    const double r = (double)o.renderRadius() * (double)activeSizeExag();
    const double b = Dot(c, fwd), disc = b * b - (Dot(c, c) - r * r);
    if (disc < 0.0 || b < 0.0) continue;
    const double t = b - std::sqrt(disc);
    if (t > 0.0 && t < bestT) {
      bestT = t; best = i;
      dirWorld = Norm(dvec3{ fwd.x * t - c.x, fwd.y * t - c.y, fwd.z * t - c.z });
    }
  }
  return best;
}

bool Renderer::LandOn(std::vector<PhysicsObject>& physicsObjects, int idx, const dvec3& dirWorld) {
  if (idx < 0 || idx >= (int)physicsObjects.size()) return false;
  PhysicsObject& o = physicsObjects[(size_t)idx];
  const double radiusM = (double)o.renderRadius() * units::kKmPerAU * 1000.0;
  if (o.surface.bands > 0.5f || radiusM > 1.5e7) {
    landMessage = o.name + " has no ground to stand on";
    landMessageAt = ImGui::GetTime();
    return false;
  }
  double R[9];
  EulerDegToMat3d(o.renderedObject.rotationDeg, R);
  LandInputs in;
  in.p0 = Norm(MulT(R, dirWorld));
  dvec3 e = Cross(dvec3{0, 1, 0}, in.p0);
  if (Dot(e, e) < 1e-10) e = dvec3{1, 0, 0};
  in.east  = Norm(e);
  in.north = Norm(Cross(in.p0, in.east));
  in.recipe  = o.surface;
  in.radiusM = radiusM;
  in.hasAir  = o.atmosphereEnabled;
  landHasAir = in.hasAir;
  in.seed    = o.surface.seed * 2654435761u
             + (uint32_t)(std::fabs(in.p0.x) * 9.1e5) + (uint32_t)(std::fabs(in.p0.y) * 7.3e5) + (uint32_t)(std::fabs(in.p0.z) * 5.7e5);
  RenderedObject& ro = o.renderedObject;
  in.planetTex   = ro.textureLoaded() ? ro.textureHandle() : 0;
  in.planetColor = ro.hasMeanColor() ? ro.meanColor : o.data.color;
  double u = std::atan2(in.p0.z, in.p0.x) / 6.283185307179586;
  if (u < 0.0) u += 1.0;
  const double v = std::acos(std::clamp(in.p0.y, -1.0, 1.0)) / 3.141592653589793;
  vec3 here;
  if (TexelAt(in.planetTex, u, v, here)) {
    in.planetColor = here;
    // A picture of a planet says where its seas are; the recipe does not know.
    const bool pictured = o.surfaceBakedHash == 0;
    const float lum = here.x * 0.299f + here.y * 0.587f + here.z * 0.114f;
    if (pictured && here.z - std::max(here.x, here.y) > 0.06f && lum < 0.5f && o.atmosphereEnabled) in.ocean = true;
  }
  if (o.surfaceBakedHash != 0 && o.surface.ice > 0.001f) {
    const float t = std::clamp(((float)std::fabs(in.p0.y) - (1.0f - o.surface.ice)) / 0.06f, 0.0f, 1.0f);
    in.ice = t * t * (3.0f - 2.0f * t);
  }
  if (!gSite.Build(in)) {
    landMessage = "Could not build the landing site";
    landMessageAt = ImGui::GetTime();
    return false;
  }
  if (!landed) {
    for (int i = 0; i < 3; ++i) landSavedTranslate[i] = cameraTranslate[i] - gCamAnchor[i];
    std::memcpy(landSavedMatrix, camMatrix, sizeof(camMatrix));
    landSavedZoom = zoom;
  }
  landP0 = in.p0; landE = in.east; landN = in.north;
  landObj = idx; landed = true;
  landPos[0] = 0.0; landPos[2] = 0.0;
  landPos[1] = (double)gSite.Height(0.0, 0.0) + landEyeM;
  landYaw = 0.0f; landPitch = -0.04f;
  if (zoom < 20.0f || zoom > 90.0f) zoom = 60.0f;
  // The lowest ground within reach: the camera is kept above the planet's
  // sphere by at least this much, whatever hollow it walks into.
  double lo = 0.0;
  const double lim = std::min(gSite.WalkLimit(), 4000.0);
  for (int j = -8; j <= 8; ++j) for (int i = -8; i <= 8; ++i)
    lo = std::min(lo, (double)gSite.Height(lim * i / 8.0, lim * j / 8.0));
  landDatumM = lo;
  landName = o.name;
  landMessageAt = -1.0;
  return true;
}

void Renderer::LeaveLanding(std::vector<PhysicsObject>& physicsObjects, bool stayHere) {
  if (!landed) return;
  if (landObj >= 0 && landObj < (int)physicsObjects.size())
    physicsObjects[(size_t)landObj].renderedObject.landedHide = false;
  // Travelling on from the ground starts from where you stand, not from where you came.
  if (!stayHere) {
    for (int i = 0; i < 3; ++i) cameraTranslate[i] = landSavedTranslate[i] + gCamAnchor[i];
    SetCameraMatrix(landSavedMatrix);
  }
  zoom = landSavedZoom;
  landed = false; landObj = -1;
  gSite.Destroy();
}

// l pressed: land on what is ahead, or leave.
void Renderer::HandleLandRequest(std::vector<PhysicsObject>& physicsObjects) {
  if (landed && (landObj < 0 || landObj >= (int)physicsObjects.size() || !CanLandOn(physicsObjects[(size_t)landObj])))
    LeaveLanding(physicsObjects);
  if (landed && !exploring() && !landHeadless) LeaveLanding(physicsObjects);
  if (landRequest == 0) return;
  landRequest = 0;
  if (landed) { LeaveLanding(physicsObjects); return; }
  dvec3 dir;
  int idx = LandingPick(physicsObjects, dir);
  // Nothing dead ahead: the highlighted body, at the point facing you.
  if (idx < 0 && landHintObj >= 0 && landHintObj < (int)physicsObjects.size()) {
    const PhysicsObject& h = physicsObjects[(size_t)landHintObj];
    const dvec3 c = CameraRelative(h.renderedObject.coordinates, h.renderedObject.localOffset);
    idx = landHintObj;
    dir = Norm(dvec3{ -c.x, -c.y, -c.z });
  }
  if (idx < 0) {
    landMessage = "Look at a planet or moon to land on it";
    landMessageAt = ImGui::GetTime();
    return;
  }
  LandOn(physicsObjects, idx, dir);
}

// Walk, then put the space camera where the walker stands.
void Renderer::StepLanding(std::vector<PhysicsObject>& physicsObjects) {
  if (!landed || landObj < 0 || landObj >= (int)physicsObjects.size()) return;
  PhysicsObject& o = physicsObjects[(size_t)landObj];
  o.renderedObject.landedHide = true;
  ImGuiIO& io = ImGui::GetIO();
  const float dt = std::clamp(io.DeltaTime, 0.0f, 0.1f);

  if (exploreFlying() && !io.WantTextInput) {
    if (flightCaptured) {
      double x, y;
      glfwGetCursorPos(window, &x, &y);
      const double dx = x - flightLastX, dy = y - flightLastY;
      flightLastX = x; flightLastY = y;
      const float sens = 0.0026f * std::clamp(zoom / 60.0f, 0.05f, 1.5f);
      landYaw   += (float)dx * sens;
      landPitch -= (float)dy * sens;
    }
    const float rs = 1.4f * dt * std::clamp(zoom / 60.0f, 0.05f, 1.5f);
    if (glfwGetKey(window, GLFW_KEY_LEFT)  == GLFW_PRESS) landYaw   -= rs;
    if (glfwGetKey(window, GLFW_KEY_RIGHT) == GLFW_PRESS) landYaw   += rs;
    if (glfwGetKey(window, GLFW_KEY_UP)    == GLFW_PRESS) landPitch += rs;
    if (glfwGetKey(window, GLFW_KEY_DOWN)  == GLFW_PRESS) landPitch -= rs;
    landPitch = std::clamp(landPitch, -1.5f, 1.5f);
    double fwd = 0.0, side = 0.0;
    if (glfwGetKey(window, GLFW_KEY_W) == GLFW_PRESS) fwd  += 1.0;
    if (glfwGetKey(window, GLFW_KEY_S) == GLFW_PRESS) fwd  -= 1.0;
    if (glfwGetKey(window, GLFW_KEY_D) == GLFW_PRESS) side += 1.0;
    if (glfwGetKey(window, GLFW_KEY_A) == GLFW_PRESS) side -= 1.0;
    double speed = 1.5;                                                   // a walk
    if (glfwGetKey(window, GLFW_KEY_LEFT_SHIFT) == GLFW_PRESS) speed = 9.0;
    if (glfwGetKey(window, GLFW_KEY_LEFT_CONTROL) == GLFW_PRESS) speed = 60.0;
    const double cy = std::cos((double)landYaw), sy = std::sin((double)landYaw);
    landPos[0] += (sy * fwd + cy * side) * speed * dt;
    landPos[2] += (-cy * fwd + sy * side) * speed * dt;
    const double lim = gSite.WalkLimit();
    landPos[0] = std::clamp(landPos[0], -lim, lim);
    landPos[2] = std::clamp(landPos[2], -lim, lim);
    if (std::abs(zoomScrollAccum) > 1e-4) {
      zoom = std::clamp(zoom * (float)std::exp(-zoomScrollAccum * 0.08), 4.0f, 100.0f);
      zoomScrollAccum = 0.0;
    }
  }
  // Feet follow the ground; the eye eases to it so small bumps do not jolt.
  const double want = (double)gSite.Height(landPos[0], landPos[2]) + landEyeM;
  const double k = landHeadless ? 1.0 : 1.0 - std::exp(-(double)dt * 14.0);
  landPos[1] += (want - landPos[1]) * k;

  dvec3 up, east, south;
  LandingAxes(o, up, east, south);
  const double exag   = (double)activeSizeExag();
  const double mToAU  = exag / (units::kKmPerAU * 1000.0);
  const double altM   = std::max(landPos[1] - landDatumM, 1.0);
  const double rAU    = (double)o.renderRadius() * exag + altM * mToAU;
  const dvec3& C = o.renderedObject.coordinates;
  const dvec3& Lo = o.renderedObject.localOffset;
  const double off[3] = { up.x * rAU + (east.x * landPos[0] + south.x * landPos[2]) * mToAU,
                          up.y * rAU + (east.y * landPos[0] + south.y * landPos[2]) * mToAU,
                          up.z * rAU + (east.z * landPos[0] + south.z * landPos[2]) * mToAU };
  cameraTranslate[0] = -((C.x - gCamAnchor[0]) + Lo.x + off[0]);
  cameraTranslate[1] = -((C.y - gCamAnchor[1]) + Lo.y + off[1]);
  cameraTranslate[2] = -((C.z - gCamAnchor[2]) + Lo.z + off[2]);

  float lv[9];
  LandingView(lv);
  double m[9];
  for (int r = 0; r < 3; ++r) {
    const double vx = lv[r * 3], vy = lv[r * 3 + 1], vz = lv[r * 3 + 2];
    m[r * 3]     = east.x * vx + up.x * vy + south.x * vz;
    m[r * 3 + 1] = east.y * vx + up.y * vy + south.y * vz;
    m[r * 3 + 2] = east.z * vx + up.z * vy + south.z * vz;
  }
  SetCameraMatrixD(m);
}

// Local (east, up, south) -> view, rows right / up / back.
void Renderer::LandingView(float out[9]) const {
  const float cy = std::cos(landYaw), sy = std::sin(landYaw), cp = std::cos(landPitch), sp = std::sin(landPitch);
  const float right[3] = { cy, 0.0f, sy };
  const float back[3]  = { -sy * cp, -sp, cy * cp };
  const float up[3]    = { back[1] * right[2] - back[2] * right[1], back[2] * right[0] - back[0] * right[2],
                           back[0] * right[1] - back[1] * right[0] };
  for (int i = 0; i < 3; ++i) { out[i] = right[i]; out[3 + i] = up[i]; out[6 + i] = back[i]; }
}

void Renderer::DrawLanding(std::vector<PhysicsObject>& physicsObjects) {
  if (!landed || rayTracerView || !realisticRasterView || !gSite.Ready()) return;
  if (landObj < 0 || landObj >= (int)physicsObjects.size()) return;
  PhysicsObject& o = physicsObjects[(size_t)landObj];
  RenderedObject& ro = o.renderedObject;
  NoteLitBodyForExposure(ro);

  LandFrame f;
  f.camSite[0] = landPos[0]; f.camSite[1] = landPos[1]; f.camSite[2] = landPos[2];
  LandingView(f.view);
  f.fovYRad = zoom * 3.14159265f / 180.0f;
  GLint fbo = 0, vp[4];
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &fbo);
  glGetIntegerv(GL_VIEWPORT, vp);
  f.targetFbo = (unsigned)fbo; f.targetW = std::max(vp[2], 1); f.targetH = std::max(vp[3], 1);
  f.camAltM = (float)std::max(landPos[1] - landDatumM, 1.0);
  f.debug = landDebug;

  dvec3 up, east, south;
  LandingAxes(o, up, east, south);
  const int nL = (int)std::min(ro.litPositions.size(), ro.litColors.size());
  // Brightest first: that one casts the shadows.
  int order[8]; double power[8]; int n = std::min(nL, 8);
  for (int i = 0; i < n; ++i) {
    const vec3& p = ro.litPositions[(size_t)i]; const vec3& c = ro.litColors[(size_t)i];
    const double d2 = std::max((double)p.x * p.x + (double)p.y * p.y + (double)p.z * p.z, 1e-12);
    power[i] = std::max({ c.x, c.y, c.z }) / d2; order[i] = i;
  }
  std::sort(order, order + n, [&](int a, int b) { return power[a] > power[b]; });
  f.sunDir = vec3{0.3f, 0.8f, 0.5f}; f.sunCol = vec3{1, 1, 1};
  for (int k = 0; k < n && k < 4; ++k) {
    const vec3& p = ro.litPositions[(size_t)order[k]]; const vec3& c = ro.litColors[(size_t)order[k]];
    const dvec3 w{ p.x, p.y, p.z };
    const double d2 = std::max(Dot(w, w), 1e-12);
    const dvec3 dw = Norm(w);
    const vec3 dl{ (float)Dot(dw, east), (float)Dot(dw, up), (float)Dot(dw, south) };
    const vec3 rad{ (float)(c.x / d2), (float)(c.y / d2), (float)(c.z / d2) };
    if (k == 0) {
      f.sunDir = dl; f.sunCol = rad;
      // how wide that star is from here, for the softness of shadow edges
      for (const PhysicsObject& s : physicsObjects) {
        if (s.shaderType != ObjectType::Star || s.inertSlot()) continue;
        const dvec3 sp = CameraRelative(s.renderedObject.coordinates, s.renderedObject.localOffset);
        const dvec3 df{ sp.x - w.x, sp.y - w.y, sp.z - w.z };
        if (Dot(df, df) < d2 * 1e-6) { f.sunSize = (float)(2.0 * (double)s.renderRadius() / std::sqrt(d2)); break; }
      }
    } else {
      f.fillDir[f.fillCount] = dl; f.fillCol[f.fillCount] = rad; ++f.fillCount;
    }
  }
  f.thickM    = (float)((double)o.atmosphereHeight * gSite.Inputs().radiusM);
  f.falloff   = o.atmosphereFalloff;
  f.intensity = o.atmosphereIntensity;
  f.scatter   = o.atmosphereScatter;
  if (o.cloudsEnabled && o.atmosphereEnabled) {
    f.cloudCover = o.cloudCoverage; f.cloudWhite = o.cloudWhiteness;
    f.cloudDrift = o.cloudPhase;    f.cloudSoft  = o.cloudSoftness;
    f.cloudTint  = gSite.Inputs().planetColor;
  }
  f.timeS = landHeadless ? 0.0f : (float)std::fmod(ImGui::GetTime(), 3600.0);
  gSite.Render(f);

  // A line of text, briefly: where you are, or why you could not land.
}

void Renderer::DrawLandingHud() {
  ImDrawList* dl = ImGui::GetForegroundDrawList();
  const ImVec2 ds = ImGui::GetIO().DisplaySize;
  auto line = [&](const std::string& t, float a) {
    const ImVec2 ts = ImGui::CalcTextSize(t.c_str());
    dl->AddText(ImVec2((ds.x - ts.x) * 0.5f, ds.y * 0.82f), IM_COL32(235, 235, 235, (int)(a * 235.0f)), t.c_str());
  };
  // Standing on a body: the way back stays on screen.
  if (landed && !landHeadless && exploreFlying()) { line("Info [i]   Leave [l]", 1.0f); return; }
  if (landMessageAt < 0.0) return;
  const double age = ImGui::GetTime() - landMessageAt;
  if (age > 4.0) return;
  line(landMessage, (float)std::clamp(std::min(age / 0.25, (4.0 - age) / 0.8), 0.0, 1.0));
}
