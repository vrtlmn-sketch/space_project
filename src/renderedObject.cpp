// object.cpp
#define STB_IMAGE_IMPLEMENTATION
#include <thread>
#include <string>
#include <chrono>
#include <stb_image.h>
#include "physicsObject.h"
#include "renderedObject.h"
#include "universeGen.h"
#include "units.h"
#include <cmath>
#include <cstring>
#include <iostream>
#include <cstdint>
#include <fstream>
#include <sstream>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <unordered_map>

// glGetUniformLocation is a string lookup inside the driver, and under Mesa's
// GL thread it also waits for every queued call to finish first. The cloud path
// made ~45 of them per cloud per frame, which with thousands of galaxies was
// most of the driver time. Locations never change for a linked program and
// programs live for the run (s_programCache), so remember them, keyed by the
// program and the address of the name literal.
static GLint ulocCached(GLuint program, const char* name)
{
  static std::unordered_map<uint64_t, GLint> cache;
  const uint64_t key = ((uint64_t)program << 48) ^ (uint64_t)(uintptr_t)name;
  auto it = cache.find(key);
  if (it != cache.end()) return it->second;
  const GLint loc = glGetUniformLocation(program, name);
  cache.emplace(key, loc);
  return loc;
}

float RenderedObject::sZNear = 0.001f;
double gCamAnchor[3] = {0.0, 0.0, 0.0};
bool gPerf = std::getenv("PERF") != nullptr;
namespace {
// PERF=2: the same table from the GPU's own clock (a timestamp asked for at
// every mark, read once a frame), so nothing is waited for between passes
// and a pass costs here what it costs in a real frame. PERF=1 finishes the
// GPU at every mark, which makes each pass cost more than it does.
const bool gPerfTs = []{ const char* e = std::getenv("PERF"); return e && std::atoi(e) == 2; }();
struct TsSpan { std::string name; int a, b; };
struct TsCount { std::string name; GLuint q, q2; };
std::vector<GLuint>  gTsQ;
std::vector<TsSpan>  gTsSpans;
std::vector<TsCount> gTsCounts;
int      gTsLast = -1;
GLuint64 gTsLastVal = 0;
int tsNow() { GLuint q = 0; glGenQueries(1, &q); glQueryCounter(q, GL_TIMESTAMP); gTsQ.push_back(q); return (int)gTsQ.size() - 1; }
struct PerfRow { std::string name; double sum = 0.0; long calls = 0; };
std::vector<PerfRow> gPerfRows;
double gPerfLast = 0.0;
int    gPerfFrames = 0;
double perfNow() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
long   gPerfFrameNo = 0;
// PERF_HITCH=<ms>: any single block that took longer is printed as it
// happens, with the frame it happened in. The averages hide these: one 300 ms
// stall in 60 frames reads as 5 ms.
const double gPerfHitch = []{ const char* e = std::getenv("PERF_HITCH"); return e ? std::atof(e) : 0.0; }();
void perfAdd(const std::string& n, double ms) {
  if (gPerfHitch > 0.0 && ms >= gPerfHitch && n != "(wait for display)")
    std::fprintf(stderr, "[hitch] frame %ld  %-34s %8.1f ms\n", gPerfFrameNo, n.c_str(), ms);
  for (auto& r : gPerfRows) if (r.name == n) { r.sum += ms; ++r.calls; return; }
  gPerfRows.push_back({n, ms, 1});
}
}
// STALL_DBG=<ms>: wall time between the frame's marks, with nothing waited
// for, printed for a frame in which one gap ran over that long. For a main
// thread that sat blocked (in the driver, mostly) with little work of its own.
static const double gStallMs = []{ const char* e = std::getenv("STALL_DBG"); return e ? std::atof(e) : 0.0; }();
static std::vector<std::pair<const char*, double>> gStallMarks;
static std::vector<std::pair<const char*, double>> gStallScopes;   // the timed blocks inside them that ran over a millisecond
void PerfMark(const char* name) {
  if (gStallMs > 0.0) {
    const double t = perfNow();
    if (!std::strcmp(name, "a: begin frame") || gStallMarks.size() > 200) {
      bool over = false;
      for (size_t i = 1; i < gStallMarks.size(); ++i) over = over || (gStallMarks[i].second - gStallMarks[i-1].second > gStallMs && std::strcmp(gStallMarks[i].first, "(wait for display)"));
      if (over && gPerfFrameNo > 120) {
        std::fprintf(stderr, "[stall] frame %ld:", gPerfFrameNo);
        for (size_t i = 1; i < gStallMarks.size(); ++i)
          if (gStallMarks[i].second - gStallMarks[i-1].second > 1.0) std::fprintf(stderr, "  %s %.1f", gStallMarks[i].first, gStallMarks[i].second - gStallMarks[i-1].second);
        if (!gStallScopes.empty()) std::fprintf(stderr, "  |");
        for (const auto& sc : gStallScopes) std::fprintf(stderr, "  %s %.1f", sc.first, sc.second);
        std::fprintf(stderr, "\n");
      }
      gStallMarks.clear();
      gStallScopes.clear();
    }
    gStallMarks.push_back({name, t});
  }
  if (!gPerf) return;
  if (gPerfTs) { const int i = tsNow(); gTsSpans.push_back({name, gTsLast, i}); gTsLast = i; return; }
  glFinish();
  const double t = perfNow();
  if (gPerfLast > 0.0) perfAdd(name, t - gPerfLast);
  gPerfLast = t;
}
PerfScope::PerfScope(const char* n) : name(n), t0(0.0) { if (gPerfTs) t0 = (double)tsNow(); else if (gPerf) { glFinish(); t0 = perfNow(); } else if (gStallMs > 0.0) t0 = perfNow(); }
PerfScope::~PerfScope() {
  if (!gPerf && gStallMs > 0.0) { const double d = perfNow() - t0; if (d > 1.0 && gStallScopes.size() < 64) gStallScopes.push_back({name, d}); return; }
  if (gPerfTs) gTsSpans.push_back({std::string("    ") + name, (int)t0, tsNow()});
  else if (gPerf) { glFinish(); perfAdd(std::string("    ") + name, perfNow() - t0); }
}
// Main thread only: the table it adds to is not shared, and a worker's time is
// not the frame's.
static const std::thread::id gPerfThread = std::this_thread::get_id();
PerfCpu::PerfCpu(const char* n) : name(n), t0(gPerf && std::this_thread::get_id() == gPerfThread ? perfNow() : -1.0) {}
PerfCpu::~PerfCpu() { if (t0 >= 0.0) perfAdd(std::string("    ") + name, perfNow() - t0); }
extern double gFrameGpuMs, gFrameCpuMs, gFrameBusyMs;
void PerfFrame() {
  ++gPerfFrameNo;
  static const bool fpsLog = std::getenv("FPS_LOG") != nullptr;
  if (fpsLog) {
    static double t0 = perfNow(), worst = 0.0, last = perfNow(); static int n = 0;
    const double now = perfNow(); worst = std::max(worst, now - last); last = now;
    static double gsum = 0.0, csum = 0.0, bsum = 0.0; gsum += gFrameGpuMs; csum += gFrameCpuMs; bsum += gFrameBusyMs;
    { static const double spike = []{ const char* e = std::getenv("FPS_SPIKES"); return e ? std::atof(e) : 0.0; }();
      static double prev = now; const double dt = now - prev; prev = now;
      if (spike > 0.0 && dt > spike && gPerfFrameNo > 120)
        std::fprintf(stderr, "[spike] frame %ld  %.1f ms  (cpu %.1f, working %.1f, gpu of a few frames ago %.1f)\n", gPerfFrameNo, dt, gFrameCpuMs, gFrameBusyMs, gFrameGpuMs); }
    if (n == 59) { std::fprintf(stderr, "[fps+] gpu %.2f ms, cpu %.2f ms, of it working %.2f ms\n", gsum / 60.0, csum / 60.0, bsum / 60.0); gsum = csum = bsum = 0.0; }
    if (++n == 60) { std::fprintf(stderr, "[fps] %.2f ms a frame (%.1f fps), worst %.1f ms\n", (now - t0) / 60.0, 60000.0 / (now - t0), worst); n = 0; t0 = now; worst = 0.0; }
  }
  if (gPerfTs) {
    std::vector<GLuint64> v(gTsQ.size());
    for (size_t i = 0; i < gTsQ.size(); ++i) glGetQueryObjectui64v(gTsQ[i], GL_QUERY_RESULT, &v[i]);
    for (const TsSpan& sp : gTsSpans) {
      const GLuint64 a = sp.a >= 0 ? v[(size_t)sp.a] : gTsLastVal, b = v[(size_t)sp.b];
      if (a != 0 && b >= a) perfAdd(sp.name, (double)(b - a) * 1e-6);
    }
    for (const TsCount& c : gTsCounts) {
      GLuint64 n1 = 0, n2 = 0;
      glGetQueryObjectui64v(c.q, GL_QUERY_RESULT, &n1); glGetQueryObjectui64v(c.q2, GL_QUERY_RESULT, &n2);
      perfAdd(c.name + " [Mfrag]", (double)n1 * 1e-6); perfAdd(c.name + " [Mshaded]", (double)n2 * 1e-6);
      GLuint qs[2] = {c.q, c.q2}; glDeleteQueries(2, qs);
    }
    if (gTsLast >= 0) gTsLastVal = v[(size_t)gTsLast];
    if (!gTsQ.empty()) glDeleteQueries((GLsizei)gTsQ.size(), gTsQ.data());
    gTsQ.clear(); gTsSpans.clear(); gTsCounts.clear(); gTsLast = -1;
  }
  if (!gPerf || ++gPerfFrames < 60) return;
  double total = 0.0;
  for (auto& r : gPerfRows) if (r.name[0] != ' ') total += r.sum;
  std::fprintf(stderr, "[perf] %.2f ms a frame\n", total / gPerfFrames);
  for (auto& r : gPerfRows)
    std::fprintf(stderr, "[perf]   %-28s %7.2f ms  (%.1f calls)\n", r.name.c_str(), r.sum / gPerfFrames, (double)r.calls / gPerfFrames);
  gPerfRows.clear(); gPerfFrames = 0;
}
// PERF=1: one of a cloud's passes, its time and the fragments it wrote (millions).
struct PassProbe {
  std::string n; double t0 = 0.0; GLuint q = 0, q2 = 0;
  explicit PassProbe(const char* name) { if (!gPerf) return; n = name;
    if (gPerfTs) t0 = (double)tsNow(); else { glFinish(); t0 = perfNow(); }
    glGenQueries(1, &q); glGenQueries(1, &q2);
    glBeginQuery(GL_SAMPLES_PASSED, q); glBeginQuery(GL_FRAGMENT_SHADER_INVOCATIONS, q2); }
  ~PassProbe() { if (!gPerf) return; glEndQuery(GL_SAMPLES_PASSED); glEndQuery(GL_FRAGMENT_SHADER_INVOCATIONS);
    if (gPerfTs) { gTsSpans.push_back({"      " + n, (int)t0, tsNow()}); gTsCounts.push_back({"      " + n, q, q2}); return; }
    glFinish(); GLuint64 c = 0, c2 = 0;
    glGetQueryObjectui64v(q, GL_QUERY_RESULT, &c); glGetQueryObjectui64v(q2, GL_QUERY_RESULT, &c2); glDeleteQueries(1, &q); glDeleteQueries(1, &q2);
    perfAdd("      " + n, perfNow() - t0); perfAdd("      " + n + " [Mfrag]", (double)c * 1e-6); perfAdd("      " + n + " [Mshaded]", (double)c2 * 1e-6); }
};
int gSkyMode = 0;
bool gSkySeed = false;
double gSkySeedCam[3] = {0.0, 0.0, 0.0};      // where the camera stood when the tiles a run is begun from were made
bool gSoftTurnRest = false;
// A galaxy card redrawn over several frames (Renderer::GalaxyCardBake): this
// frame's stretch of the glow sprites, and whether the frame stops there.
int  gCardGlowPart = 0, gCardGlowParts = 1;
bool gCardGlowOnly = false;    // this frame draws no new share of the soft layers: the kept ones are the picture (Renderer::SkyBeforeLight)
bool gCloudSoftOnly = false;
bool gCloudPointsOnly = false;
bool gCloudDustOnly = false;   // the dust phase draws what darkens and none of the light laid over it (a galaxy card's second picture)
// The GPU's own time for the soft cloud layers of the main view, by pairs of
// timestamps round each stretch drawn into the small targets. Read back a few
// frames late, like the frame's own time. The motion controller works from it.
bool   gSoftTimeOn = false;
double gSoftMs = 0.0;
double gSoftDustMs = 0.0;      // the part of it that is the dust, which is drawn whole every frame (not in turns)
static bool sSoftMarkDust = false;
namespace {
struct SoftTimer {
  static constexpr int kPer = 16, kFrames = 6;
  GLuint q[kPer * kFrames] = {};
  int    n[kFrames] = {};
  bool   waiting[kFrames] = {};
  bool   dust[kPer * kFrames] = {};
  int    cur = 0, oldest = 0, nWaiting = 0;
  bool   made = false, skip = false;
} sSoftT;
void softTimeMark(bool begin) {
  SoftTimer& t = sSoftT;
  if (t.skip) return;
  if (!t.made) { glGenQueries(SoftTimer::kPer * SoftTimer::kFrames, t.q); t.made = true; }
  int& n = t.n[t.cur];
  if (n >= SoftTimer::kPer || ((n & 1) == 0) != begin) return;
  glQueryCounter(t.q[t.cur * SoftTimer::kPer + n], GL_TIMESTAMP);
  if (begin) t.dust[t.cur * SoftTimer::kPer + n] = sSoftMarkDust;
  ++n;
}
struct SoftTimeScope { bool on; explicit SoftTimeScope(bool o) : on(o) {} ~SoftTimeScope() { if (on) softTimeMark(false); } };
}
void SoftTimeFrameEnd() {
  SoftTimer& t = sSoftT;
  if (!t.skip) {
    if (t.n[t.cur] & 1) softTimeMark(false);
    if (t.n[t.cur] > 0) { t.waiting[t.cur] = true; ++t.nWaiting; t.cur = (t.cur + 1) % SoftTimer::kFrames; }
    else if (t.nWaiting == 0) { gSoftMs = 0.0; gSoftDustMs = 0.0; }
  }
  while (t.nWaiting > 0) {
    const int f = t.oldest;
    GLint ready = 0;
    glGetQueryObjectiv(t.q[f * SoftTimer::kPer + t.n[f] - 1], GL_QUERY_RESULT_AVAILABLE, &ready);
    if (!ready) break;
    double ms = 0.0, msD = 0.0;
    for (int i = 0; i + 1 < t.n[f]; i += 2) {
      GLuint64 a = 0, b = 0;
      glGetQueryObjectui64v(t.q[f * SoftTimer::kPer + i], GL_QUERY_RESULT, &a);
      glGetQueryObjectui64v(t.q[f * SoftTimer::kPer + i + 1], GL_QUERY_RESULT, &b);
      if (b > a) { ms += (double)(b - a) * 1e-6; if (t.dust[f * SoftTimer::kPer + i]) msD += (double)(b - a) * 1e-6; }
    }
    gSoftMs = ms; gSoftDustMs = msD;
    t.n[f] = 0; t.waiting[f] = false; --t.nWaiting;
    t.oldest = (t.oldest + 1) % SoftTimer::kFrames;
  }
  t.skip = t.waiting[t.cur];              // every slot still waiting: this frame goes untimed
}
int gSkyPart = 0, gSkyParts = 1;
std::function<void(int, int, int)> gSkyStore;
std::function<void(int, int, int)> gSkyFill;
bool gSkyBakeBroken = false;
double gViewRotD[9]  = {1,0,0, 0,1,0, 0,0,1};   // row-major double view rotation
int    gLensDustToBuffer = 0;

int      gLfCount = 0;
double   gLfNearestAll = 0.0;
int      gSoftTurns = 1;
// Glow and gas are added up in 16-bit pictures, in which a faint sprite
// added to a pixel that is already bright is rounded away. How much goes
// depends on how many sprites one picture holds: the same glow drawn as four
// shares, or as a sky tile in parts, comes out about 2% brighter than drawn
// whole (measured; in 32 bits all three agree to 0.1%, and the still picture
// is 3.4% brighter). SOFT32=1 = 32-bit: exact, and a fifth more of the soft
// layers' time, which a moving frame does not have. Dust multiplies, which
// rounds the same however it is split.
static const GLint kLightFmt = []{ const char* e = std::getenv("SOFT32"); return (e && std::atoi(e) != 0) ? GL_RGBA32F : GL_RGBA16F; }();
bool     gSoftDustFresh = []{ const char* e = std::getenv("TURN_DUST"); return e && std::atoi(e) == 0; }();
long     gSoftTurnFrame = 0;
double   gLfAllKey = 0.0;
float    gLfHoleDirV[4 * 3] = {0};
float    gLfHoleDirW[4 * 3] = {0};
float    gLfHoleDist[4]     = {0};
float    gLfHoleRs[4]       = {0};
double   gLfHoleRelD[4][3]  = {{0}};
float    gLfFy              = 1.0f;
float    gLfPxPerRad        = 1.0f;
float    gLfMaxMu           = 24.0f;
float    gLfMaxSprite       = 0.35f;
float    gLfTuneScale       = 0.0f;      // 0 = off: size lensed sprites from the live ratio, as before
float    gLfHazeArc         = 1.0f;
float    gSpriteRefHeight   = 1080.0f;
bool     gSoftFade          = []{ const char* e = std::getenv("TURN_FADE"); return !e || std::atoi(e) != 0; }();   // a share drawn again comes in over the turns (layTurn)
float    gSoftScaleL        = 1.0f;      // the same for glow and gas alone (set by hand: Renderer::softGlowSize)
float    gSoftPuffMin = 0.0f, gSoftEdgeMin = 0.0f;   // a moving dust picture: the least width of a puff and of a lane's edge, in its pixels (0 = any)
float    gSoftScale         = 1.0f;      // the soft layers' size while the camera moves (Renderer::NoteCameraMotion); 1 = full

// Clear the colour of (0,0,w,h) of the bound target, in two parts.
// A whole-target clear is one the driver (radeonsi) does by marking the
// target cleared, and it then has to unpack the whole texture, a full pass
// over it, before the texture is first read (measured: 0.5 to 1 ms a frame on
// the scene alone). A target that is read back every frame is cheaper cleared
// by writing it. `which` bit set in CLEAR_PLAIN's mask = this site uses it
// (default all; CLEAR_PLAIN=0 = whole-target clears everywhere, as before).
bool ClearColorInParts(int which, int w, int h) {
  static const int mask = []{ const char* e = std::getenv("CLEAR_PLAIN"); return e ? std::atoi(e) : 0xff; }();
  if (!(mask & which) || w < 2 || h < 2) return false;
  const GLboolean had = glIsEnabled(GL_SCISSOR_TEST);
  GLint box[4]; glGetIntegerv(GL_SCISSOR_BOX, box);
  glEnable(GL_SCISSOR_TEST);
  glScissor(0, 0, w, h / 2);          glClear(GL_COLOR_BUFFER_BIT);
  glScissor(0, h / 2, w, h - h / 2);  glClear(GL_COLOR_BUFFER_BIT);
  glScissor(box[0], box[1], box[2], box[3]);
  if (!had) glDisable(GL_SCISSOR_TEST);
  return true;
}
float    gStreakView[3]     = {0.0f, 0.0f, 0.0f};
unsigned gLfLutTex          = 0;

// ── The dust pattern's noise, from tables ─────────────────────────────────
// The pattern dust and gas are carved from is value noise: at every pixel of
// every sprite, eight hashed corner values per layer, seven layers. The
// corner values depend on nothing but the corner, so they are worked out
// once into 3D textures and a layer is one filtered lookup. The three
// broadest layers of the dust (and two of the gas), which decide where a
// lane is, hold the SAME values the shader's own hash gives over the part of
// the pattern a cloud covers (outside it the shader works them out as
// before). The fine layers (grain a few pixels across) read one small
// repeating table: the same kind of noise, other values.
// DUST_NOISE_TEX=0 = every layer worked out per pixel, as before;
// DUST_NOISE_TEX=2 = tables for the broad layers only (the picture should
// then match 0 but for rounding).
static float nzHash31(float x, float y, float z) {
  float px = x * 0.1031f, py = y * 0.1031f, pz = z * 0.1031f;
  px -= std::floor(px); py -= std::floor(py); pz -= std::floor(pz);
  const float d = px * (pz + 31.32f) + py * (py + 31.32f) + pz * (px + 31.32f);
  px += d; py += d; pz += d;
  const float v = (px + py) * pz;
  return v - std::floor(v);
}
static void bindNoiseTables(GLuint program)
{
  const GLint flagLoc = ulocCached(program, "uNoiseTex");
  if (flagLoc < 0) return;
  static const int mode = []{ const char* e = std::getenv("DUST_NOISE_TEX"); return e ? std::atoi(e) : 1; }();
  struct Tab { int origin, size; bool wide; };
  static const Tab tabs[6] = { {-28, 56, true}, {-46, 120, true}, {-64, 214, false},      // dust: three broadest layers
                               {-14, 91, true}, {-16, 190, false},                       // gas: two broadest
                               {0, 64, false} };                                         // the repeating one
  static GLuint tex[6] = {0, 0, 0, 0, 0, 0};
  if (mode != 0 && !tex[0]) {
    glGenTextures(6, tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    for (int t = 0; t < 6; ++t) {
      const int n = tabs[t].size, o = tabs[t].origin;
      glBindTexture(GL_TEXTURE_3D, tex[t]);
      if (tabs[t].wide) {
        std::vector<uint16_t> v((size_t)n * n * n);
        for (int z = 0; z < n; ++z) for (int y = 0; y < n; ++y) for (int x = 0; x < n; ++x)
          v[((size_t)z * n + y) * n + x] = (uint16_t)std::lround(nzHash31((float)(x + o), (float)(y + o), (float)(z + o)) * 65535.0f);
        glTexImage3D(GL_TEXTURE_3D, 0, GL_R16, n, n, n, 0, GL_RED, GL_UNSIGNED_SHORT, v.data());
      } else {
        std::vector<uint8_t> v((size_t)n * n * n);
        const float off = (t == 5) ? 1000.0f : 0.0f;      // the repeating table: any part of the hash will do
        for (int z = 0; z < n; ++z) for (int y = 0; y < n; ++y) for (int x = 0; x < n; ++x)
          v[((size_t)z * n + y) * n + x] = (uint8_t)std::lround(nzHash31((float)(x + o) + off, (float)(y + o) + off, (float)(z + o) + off) * 255.0f);
        glTexImage3D(GL_TEXTURE_3D, 0, GL_R8, n, n, n, 0, GL_RED, GL_UNSIGNED_BYTE, v.data());
      }
      glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      const GLint wrap = (t == 5) ? GL_REPEAT : GL_CLAMP_TO_EDGE;
      glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, wrap);
      glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, wrap);
      glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, wrap);
    }
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glBindTexture(GL_TEXTURE_3D, 0);
  }
  static const char* names[6] = {"uNzD0", "uNzD1", "uNzD2", "uNzG0", "uNzG1", "uNzP"};
  float box[20];
  for (int t = 0; t < 6; ++t) {
    glUniform1i(ulocCached(program, names[t]), 20 + t);     // a unit of their own even when off: no 2D texture may share one
    if (mode != 0) { glActiveTexture(GL_TEXTURE20 + t); glBindTexture(GL_TEXTURE_3D, tex[t]); }
    if (t < 5) { box[t*4] = box[t*4+1] = box[t*4+2] = (float)tabs[t].origin; box[t*4+3] = (float)tabs[t].size; }
  }
  glActiveTexture(GL_TEXTURE0);
  glUniform4fv(ulocCached(program, "uNzBox"), 5, box);
  glUniform1i(flagLoc, mode);
  { static const int vc = []{ const char* e = std::getenv("VIEW_CULL"); return e ? std::atoi(e) : 1; }();
    const GLint l = ulocCached(program, "uViewCull"); if (l >= 0) glUniform1i(l, vc); }
}

void uploadLensForwardUniforms(unsigned program, double cx, double cy, double cz)
{
  bindNoiseTables((GLuint)program);
  GLint l = ulocCached((GLuint)program, "uLfCount");
  if (l < 0) return;                      // shader has no lens (lines, RT, post)
  glUniform1i(l, gLfCount);
  if (gLfCount <= 0) return;
  if ((l = ulocCached((GLuint)program, "uLfHoleDirV")) >= 0) glUniform3fv(l, gLfCount, gLfHoleDirV);
  if ((l = ulocCached((GLuint)program, "uLfHoleDirW")) >= 0) glUniform3fv(l, gLfCount, gLfHoleDirW);
  if ((l = ulocCached((GLuint)program, "uLfHoleDist")) >= 0) glUniform1fv(l, gLfCount, gLfHoleDist);
  if ((l = ulocCached((GLuint)program, "uLfHoleRs"))   >= 0) glUniform1fv(l, gLfCount, gLfHoleRs);
  if ((l = ulocCached((GLuint)program, "uLfPxPerRad")) >= 0) glUniform1f(l, gLfPxPerRad);
  if ((l = ulocCached((GLuint)program, "uLfMaxMu"))    >= 0) glUniform1f(l, gLfMaxMu);
  if ((l = ulocCached((GLuint)program, "uLfMaxSprite")) >= 0) glUniform1f(l, gLfMaxSprite);
  if ((l = ulocCached((GLuint)program, "uLfTuneScale")) >= 0) glUniform1f(l, gLfTuneScale);
  if ((l = ulocCached((GLuint)program, "uLfHazeArc")) >= 0) glUniform1f(l, gLfHazeArc);
  if ((l = ulocCached((GLuint)program, "uLfFy"))       >= 0) glUniform1f(l, gLfFy);
  // delta0: how far THIS object's centre sits behind each hole, along that
  // hole's line of sight. Differenced in DOUBLE here so the shader only ever
  // adds a small per-particle offset to it — forming the same quantity in the
  // shader would subtract two ~1e6 AU floats and destroy exactly the near-hole
  // term that an accretion disc at a few rs depends on.
  float d0[4] = {0, 0, 0, 0};
  for (int h = 0; h < gLfCount && h < 4; ++h) {
    const double rx = cx - gLfHoleRelD[h][0];
    const double ry = cy - gLfHoleRelD[h][1];
    const double rz = cz - gLfHoleRelD[h][2];
    d0[h] = (float)(rx * (double)gLfHoleDirW[h * 3 + 0]
                  + ry * (double)gLfHoleDirW[h * 3 + 1]
                  + rz * (double)gLfHoleDirW[h * 3 + 2]);
  }
  if ((l = ulocCached((GLuint)program, "uLfDelta0")) >= 0) glUniform1fv(l, gLfCount, d0);
  if (gLfLutTex && (l = ulocCached((GLuint)program, "uLfLut")) >= 0) {
    glActiveTexture(GL_TEXTURE7);
    glBindTexture(GL_TEXTURE_2D, (GLuint)gLfLutTex);
    glActiveTexture(GL_TEXTURE0);
    glUniform1i(l, 7);
  }
}

// FOV (degrees) below which the double view-space centre engages. Above it the
// float shader path is used unchanged, so the regression baseline is untouched.
static constexpr float kViewCentreFovDeg = 2.0f;
float RenderedObject::sZFar  = 1.0e10f;


void RenderedObject::GenerateMeshGrid(float cellSize, int radius, bool showX, bool showY, bool showZ) {
  meshType = MeshType::grid;
  gridPoints.clear();
  UVObjectMeshBuffer.clear();

  float ext = (float)radius * cellSize;

  auto push = [&](float x0, float y0, float z0, float x1, float y1, float z1) {
    UVObjectMeshBuffer.push_back(x0);
    UVObjectMeshBuffer.push_back(y0);
    UVObjectMeshBuffer.push_back(z0);
    UVObjectMeshBuffer.push_back(x1);
    UVObjectMeshBuffer.push_back(y1);
    UVObjectMeshBuffer.push_back(z1);
  };

  if (showX) {
    // Lines running along X at each (j, k) lattice node
    for (int j = -radius; j <= radius; ++j)
      for (int k = -radius; k <= radius; ++k)
        push(-ext, (float)j*cellSize, (float)k*cellSize,
              ext, (float)j*cellSize, (float)k*cellSize);
  }

  if (showY) {
    // Lines running along Y at each (i, k) lattice node
    for (int i = -radius; i <= radius; ++i)
      for (int k = -radius; k <= radius; ++k)
        push((float)i*cellSize, -ext, (float)k*cellSize,
             (float)i*cellSize,  ext, (float)k*cellSize);
  }

  if (showZ) {
    // Lines running along Z at each (i, j) lattice node
    for (int i = -radius; i <= radius; ++i)
      for (int j = -radius; j <= radius; ++j)
        push((float)i*cellSize, (float)j*cellSize, -ext,
             (float)i*cellSize, (float)j*cellSize,  ext);
  }

  bufferSize = (int)UVObjectMeshBuffer.size() / 3;
}

void RenderedObject::renderGrid(const double cameraTranslate[3], const float viewRot[9], float fovDeg, int fbWidth, int fbHeight){
  if(!hasBeenRendered) { setupRender(); }
  glBindVertexArray(vao);
  glBindBuffer(GL_ARRAY_BUFFER, vbo);
  glBufferData(GL_ARRAY_BUFFER, UVObjectMeshBuffer.size()*sizeof(float), UVObjectMeshBuffer.data(), GL_DYNAMIC_DRAW);
  glUseProgram(program);
  transformPerspectiveMesh(program, cameraTranslate, viewRot, fovDeg, fbWidth, fbHeight);
  if (gridScaleUniform  != (unsigned int)-1) glUniform1f(gridScaleUniform,  gridScale);
  if (gridAlphaUniform  != (unsigned int)-1) glUniform1f(gridAlphaUniform,  gridAlpha);
  if (gridExtentUniform != (unsigned int)-1) glUniform1f(gridExtentUniform, gridExtent);
  // Blended fade-out toward the rim; no depth writes so the translucent
  // lattice never occludes solid geometry drawn after it
  glEnable(GL_BLEND);
  glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
  glDepthMask(GL_FALSE);
  glDrawArrays(GL_LINES, 0, bufferSize);
  glDepthMask(GL_TRUE);
  glDisable(GL_BLEND);
  hasBeenRendered=true;
}

void RenderedObject::GenerateMeshCloud(int objectCount , float (*distributionFunction)(float x, float y, float z),const vec3& size)
{
  UVObjectMeshBuffer.reserve(objectCount*3);
  meshType=MeshType::cloud;
  this->hasBeenRendered=false;
  hashDirty = true;          // a new particle SET: new identities

  // Over-generate grid candidates so that after the distribution filter
  // rejects some, we still reach the requested objectCount.
  int dim = (int)std::ceil(std::cbrt((float)objectCount * 8.0f));
  if (dim < 1) dim = 1;
  int collected = 0;

  for(int i = 0; i < dim && collected < objectCount; i++)
    for(int j = 0; j < dim && collected < objectCount; j++)
      for(int k = 0; k < dim && collected < objectCount; k++)
      {
        vec3 point{
          ((float)i / dim) * size.x - size.x * 0.5f,
          ((float)j / dim) * size.y - size.y * 0.5f,
          ((float)k / dim) * size.z - size.z * 0.5f
        };
        if(distributionFunction(point.x, point.y, point.z) > 1.f/objectCount)
        {
          UVObjectMeshBuffer.emplace_back(point.x);
          UVObjectMeshBuffer.emplace_back(point.y);
          UVObjectMeshBuffer.emplace_back(point.z);
          cloudParticles.emplace_back(CloudParticle{
            vec3{point.x, point.y, point.z}, vec3{0,0,0}, vec3{0,0,0}, 0.02f});
          collected++;
        }
      }
  // bufferSize = particle count (NOT float count).
  // renderCloud passes bufferSize as the vertex count to glDrawArrays(GL_POINTS,...).
  // Each particle occupies 3 consecutive floats; passing the float count would
  // tell the GPU to read 3x too many "vertices", nearly all at garbage positions.
  bufferSize = (int)cloudParticles.size();
}

void RenderedObject::GenerateMeshPlane(float width, float height)
{
  this->coordinates=(vec3){0.0f,0.0f,0.0f};
  this->hasBeenRendered=false;
  meshType=MeshType::plane;
  bufferSize = 18;
  UVObjectMeshBuffer ={
    -1*width, -1*height, 0,
     1*width, -1*height, 0,
    -1*width,  1*height, 0,

     1*width,  1*height, 0,
     1*width, -1*height, 0,
    -1*width,  1*height, 0,
  };
}
void RenderedObject::GenerateMeshSphere(float radius,
                                        int horizontalSubdivisions, int verticalSubdivisions)
{
  this->horizontalSubdivisions = horizontalSubdivisions;
  this->verticalSubdivisions   = verticalSubdivisions;
  this->radius                 = radius;
  this->hasBeenRendered        = false;
  this->freeMesh               = false;   // a generated sphere is not a free mesh
  freeUnitBuffer.clear();
  bvhTris.clear();
  bvhNodes.clear();

  const int stacks  = verticalSubdivisions;
  const int sectors = horizontalSubdivisions;

  // Each quad → 2 triangles → 3 vertices each → 6 vertices per quad.
  // Each vertex: pos(3) + normal(3) + uv(2) = 8 floats.
  bufferSize = stacks * sectors * 6;
  UVObjectMeshBuffer.clear();
  UVObjectMeshBuffer.resize(bufferSize * 8);

  int idx = 0;

  // Emit one vertex: position, outward unit normal, UV.
  // theta ∈ [0, π]: 0 = north pole, π = south pole.
  // phi   ∈ [0, 2π]: longitude around Y axis.
  // Mapping: u = phi/(2π) → [0,1], v = theta/π → [0,1].
  auto emit = [&](float theta, float phi, float u, float v) {
    const float st = std::sin(theta), ct = std::cos(theta);
    const float sp = std::sin(phi),   cp = std::cos(phi);
    const float nx = st * cp, ny = ct, nz = st * sp;
    UVObjectMeshBuffer[idx    ] = nx * radius;  // position x
    UVObjectMeshBuffer[idx + 1] = ny * radius;  // position y
    UVObjectMeshBuffer[idx + 2] = nz * radius;  // position z
    UVObjectMeshBuffer[idx + 3] = nx;            // normal x
    UVObjectMeshBuffer[idx + 4] = ny;            // normal y
    UVObjectMeshBuffer[idx + 5] = nz;            // normal z
    UVObjectMeshBuffer[idx + 6] = u;             // texcoord u
    UVObjectMeshBuffer[idx + 7] = v;             // texcoord v
    idx += 8;
  };

  constexpr float kPi  = static_cast<float>(M_PI);
  constexpr float k2Pi = 2.0f * kPi;

  for (int i = 0; i < stacks; ++i) {
    const float theta0 = kPi  * (float)i       / (float)stacks;
    const float theta1 = kPi  * (float)(i + 1) / (float)stacks;
    const float v0     = (float)i       / (float)stacks;
    const float v1     = (float)(i + 1) / (float)stacks;

    for (int j = 0; j < sectors; ++j) {
      const float phi0 = k2Pi * (float)j       / (float)sectors;
      const float phi1 = k2Pi * (float)(j + 1) / (float)sectors;
      const float u0   = (float)j       / (float)sectors;
      const float u1   = (float)(j + 1) / (float)sectors;

      // CCW winding when viewed from outside the sphere.
      // Triangle 1: top-left, bottom-right, bottom-left
      emit(theta0, phi0, u0, v0);
      emit(theta1, phi1, u1, v1);
      emit(theta1, phi0, u0, v1);

      // Triangle 2: top-left, top-right, bottom-right
      emit(theta0, phi0, u0, v0);
      emit(theta0, phi1, u1, v0);
      emit(theta1, phi1, u1, v1);
    }
  }
}

// Rebuild the drawable buffer from the cached unit mesh at the given radius.
void RenderedObject::SetFreeMeshRadius(float radius)
{
  if (freeUnitBuffer.empty()) return;
  this->radius          = radius;
  this->hasBeenRendered = false;   // force VBO re-upload
  UVObjectMeshBuffer.assign(freeUnitBuffer.begin(), freeUnitBuffer.end());
  for (size_t i = 0; i + 8 <= UVObjectMeshBuffer.size(); i += 8) {
    UVObjectMeshBuffer[i    ] *= radius;
    UVObjectMeshBuffer[i + 1] *= radius;
    UVObjectMeshBuffer[i + 2] *= radius;
  }
}

void RenderedObject::adoptBakedTextures(GLuint albedo, GLuint normal, vec3 mean)
{
  clearTexture();
  clearNormalMap();
  textureID   = albedo;  hasTexture   = (albedo != 0);
  normalMapID = normal;  hasNormalMap = (normal != 0);
  meanColor   = mean;
}

void RenderedObject::BuildMeshFromRadiusMap(const std::vector<float>& radiusMap, int mapW, int mapH,
                                            vec3 axes, float radius)
{
  if (mapW < 2 || mapH < 2 || radiusMap.size() < (size_t)mapW * mapH) return;
  constexpr int stacks = 64, sectors = 128;
  constexpr float kPi = 3.14159265358979f;

  auto sample = [&](float u, float v) {                 // bilinear; u wraps, v clamps
    const float fx = u * (float)mapW - 0.5f, fy = std::clamp(v * (float)mapH - 0.5f, 0.0f, (float)(mapH - 1));
    const int   x0 = (int)std::floor(fx), y0 = (int)std::floor(fy);
    const float tx = fx - (float)x0, ty = fy - (float)y0;
    auto at = [&](int x, int y) {
      x = ((x % mapW) + mapW) % mapW;
      y = std::clamp(y, 0, mapH - 1);
      return radiusMap[(size_t)y * mapW + x];
    };
    return (at(x0, y0) * (1 - tx) + at(x0 + 1, y0) * tx) * (1 - ty)
         + (at(x0, y0 + 1) * (1 - tx) + at(x0 + 1, y0 + 1) * tx) * ty;
  };
  auto rowMean = [&](int y) {                           // one value for a whole pole
    double s = 0; for (int x = 0; x < mapW; ++x) s += radiusMap[(size_t)y * mapW + x];
    return (float)(s / mapW);
  };

  // Grid of positions, then normals from the grid itself so shading follows
  // the real shape (a sphere's normals would light a potato like a ball).
  const int cols = sectors + 1, rows = stacks + 1;
  std::vector<vec3> P((size_t)cols * rows), Nn((size_t)cols * rows);
  float maxLen = 0.0f;
  const float north = rowMean(0), south = rowMean(mapH - 1);
  for (int i = 0; i < rows; ++i) {
    const float v = (float)i / (float)stacks, theta = kPi * v;
    for (int j = 0; j < cols; ++j) {
      const float u = (float)j / (float)sectors, phi = 2.0f * kPi * u;
      const float st = std::sin(theta), ct = std::cos(theta);
      const float R = (i == 0) ? north : (i == stacks) ? south : sample(u, v);
      const vec3 p{ st * std::cos(phi) * R * axes.x, ct * R * axes.y, st * std::sin(phi) * R * axes.z };
      P[(size_t)i * cols + j] = p;
      maxLen = std::max(maxLen, std::sqrt(p.x * p.x + p.y * p.y + p.z * p.z));
    }
  }
  if (!(maxLen > 0.0f)) return;
  for (vec3& p : P) { p.x /= maxLen; p.y /= maxLen; p.z /= maxLen; }
  for (int i = 0; i < rows; ++i)
    for (int j = 0; j < cols; ++j) {
      const vec3& p = P[(size_t)i * cols + j];
      vec3 n;
      if (i == 0 || i == stacks) {
        n = vec3{ p.x / (axes.x * axes.x), p.y / (axes.y * axes.y), p.z / (axes.z * axes.z) };
      } else {
        const int jl = (j == 0) ? sectors - 1 : j - 1, jr = (j == sectors) ? 1 : j + 1;
        const vec3& a = P[(size_t)i * cols + jl]; const vec3& b = P[(size_t)i * cols + jr];
        const vec3& c = P[(size_t)(i - 1) * cols + j]; const vec3& d = P[(size_t)(i + 1) * cols + j];
        const vec3 du{ b.x - a.x, b.y - a.y, b.z - a.z }, dv{ d.x - c.x, d.y - c.y, d.z - c.z };
        n = vec3{ du.y * dv.z - du.z * dv.y, du.z * dv.x - du.x * dv.z, du.x * dv.y - du.y * dv.x };
        if (n.x * p.x + n.y * p.y + n.z * p.z < 0.0f) { n.x = -n.x; n.y = -n.y; n.z = -n.z; }
      }
      const float l = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
      Nn[(size_t)i * cols + j] = (l > 1e-12f) ? vec3{ n.x / l, n.y / l, n.z / l } : vec3{ 0, 1, 0 };
    }

  freeUnitBuffer.clear();
  freeUnitBuffer.reserve((size_t)stacks * sectors * 6 * 8);
  auto emit = [&](int i, int j) {
    const vec3& p = P[(size_t)i * cols + j]; const vec3& n = Nn[(size_t)i * cols + j];
    const float v[8] = { p.x, p.y, p.z, n.x, n.y, n.z, (float)j / (float)sectors, (float)i / (float)stacks };
    freeUnitBuffer.insert(freeUnitBuffer.end(), v, v + 8);
  };
  for (int i = 0; i < stacks; ++i)
    for (int j = 0; j < sectors; ++j) {           // same winding as GenerateMeshSphere
      emit(i, j); emit(i + 1, j + 1); emit(i + 1, j);
      emit(i, j); emit(i, j + 1);     emit(i + 1, j + 1);
    }
  freeMesh   = true;
  meshType   = MeshType::sphere;
  bufferSize = (int)(freeUnitBuffer.size() / 8);
  SetFreeMeshRadius(radius);
  bvhTris.clear();
  bvhNodes.clear();
  bvhDue = true;
}

// Parse a Wavefront OBJ into the pos(3)+normal(3)+uv(2) triangle buffer.
// Faces are fan-triangulated; smooth normals are generated when the file has
// none. The mesh is centered and normalized to a unit bounding radius, then
// scaled by `radius`. UVs are 0 (textures unsupported for now).
bool RenderedObject::LoadMeshFromOBJ(const std::string& path, float radius)
{
  std::ifstream in(path);
  if (!in.is_open()) {
    std::printf("[OBJ] could not open '%s'\n", path.c_str());
    return false;
  }

  std::vector<std::array<float,3>> positions;
  std::vector<std::array<float,3>> normals;
  std::vector<std::array<float,2>> texcoords;
  struct Corner { int v; int n; int t; };   // 0-based, -1 = none
  std::vector<std::array<Corner,3>> tris;

  auto parseCorner = [&](const std::string& tok) -> Corner {
    // formats: v | v/vt | v//vn | v/vt/vn  (1-based, negatives allowed)
    Corner c{-1, -1, -1};
    int vi = 0, ni = 0, ti = 0; int field = 0; bool any = false;
    std::string cur;
    auto flush = [&](int f) {
      if (cur.empty()) return;
      int val = std::atoi(cur.c_str());
      if (f == 0) vi = val;
      else if (f == 1) ti = val;
      else if (f == 2) ni = val;
      cur.clear();
    };
    for (char ch : tok) {
      if (ch == '/') { flush(field); field++; }
      else { cur += ch; any = true; }
    }
    flush(field);
    if (!any) return c;
    if (vi != 0) c.v = (vi > 0) ? vi - 1 : (int)positions.size() + vi;
    if (ti != 0) c.t = (ti > 0) ? ti - 1 : (int)texcoords.size() + ti;
    if (ni != 0) c.n = (ni > 0) ? ni - 1 : (int)normals.size()   + ni;
    return c;
  };

  std::string line;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    std::istringstream ss(line);
    std::string tag; ss >> tag;
    if (tag == "v") {
      std::array<float,3> p{0,0,0}; ss >> p[0] >> p[1] >> p[2]; positions.push_back(p);
    } else if (tag == "vn") {
      std::array<float,3> n{0,0,0}; ss >> n[0] >> n[1] >> n[2]; normals.push_back(n);
    } else if (tag == "vt") {
      std::array<float,2> t{0,0}; ss >> t[0] >> t[1]; texcoords.push_back(t);
    } else if (tag == "f") {
      std::vector<Corner> poly; std::string tok;
      while (ss >> tok) poly.push_back(parseCorner(tok));
      for (size_t i = 1; i + 1 < poly.size(); ++i)
        tris.push_back({ poly[0], poly[i], poly[i+1] });
    }
  }
  in.close();

  if (positions.empty() || tris.empty()) {
    std::printf("[OBJ] '%s' has no usable geometry\n", path.c_str());
    return false;
  }

  // Center on the bounding-box midpoint and find the bounding radius.
  std::array<float,3> lo = positions[0], hi = positions[0];
  for (auto& p : positions)
    for (int k = 0; k < 3; ++k) { lo[k] = std::min(lo[k], p[k]); hi[k] = std::max(hi[k], p[k]); }
  std::array<float,3> ctr{ (lo[0]+hi[0])*0.5f, (lo[1]+hi[1])*0.5f, (lo[2]+hi[2])*0.5f };
  float maxR = 1e-6f;
  for (auto& p : positions) {
    float dx=p[0]-ctr[0], dy=p[1]-ctr[1], dz=p[2]-ctr[2];
    maxR = std::max(maxR, std::sqrt(dx*dx+dy*dy+dz*dz));
  }
  float inv = 1.0f / maxR;

  // Generate smooth normals if the file omitted them.
  // When the OBJ carries no normals we generate FLAT (per-face) normals so
  // hard-surface models (cubes, mechanical parts) render with crisp facets
  // instead of a rounded, smooth-averaged blob. Files WITH normals are trusted.
  bool haveNormals = !normals.empty();

  // Emit the unit-radius buffer (pos centered+normalized, normal, uv).
  freeUnitBuffer.clear();
  freeUnitBuffer.reserve(tris.size() * 3 * 8);
  auto emit = [&](const Corner& c, const std::array<float,3>& faceNrm) {
    auto& p = positions[c.v];
    freeUnitBuffer.push_back((p[0]-ctr[0])*inv);
    freeUnitBuffer.push_back((p[1]-ctr[1])*inv);
    freeUnitBuffer.push_back((p[2]-ctr[2])*inv);
    std::array<float,3> nrm = faceNrm;
    if (haveNormals && c.n >= 0 && c.n < (int)normals.size()) nrm = normals[c.n];
    freeUnitBuffer.push_back(nrm[0]);
    freeUnitBuffer.push_back(nrm[1]);
    freeUnitBuffer.push_back(nrm[2]);
    // Texture coords from the OBJ (V flipped for GL's bottom-left origin);
    // 0 when the file has none.
    float u = 0.0f, v = 0.0f;
    if (c.t >= 0 && c.t < (int)texcoords.size()) {
      u = texcoords[c.t][0];
      v = 1.0f - texcoords[c.t][1];
    }
    freeUnitBuffer.push_back(u);
    freeUnitBuffer.push_back(v);
  };
  int emitted = 0;
  const int nPos = (int)positions.size();
  for (auto& t : tris) {
    if (t[0].v < 0 || t[0].v >= nPos ||
        t[1].v < 0 || t[1].v >= nPos ||
        t[2].v < 0 || t[2].v >= nPos) continue;   // skip malformed triangle whole
    // Flat face normal, oriented outward from the mesh center.
    const auto& A = positions[t[0].v]; const auto& B = positions[t[1].v]; const auto& C = positions[t[2].v];
    float ux=B[0]-A[0], uy=B[1]-A[1], uz=B[2]-A[2];
    float vx=C[0]-A[0], vy=C[1]-A[1], vz=C[2]-A[2];
    std::array<float,3> fn = { uy*vz-uz*vy, uz*vx-ux*vz, ux*vy-uy*vx };
    float fcx=(A[0]+B[0]+C[0])/3.0f-ctr[0];
    float fcy=(A[1]+B[1]+C[1])/3.0f-ctr[1];
    float fcz=(A[2]+B[2]+C[2])/3.0f-ctr[2];
    if (fn[0]*fcx + fn[1]*fcy + fn[2]*fcz < 0.0f) { fn[0]=-fn[0]; fn[1]=-fn[1]; fn[2]=-fn[2]; }
    float fl=std::sqrt(fn[0]*fn[0]+fn[1]*fn[1]+fn[2]*fn[2]);
    if (fl>1e-8f) { fn[0]/=fl; fn[1]/=fl; fn[2]/=fl; }
    emit(t[0], fn); emit(t[1], fn); emit(t[2], fn);
    emitted += 3;
  }
  if (emitted == 0) {
    std::printf("[OBJ] '%s' produced no valid triangles\n", path.c_str());
    return false;
  }

  freeMesh   = true;
  meshType   = MeshType::sphere;   // reuse the lit 8-float vertex path
  bufferSize = emitted;
  SetFreeMeshRadius(radius);
  BuildBVH();
  std::printf("[OBJ] loaded '%s': %d tris, %zu BVH nodes\n",
              path.c_str(), emitted / 3, bvhNodes.size());
  return true;
}

// Build a median-split BVH over the UNIT mesh (freeUnitBuffer). Children are
// stored contiguously; bvhTris is reordered so each leaf owns a contiguous run.
void RenderedObject::BuildBVH() {
  PerfCpu perfScope("job: mesh BVH");
  bvhDue = false;
  bvhTris.clear();
  bvhNodes.clear();
  size_t triN = freeUnitBuffer.size() / 8 / 3;
  if (triN == 0) return;

  std::vector<RtTri> tris(triN);
  std::vector<vec3>  cent(triN);
  for (size_t f = 0; f < triN; ++f) {
    const float* b0 = &freeUnitBuffer[(f*3+0)*8];
    const float* b1 = &freeUnitBuffer[(f*3+1)*8];
    const float* b2 = &freeUnitBuffer[(f*3+2)*8];
    // w of position = texcoord U, w of normal = texcoord V (packed for the shader)
    tris[f].v0 = vec4{b0[0],b0[1],b0[2],b0[6]}; tris[f].n0 = vec4{b0[3],b0[4],b0[5],b0[7]};
    tris[f].v1 = vec4{b1[0],b1[1],b1[2],b1[6]}; tris[f].n1 = vec4{b1[3],b1[4],b1[5],b1[7]};
    tris[f].v2 = vec4{b2[0],b2[1],b2[2],b2[6]}; tris[f].n2 = vec4{b2[3],b2[4],b2[5],b2[7]};
    cent[f] = vec3{(b0[0]+b1[0]+b2[0])/3.0f,
                   (b0[1]+b1[1]+b2[1])/3.0f,
                   (b0[2]+b1[2]+b2[2])/3.0f};
  }
  auto axisOf = [](const vec3& v, int a) { return a==0 ? v.x : (a==1 ? v.y : v.z); };

  std::vector<int> idx(triN);
  for (size_t i = 0; i < triN; ++i) idx[i] = (int)i;

  bvhNodes.reserve(triN * 2);
  bvhNodes.push_back(BVHNode{});
  struct Range { int ni, start, count; };
  std::vector<Range> stack;
  stack.push_back({0, 0, (int)triN});
  const int LEAF = 2;

  while (!stack.empty()) {
    Range r = stack.back(); stack.pop_back();

    vec3 lo{1e30f,1e30f,1e30f}, hi{-1e30f,-1e30f,-1e30f};
    for (int s = 0; s < r.count; ++s) {
      const RtTri& T = tris[idx[r.start+s]];
      const vec4* vs[3] = {&T.v0, &T.v1, &T.v2};
      for (int k = 0; k < 3; ++k) {
        lo.x = std::min(lo.x, vs[k]->x); hi.x = std::max(hi.x, vs[k]->x);
        lo.y = std::min(lo.y, vs[k]->y); hi.y = std::max(hi.y, vs[k]->y);
        lo.z = std::min(lo.z, vs[k]->z); hi.z = std::max(hi.z, vs[k]->z);
      }
    }
    bvhNodes[r.ni].bmin = vec4{lo.x,lo.y,lo.z,0};
    bvhNodes[r.ni].bmax = vec4{hi.x,hi.y,hi.z,0};

    if (r.count <= LEAF) {
      bvhNodes[r.ni].bmin.w = (float)r.start;
      bvhNodes[r.ni].bmax.w = (float)r.count;   // >0 → leaf
      continue;
    }

    vec3 clo{1e30f,1e30f,1e30f}, chi{-1e30f,-1e30f,-1e30f};
    for (int s = 0; s < r.count; ++s) {
      const vec3& c = cent[idx[r.start+s]];
      clo.x=std::min(clo.x,c.x); chi.x=std::max(chi.x,c.x);
      clo.y=std::min(clo.y,c.y); chi.y=std::max(chi.y,c.y);
      clo.z=std::min(clo.z,c.z); chi.z=std::max(chi.z,c.z);
    }
    int axis = 0;
    float ex = chi.x-clo.x, ey = chi.y-clo.y, ez = chi.z-clo.z;
    if (ey > ex && ey >= ez) axis = 1; else if (ez > ex && ez >= ey) axis = 2;
    float split = 0.5f * (axisOf(clo,axis) + axisOf(chi,axis));

    int i = r.start, j = r.start + r.count - 1;
    while (i <= j) {
      if (axisOf(cent[idx[i]], axis) < split) ++i;
      else { std::swap(idx[i], idx[j]); --j; }
    }
    int leftCount = i - r.start;
    if (leftCount == 0 || leftCount == r.count) leftCount = r.count / 2;

    int left = (int)bvhNodes.size();
    bvhNodes.push_back(BVHNode{});
    bvhNodes.push_back(BVHNode{});
    bvhNodes[r.ni].bmin.w = (float)left;  // internal: left child index
    bvhNodes[r.ni].bmax.w = 0.0f;         // 0 → internal
    stack.push_back({left+1, r.start + leftCount, r.count - leftCount});
    stack.push_back({left,   r.start,             leftCount});
  }

  bvhTris.resize(triN);
  for (size_t i = 0; i < triN; ++i) bvhTris[i] = tris[idx[i]];
}

// Append the object's cached UNIT-space BVH (triangles + nodes) into the global
// buffers, offsetting node indices so leaf/child references stay valid. Returns
// mesh info {triBase, nodeBase, triCount, 0}. The shader transforms the ray into
// this unit space, so no per-frame world transform is needed.
static vec4 appendBVHMesh(const std::vector<RtTri>& srcTris,
                          const std::vector<BVHNode>& srcNodes,
                          std::vector<RtTri>& triOut,
                          std::vector<BVHNode>& nodeOut)
{
  int triBase  = (int)triOut.size();
  int nodeBase = (int)nodeOut.size();
  triOut.insert(triOut.end(), srcTris.begin(), srcTris.end());
  for (const BVHNode& n : srcNodes) {
    BVHNode g = n;
    if (g.bmax.w > 0.5f) g.bmin.w += (float)triBase;   // leaf: offset first triangle
    else                 g.bmin.w += (float)nodeBase;  // internal: offset left child
    nodeOut.push_back(g);
  }
  return vec4{ (float)triBase, (float)nodeBase, (float)srcTris.size(), 0.0f };
}

void RenderedObject::renderMeshRaytraced(const double cameraTranslate[3], std::vector<RayTracerObject>& raytracerObjectList,
                                          float mass, float temperature, float objectType, vec3 color,
                                          std::vector<RtTri>* triOut, std::vector<BVHNode>* nodeOut)
{
  vec4 meshInfo{0,0,0,0};
  float otype = objectType;
  if (freeMesh && bvhDue) BuildBVH();
  if (freeMesh && triOut && nodeOut && !bvhNodes.empty()) {
    meshInfo = appendBVHMesh(bvhTris, bvhNodes, *triOut, *nodeOut);
    otype = 5.0f;   // free mesh
  } else if (otype == 5.0f) {
    otype = 0.0f;   // FreeModel with no loaded mesh → render as a lit sphere
  }
  // Spheres don't use the mesh slot → it carries the cloud params (P0), and the
  // free .w lanes carry P1: atmo.w = softness, atmoScatter.w = altitude,
  // rotation.w = whiteness, position.w = drift phase.
  if (!freeMesh) meshInfo = rtCloudP0;
  raytracerObjectList.push_back(RayTracerObject{
    vec4{(float)((coordinates.x - gCamAnchor[0]) + cameraTranslate[0]),
         (float)((coordinates.y - gCamAnchor[1]) + cameraTranslate[1]),
         (float)((coordinates.z - gCamAnchor[2]) + cameraTranslate[2]), rtCloudP1.w},
    mass, radius, temperature, otype,
    vec4{color.x, color.y, color.z, (float)rtTexLayer},
    vec4{rtAtmoRadius, rtAtmoFalloff, rtAtmoIntensity, rtCloudP1.x},
    vec4{rtAtmoScatter.x, rtAtmoScatter.y, rtAtmoScatter.z, rtCloudP1.y},
    vec4{rotationDeg.x*0.01745329252f, rotationDeg.y*0.01745329252f,
         rotationDeg.z*0.01745329252f, rtCloudP1.z},
    meshInfo,
    vec4{(float)rtNormalLayer, normalStrength, (float)rtNightLayer, nightStrength}});
}
void RenderedObject::renderMeshRaytracedDoppler(const double cameraTranslate[3],
                                                std::vector<RayTracerObjectDoppler>& list,
                                                vec3 velocity, float mass, float temperature, float objectType, vec3 color,
                                                std::vector<RtTri>* triOut, std::vector<BVHNode>* nodeOut)
{
  vec4 meshInfo{0,0,0,0};
  float otype = objectType;
  if (freeMesh && bvhDue) BuildBVH();
  if (freeMesh && triOut && nodeOut && !bvhNodes.empty()) {
    meshInfo = appendBVHMesh(bvhTris, bvhNodes, *triOut, *nodeOut);
    otype = 5.0f;
  } else if (otype == 5.0f) {
    otype = 0.0f;   // FreeModel with no loaded mesh → render as a lit sphere
  }
  // Same cloud-param packing as the plain variant: spheres carry P0 in the mesh
  // slot and P1 in the free .w lanes.
  if (!freeMesh) meshInfo = rtCloudP0;
  list.push_back(RayTracerObjectDoppler{
    vec4{(float)((coordinates.x - gCamAnchor[0]) + cameraTranslate[0]),
         (float)((coordinates.y - gCamAnchor[1]) + cameraTranslate[1]),
         (float)((coordinates.z - gCamAnchor[2]) + cameraTranslate[2]), rtCloudP1.w},
    mass, radius, temperature, otype,
    vec4{color.x, color.y, color.z, (float)rtTexLayer},
    vec4{velocity.x, velocity.y, velocity.z, 0},
    vec4{rtAtmoRadius, rtAtmoFalloff, rtAtmoIntensity, rtCloudP1.x},
    vec4{rtAtmoScatter.x, rtAtmoScatter.y, rtAtmoScatter.z, rtCloudP1.y},
    vec4{rotationDeg.x*0.01745329252f, rotationDeg.y*0.01745329252f,
         rotationDeg.z*0.01745329252f, rtCloudP1.z},
    meshInfo,
    vec4{(float)rtNormalLayer, normalStrength, (float)rtNightLayer, nightStrength}});
}

// Build R = Rz·Ry·Rx (row-major) from Euler DEGREES — matches the CPU/GLSL
// convention used for spheres and the cloud vertex shader.
static void eulerMat3(const vec3& deg, float R[9]) {
  const float d2r = 0.01745329252f;
  float ca=std::cos(deg.x*d2r), sa=std::sin(deg.x*d2r);
  float cb=std::cos(deg.y*d2r), sb=std::sin(deg.y*d2r);
  float cc=std::cos(deg.z*d2r), sc=std::sin(deg.z*d2r);
  R[0]=cc*cb; R[1]=cc*sb*sa-sc*ca; R[2]=cc*sb*ca+sc*sa;
  R[3]=sc*cb; R[4]=sc*sb*sa+cc*ca; R[5]=sc*sb*ca-cc*sa;
  R[6]=-sb;   R[7]=cb*sa;          R[8]=cb*ca;
}

// Same matrix in double: chunk centres are rotated about the cloud origin at
// universe scale, where a float rotation would quantise positions to ~1e8 AU.
void EulerDegToMat3d(const vec3& deg, double R[9]) {
  const double d2r = 3.14159265358979323846 / 180.0;
  double ca=std::cos(deg.x*d2r), sa=std::sin(deg.x*d2r);
  double cb=std::cos(deg.y*d2r), sb=std::sin(deg.y*d2r);
  double cc=std::cos(deg.z*d2r), sc=std::sin(deg.z*d2r);
  R[0]=cc*cb; R[1]=cc*sb*sa-sc*ca; R[2]=cc*sb*ca+sc*sa;
  R[3]=sc*cb; R[4]=sc*sb*sa+cc*ca; R[5]=sc*sb*ca-cc*sa;
  R[6]=-sb;   R[7]=cb*sa;          R[8]=cb*ca;
}

int RenderedObject::rtCloudPointCap = 20000;

// The raster's EXACT dust field (cloudVert.glsl: hash13 → vnoise → fbm3 →
// dustLane), evaluated on the CPU at each cloud point's raw local position.
// RT dust then lives on the SAME particles the raster's dust sprites do.
static float rtFract(float v) { return v - std::floor(v); }
static float rtHash13(float x, float y, float z) {
  float px = rtFract(x * 0.1031f), py = rtFract(y * 0.1031f), pz = rtFract(z * 0.1031f);
  float d  = px * (pz + 31.32f) + py * (py + 31.32f) + pz * (px + 31.32f);
  px += d; py += d; pz += d;
  return rtFract((px + py) * pz);
}
static float rtVnoise(float x, float y, float z) {
  float ix = std::floor(x), iy = std::floor(y), iz = std::floor(z);
  float fx = x - ix, fy = y - iy, fz = z - iz;
  fx = fx * fx * (3.f - 2.f * fx); fy = fy * fy * (3.f - 2.f * fy); fz = fz * fz * (3.f - 2.f * fz);
  float n000 = rtHash13(ix,     iy,     iz),     n100 = rtHash13(ix+1.f, iy,     iz);
  float n010 = rtHash13(ix,     iy+1.f, iz),     n110 = rtHash13(ix+1.f, iy+1.f, iz);
  float n001 = rtHash13(ix,     iy,     iz+1.f), n101 = rtHash13(ix+1.f, iy,     iz+1.f);
  float n011 = rtHash13(ix,     iy+1.f, iz+1.f), n111 = rtHash13(ix+1.f, iy+1.f, iz+1.f);
  float nx00 = n000 + (n100 - n000) * fx, nx10 = n010 + (n110 - n010) * fx;
  float nx01 = n001 + (n101 - n001) * fx, nx11 = n011 + (n111 - n011) * fx;
  float nxy0 = nx00 + (nx10 - nx00) * fy, nxy1 = nx01 + (nx11 - nx01) * fy;
  return nxy0 + (nxy1 - nxy0) * fz;
}
static float rtFbm3(float x, float y, float z) {
  float a = 0.5f, s = 0.0f;
  for (int i = 0; i < 3; i++) { s += a * rtVnoise(x, y, z); x *= 2.03f; y *= 2.03f; z *= 2.03f; a *= 0.5f; }
  return s / 0.875f;
}
static float rtDustLane(float x, float y, float z,
                        float influence, float clumpScale, float coverage, float contrast) {
  float scale = std::max(influence * clumpScale, 1e-6f);
  float n   = rtFbm3(x / scale, y / scale, z / scale);
  float cov = std::clamp(coverage, 0.0f, 1.0f);
  float thr = 0.85f - cov * 0.7f;
  float t   = std::clamp((n - thr) / 0.30f, 0.0f, 1.0f);
  float d   = t * t * (3.f - 2.f * t);
  return std::pow(d, std::max(contrast, 0.25f));
}

// World-space rim factors: bin the particles into a coarse density grid, take
// its gradient at each particle (the cloud's outward surface normal in WORLD
// space), and dot it with the direction to the luminosity centroid (~galactic
// core, the dominant light). The result is view-INDEPENDENT: orbiting the
// galaxy keeps the lit side lit — fixing the screen-space rim's flaw. Cheap
// (array taps only), so it refreshes periodically while the sim animates.
// ── The cloud's own shape, for the dust layer ───────────────────────────────
// Dust is thin because GAS IS DISSIPATIVE: it collides, radiates its energy
// away and settles toward whatever plane the object's rotation defines. Stars
// are collisionless and keep their vertical motion, so the dust layer ends up
// about half the stellar scale height in a disc.
//
// The corollary is what makes this universal: an object with NO preferred plane
// has nothing to settle into. So this does not branch on "is it a disc" — it
// measures the distribution's principal axes and lets the flattening fall out.
// A sphere measures q = c/a = 1, which makes the shader term the identity, so a
// spherical procedural cloud renders exactly as it did before. Ellipticals come
// out barely flattened, which is right: they are dust-poor for this very reason.
//
// Keyed on positions, not velocities, so a static formation with no velocities
// still gets an answer. Runs where cloudRmsRadius does — on cloudGpuDirty — so
// a static cloud pays for it once.
// The frozen identity of every particle: its position, and how crowded the
// stars are around it compared with the wider neighbourhood (1 = average for
// this cloud). That second number is what "an arm" is to the renderer. It is
// measured, not asked of the generator, so a bar, a knot, a tidal tail or a
// hand-made shape counts the same way a spiral arm does, and a smooth cloud
// measures about 1 everywhere and is left as it was.
void RenderedObject::buildFrozenIdentity(std::vector<float>& out) const
{
  PerfCpu perfScope("job: star identity + crowding");
  const size_t n = UVObjectMeshBuffer.size() / 3;
  out.resize(n * 4);
  for (size_t i = 0; i < n; ++i) {
    out[i*4] = UVObjectMeshBuffer[i*3]; out[i*4+1] = UVObjectMeshBuffer[i*3+1];
    out[i*4+2] = UVObjectMeshBuffer[i*3+2]; out[i*4+3] = 1.0f;
  }
  dustStructure = 1.0f;
  identSpacing.assign(n * 3, 0.0f);
  const size_t ns = std::min(n, (size_t)std::max(0, starCount()));
  if (ns < 2000) return;
  double c[3] = {0, 0, 0};
  for (size_t i = 0; i < ns; ++i) for (int k = 0; k < 3; ++k) c[k] += UVObjectMeshBuffer[i*3+k];
  for (double& v : c) v /= (double)ns;
  const int    N    = 64;
  const double half = 1.3 * (double)cloudRmsRadius;
  if (!(half > 0.0)) return;
  const double inv  = (double)N / (2.0 * half);
  std::vector<float> fine((size_t)N*N*N, 0.0f), tmp(fine.size()), coarse(fine.size());
  auto cell = [&](size_t i, double g[3]) {
    for (int k = 0; k < 3; ++k)
      g[k] = std::clamp((UVObjectMeshBuffer[i*3+k] - c[k] + half) * inv - 0.5, 0.0, (double)N - 1.001);
  };
  auto at = [&](int x, int y, int z) { return ((size_t)z * N + y) * N + x; };
  for (size_t i = 0; i < ns; ++i) {
    double g[3]; cell(i, g);
    const int x = (int)g[0], y = (int)g[1], z = (int)g[2];
    const float fx = (float)(g[0]-x), fy = (float)(g[1]-y), fz = (float)(g[2]-z);
    for (int d = 0; d < 8; ++d) {
      const int dx = d & 1, dy = (d >> 1) & 1, dz = d >> 2;
      fine[at(x+dx, y+dy, z+dz)] += (dx ? fx : 1-fx) * (dy ? fy : 1-fy) * (dz ? fz : 1-fz);
    }
  }
  auto blur = [&](std::vector<float>& v, int r) {
    for (int axis = 0; axis < 3; ++axis) {
      const size_t step = axis == 0 ? 1 : axis == 1 ? (size_t)N : (size_t)N*N;
      for (int a = 0; a < N; ++a) for (int b = 0; b < N; ++b) {
        const size_t base = axis == 0 ? at(0, a, b) : axis == 1 ? at(a, 0, b) : at(a, b, 0);
        for (int i = 0; i < N; ++i) {
          float s = 0.0f;
          for (int j = std::max(0, i-r); j <= std::min(N-1, i+r); ++j) s += v[base + j*step];
          tmp[base + i*step] = s / (float)(2*r + 1);
        }
      }
      v.swap(tmp);
    }
  };
  coarse = fine;
  // ── The same count, flattened onto the cloud's plane ──────────────────────
  // A disc is so thin that a 3D cell at an arm's edge holds a handful of
  // stars; flattened, the same cell holds twenty times as many, which is
  // enough to see which way the stars thicken. A round cloud has no plane to
  // flatten onto, so the whole measure is weighted by (1 - q).
  const double edgeK = 14.0;
  const int M = 192;
  const double ax[3] = {dustAxis[0], dustAxis[1], dustAxis[2]};
  double e1[3] = {ax[1], -ax[0], 0.0};
  if (e1[0]*e1[0] + e1[1]*e1[1] < 1e-6) { e1[0] = 0.0; e1[1] = ax[2]; e1[2] = -ax[1]; }
  { const double l = std::sqrt(e1[0]*e1[0] + e1[1]*e1[1] + e1[2]*e1[2]); for (double& v : e1) v /= l; }
  const double e2[3] = {ax[1]*e1[2] - ax[2]*e1[1], ax[2]*e1[0] - ax[0]*e1[2], ax[0]*e1[1] - ax[1]*e1[0]};
  const double invM = (double)M / (2.0 * half);
  std::vector<float> pl((size_t)M*M, 0.0f), plWide, plFine, plTmp((size_t)M*M);
  auto planeUV = [&](size_t i, double uv[2]) {
    const double d[3] = {UVObjectMeshBuffer[i*3] - c[0], UVObjectMeshBuffer[i*3+1] - c[1], UVObjectMeshBuffer[i*3+2] - c[2]};
    uv[0] = d[0]*e1[0] + d[1]*e1[1] + d[2]*e1[2];
    uv[1] = d[0]*e2[0] + d[1]*e2[1] + d[2]*e2[2];
  };
  auto planeCell = [&](double v) { return std::clamp((int)((v + half) * invM), 0, M - 1); };
  // Between cells, for a measure that is taken again and again of moving
  // stars (identSmooth): read at the nearest cell, a star's value steps each
  // time it crosses into the next one.
  auto planeC = [&](double v) { return std::clamp((v + half) * invM - 0.5, 0.0, (double)M - 1.001); };
  auto planeS = [&](const std::vector<float>& g, double cx, double cy) -> float {
    cx = std::clamp(cx, 0.0, (double)M - 1.001); cy = std::clamp(cy, 0.0, (double)M - 1.001);
    const int x0 = (int)cx, y0 = (int)cy; const float fx = (float)(cx - x0), fy = (float)(cy - y0);
    const float* r0 = &g[(size_t)y0 * M + x0]; const float* r1 = r0 + M;
    return (r0[0] + (r0[1] - r0[0]) * fx) * (1.0f - fy) + (r1[0] + (r1[1] - r1[0]) * fx) * fy;
  };
  for (size_t i = 0; i < ns; ++i) {
    double uv[2]; planeUV(i, uv);
    if (!identSmooth) { pl[(size_t)planeCell(uv[1]) * M + planeCell(uv[0])] += 1.0f; continue; }
    const double cx = planeC(uv[0]), cy = planeC(uv[1]);
    const int x0 = (int)cx, y0 = (int)cy; const float fx = (float)(cx - x0), fy = (float)(cy - y0);
    pl[(size_t)y0*M + x0] += (1-fx)*(1-fy); pl[(size_t)y0*M + x0+1] += fx*(1-fy);
    pl[(size_t)(y0+1)*M + x0] += (1-fx)*fy; pl[(size_t)(y0+1)*M + x0+1] += fx*fy;
  }
  auto blur2 = [&](std::vector<float>& v, int r) {
    for (int pass = 0; pass < 2; ++pass) {
      for (int a = 0; a < M; ++a) for (int i = 0; i < M; ++i) {
        float sm = 0.0f;
        for (int j = std::max(0, i-r); j <= std::min(M-1, i+r); ++j) sm += pass == 0 ? v[(size_t)a*M + j] : v[(size_t)j*M + a];
        (pass == 0 ? plTmp[(size_t)a*M + i] : plTmp[(size_t)i*M + a]) = sm / (float)(2*r + 1);
      }
      v.swap(plTmp);
    }
  };
  // Two scales, because arms come in two: a few broad ones, or many thin.
  plWide = pl; plFine = pl;
  blur2(pl, 4); blur2(pl, 3);
  blur2(plFine, 2); blur2(plFine, 1);
  blur2(plWide, 18);
  const float flatW = 1.0f - dustAxisQ;
  // What a typical star's surroundings hold. Out where the stars are few a
  // count swings wildly from cell to cell, which reads as edges everywhere,
  // and dust laid over so little light just blots the outskirts out.
  double plTypical = 0.0;
  {
    std::vector<float> dd(ns);
    for (size_t i = 0; i < ns; ++i) { double uv[2]; planeUV(i, uv); dd[i] = pl[(size_t)planeCell(uv[1]) * M + planeCell(uv[0])]; }
    std::nth_element(dd.begin(), dd.begin() + ns / 4, dd.end());
    plTypical = std::max((double)dd[ns / 4], 1e-12);
  }
  auto planeEdge = [&](size_t i, float& crowd) -> float {
    double uv[2]; planeUV(i, uv);
    const double rl = std::sqrt(uv[0]*uv[0] + uv[1]*uv[1]);
    const int x = planeCell(uv[0]), y = planeCell(uv[1]);
    const double pcx = planeC(uv[0]), pcy = planeC(uv[1]);
    const float d0 = identSmooth ? planeS(pl, pcx, pcy) : pl[(size_t)y*M + x];
    const float dw = identSmooth ? planeS(plWide, pcx, pcy) : plWide[(size_t)y*M + x];
    if (!(rl > 0.0) || d0 <= 1e-9f || dw <= 1e-9f) return 0.0f;
    const float rel = d0 / dw;                       // how crowded, in the plane
    crowd = crowd + (std::clamp(rel, 0.0f, 3.0f) - crowd) * flatW;
    // On the FLANK, not inside: the lane runs beside the bright part of an
    // arm, where the stars are still thickening, and stops where they are thick.
    auto flank = [&](const std::vector<float>& g, double step, bool inside) -> float {
      const float dc = identSmooth ? planeS(g, pcx, pcy) : g[(size_t)y*M + x];
      if (dc <= 1e-9f) return 0.0f;
      const double sx = uv[0] / rl * step, sy = uv[1] / rl * step;
      auto smp = [&](double ox, double oy) {
        if (identSmooth) return planeS(g, pcx + ox, pcy + oy);
        return g[(size_t)std::clamp((int)(y + oy + 0.5), 0, M-1) * M + std::clamp((int)(x + ox + 0.5), 0, M-1)]; };
      const double gr = (smp(sx, sy) - smp(-sx, -sy)) / dc;      // relative rise outward
      const float  rl2 = dc / dw;
      const float  a0 = std::clamp((rl2 - 0.45f) / 0.30f, 0.0f, 1.0f), a1 = std::clamp((rl2 - 1.10f) / 0.50f, 0.0f, 1.0f);
      if (inside) return (float)std::clamp(gr * edgeK / 6.0, 0.0, 1.0) * std::clamp((rl2 - 0.6f) / 0.35f, 0.0f, 1.0f);
      return (float)std::clamp(gr * edgeK / 6.0, 0.0, 1.0) * a0 * (1.0f - a1);
    };
    const float  lit = std::clamp(((float)(d0 / plTypical) - 0.7f) / 0.8f, 0.0f, 1.0f);
    // Out in the far arms the stars are too few for a thin line to read: there
    // the lane is the broad soft band over the arm's inner half instead.
    const double to = std::clamp((rl / (double)cloudRmsRadius - 0.3) / 0.3, 0.0, 1.0);
    const float  outer = (float)(to * to * (3.0 - 2.0 * to));
    const float  line = std::max(flank(pl, 4.5, false), flank(plFine, 2.0, false));
    return (line + (flank(pl, 4.5, true) - line) * outer) * lit * flatW;
  };
  blur(fine, 1);
  blur(coarse, 3);
  double sum = 0.0;
  for (size_t i = 0; i < ns; ++i) {
    double g[3]; cell(i, g);
    const int x = (int)g[0], y = (int)g[1], z = (int)g[2];
    const float fx = (float)(g[0]-x), fy = (float)(g[1]-y), fz = (float)(g[2]-z);
    float f = 0.0f, co = 0.0f;
    for (int d = 0; d < 8; ++d) {
      const int dx = d & 1, dy = (d >> 1) & 1, dz = d >> 2;
      const float w = (dx ? fx : 1-fx) * (dy ? fy : 1-fy) * (dz ? fz : 1-fz);
      f += w * fine[at(x+dx, y+dy, z+dz)]; co += w * coarse[at(x+dx, y+dy, z+dz)];
    }
    const float r = co > 1e-12f ? f / co : 1.0f;
    out[i*4+3] = r; sum += r;
    {
      // The radius that holds one star here: of a ball for a round cloud, of
      // a disc in the cloud's plane for a flat one.
      double uv[2]; planeUV(i, uv);
      const double d0 = pl[(size_t)planeCell(uv[1]) * M + planeCell(uv[0])];
      const double h3 = (2.0 * half / N) * std::cbrt(3.0 / (4.0 * 3.14159265358979 * std::max((double)f, 1e-3)));
      const double h2 = (2.0 * half / M) * std::sqrt(1.0 / (3.14159265358979 * std::max(d0, 1e-4)));
      identSpacing[i*3]   = (float)(h3 + (h2 - h3) * (double)flatW);
      identSpacing[i*3+2] = (float)h3;
    }
  }
  if (ns >= 2000) {
    // The glow's own measures, from a grid that holds the WHOLE cloud. The
    // grid above ends at 1.3 of the rms radius, and a wide disc has a quarter
    // of its stars past that: they all fell in its edge cells and read as
    // crowded, so the outer arms' glow was never widened and had no arm
    // measure. (The dust keeps the spacing above, which its look was set by.)
    const int G = 256;
    double r2max = 0.0;
    for (size_t i = 0; i < ns; ++i) { double uv[2]; planeUV(i, uv); r2max = std::max(r2max, uv[0]*uv[0] + uv[1]*uv[1]); }
    const double gh = 1.02 * std::sqrt(std::max(r2max, 1e-30)), gInv = (double)G / (2.0 * gh);
    std::vector<float> g((size_t)G*G, 0.0f), gw, gt((size_t)G*G);
    auto gC = [&](double v) { return std::clamp((v + gh) * gInv - 0.5, 0.0, (double)G - 1.001); };
    auto gS = [&](const std::vector<float>& a, double cx, double cy) -> double {
      const int x0 = (int)cx, y0 = (int)cy; const double fx = cx - x0, fy = cy - y0;
      const float* r0 = &a[(size_t)y0 * G + x0]; const float* r1 = r0 + G;
      return (r0[0] + (r0[1] - r0[0]) * fx) * (1.0 - fy) + (r1[0] + (r1[1] - r1[0]) * fx) * fy;
    };
    for (size_t i = 0; i < ns; ++i) {
      double uv[2]; planeUV(i, uv);
      const double cx = gC(uv[0]), cy = gC(uv[1]);
      const int x0 = (int)cx, y0 = (int)cy; const float fx = (float)(cx - x0), fy = (float)(cy - y0);
      g[(size_t)y0*G + x0] += (1-fx)*(1-fy); g[(size_t)y0*G + x0+1] += fx*(1-fy);
      g[(size_t)(y0+1)*G + x0] += (1-fx)*fy; g[(size_t)(y0+1)*G + x0+1] += fx*fy;
    }
    auto blurG = [&](std::vector<float>& v, int r) {
      for (int pass = 0; pass < 2; ++pass) {
        for (int a = 0; a < G; ++a) for (int i = 0; i < G; ++i) {
          float sm = 0.0f;
          for (int j = std::max(0, i-r); j <= std::min(G-1, i+r); ++j) sm += pass == 0 ? v[(size_t)a*G + j] : v[(size_t)j*G + a];
          (pass == 0 ? gt[(size_t)a*G + i] : gt[(size_t)i*G + a]) = sm / (float)(2*r + 1);
        }
        v.swap(gt);
      }
    };
    blurG(g, 2); blurG(g, 1);
    gw = g;
    blurG(gw, std::clamp((int)std::lround(0.25 * (double)cloudRmsRadius * gInv), 4, 48));
    // Whether a star's place is crowded or a gap, at the scale of an arm:
    // the stars there against the stars over a wide patch round it, as a
    // logarithm. Then ring by ring round the centre (a cloud is always most
    // crowded in the middle, and that is not an arm) it is set so the ring's
    // light adds up to what it was: it says only which side of its own
    // ring's average a star is on. As far as the cloud is flat.
    std::vector<std::pair<float, uint32_t>> byR(ns);
    for (size_t i = 0; i < ns; ++i) {
      double uv[2]; planeUV(i, uv);
      const double cx = gC(uv[0]), cy = gC(uv[1]);
      const double d0 = gS(g, cx, cy), dw = gS(gw, cx, cy);
      const double h2 = (1.0 / gInv) * std::sqrt(1.0 / (3.14159265358979 * std::max(d0, 1e-4)));
      const double h3 = (double)identSpacing[i*3+2];
      identSpacing[i*3+2] = (float)(h3 + (h2 - h3) * (double)flatW);
      identSpacing[i*3+1] = (d0 > 1e-6 && dw > 1e-6) ? (float)std::clamp(std::log(d0 / dw), -3.0, 3.0) : 0.0f;
      byR[i] = { (float)(uv[0]*uv[0] + uv[1]*uv[1]), (uint32_t)i };
    }
    std::sort(byR.begin(), byR.end());
    const size_t K = std::min<size_t>(48, ns / 400);
    std::vector<double> ck(K, 0.0);
    for (size_t k = 0; k < K; ++k) {
      const size_t a = k * ns / K, b = (k + 1) * ns / K;
      double m = 0.0;
      for (size_t j = a; j < b; ++j) m += std::exp((double)identSpacing[(size_t)byR[j].second * 3 + 1]);
      ck[k] = std::log(std::max(m / (double)std::max<size_t>(b - a, 1), 1e-6));
    }
    for (size_t j = 0; j < ns; ++j) {
      const double p  = std::clamp(((double)j + 0.5) * (double)K / (double)ns - 0.5, 0.0, (double)K - 1.0);
      const size_t k0 = (size_t)p, k1 = std::min(k0 + 1, K - 1);
      const double c  = ck[k0] + (ck[k1] - ck[k0]) * (p - (double)k0);
      float& y = identSpacing[(size_t)byR[j].second * 3 + 1];
      y = (float)(std::clamp((double)y - c, -1.2, 1.2) * (double)flatW);
    }
  } else {
    for (size_t i = 0; i < ns; ++i) identSpacing[i*3+2] = identSpacing[i*3];
  }
  const float mean = (float)(sum / (double)ns);
  if (!(mean > 0.0f)) return;
  // The middle of a cloud is always its most crowded place, and that is a
  // bulge, not an arm: the measure fades out toward the centre.
  for (size_t i = 0; i < ns; ++i) {
    const double dx = UVObjectMeshBuffer[i*3] - c[0], dy = UVObjectMeshBuffer[i*3+1] - c[1], dz = UVObjectMeshBuffer[i*3+2] - c[2];
    const double t  = std::clamp((std::sqrt(dx*dx + dy*dy + dz*dz) / (double)cloudRmsRadius - 0.15) / 0.30, 0.0, 1.0);
    const float  w  = (float)(t * t * (3.0 - 2.0 * t));
    float crowd = std::clamp(out[i*4+3] / mean, 0.0f, 3.0f);
    // The INNER EDGE of a crowded place: where the stars thicken as you go
    // outward from the middle, and are already thick enough to be lit. That
    // is where a real arm keeps its dust lane; a cloud that only thins
    // outward (an elliptical) has none. Measured in the cloud's own plane
    // (below), and packed into the same number in steps of 4 (see cloudVert).
    const double te = std::clamp((std::sqrt(dx*dx + dy*dy + dz*dz) / (double)cloudRmsRadius - 0.05) / 0.12, 0.0, 1.0);
    const float edge = planeEdge(i, crowd) * (float)(te * te * (3.0 - 2.0 * te));
    out[i*4+3] = 1.0f + (crowd - 1.0f) * w;
    out[i*4+3] += 4.0f * std::floor(edge * 100.0f + 0.5f);
  }
  // How much structure the stars have: the spread between a crowded place
  // and a sparse one. Dust is gathered by the same thing that gathers stars,
  // so a flat cloud whose stars lie evenly has little of it to show, and
  // patches scattered over a featureless disc read as spots. A cloud with
  // arms, lumps or tails measures the full amount.
  {
    std::vector<float> v(ns); for (size_t i = 0; i < ns; ++i) v[i] = std::fmod(out[i*4+3], 4.0f);
    std::nth_element(v.begin(), v.begin() + ns / 10, v.end());      const float lo = v[ns / 10];
    std::nth_element(v.begin(), v.begin() + ns * 9 / 10, v.end());  const float hi = v[ns * 9 / 10];
    const float t = std::clamp((hi - lo - 0.15f) / 0.45f, 0.0f, 1.0f);
    dustStructure = 1.0f + (0.25f + 0.75f * t * t * (3.0f - 2.0f * t) - 1.0f) * (1.0f - dustAxisQ);
    if (std::getenv("ARM_DEBUG")) std::fprintf(stderr, "[ARM] spread %.2f q %.2f structure %.2f\n", hi - lo, dustAxisQ, dustStructure);
  }
  if (std::getenv("ARM_DEBUG")) {
    std::vector<float> v(ns); for (size_t i = 0; i < ns; ++i) v[i] = std::floor(out[i*4+3] / 4.0f) / 100.0f;
    std::sort(v.begin(), v.end());
    std::fprintf(stderr, "[ARM] edge p50=%.2f p75=%.2f p90=%.2f p97=%.2f\n", v[ns/2], v[ns*3/4], v[ns*9/10], v[ns*97/100]);
    for (size_t i = 0; i < ns; ++i) v[i] = std::fmod(out[i*4+3], 4.0f);
    std::sort(v.begin(), v.end());
    std::fprintf(stderr, "[ARM] n=%zu p10=%.2f p50=%.2f p90=%.2f\n", ns, v[ns/10], v[ns/2], v[ns*9/10]);
  }
}

void RenderedObject::measureCloudExtent()
{
  // Refresh the local bounding radius on the same trigger the VBO refreshes
  // (load, physics step, snapshot restore) — one O(n) pass, no per-frame cost.
  // Bounds/RMS measure the STARS only — dark-matter particles live in the
  // tail and would otherwise inflate the galaxy's apparent size, softening and
  // dust scale (they are a much larger sphere than the visible disc).
  const size_t starFloats = std::min(UVObjectMeshBuffer.size(), (size_t)std::max(0, starCount()) * 3);
  float r2max = 0.0f;
  double cx = 0, cy = 0, cz = 0; size_t np = 0;
  for (size_t i = 0; i + 2 < starFloats; i += 3) {
    float x = UVObjectMeshBuffer[i], y = UVObjectMeshBuffer[i+1], z = UVObjectMeshBuffer[i+2];
    float r2 = x*x + y*y + z*z;
    if (r2 > r2max) r2max = r2;
    cx += x; cy += y; cz += z; ++np;
  }
  cloudBoundRadius = std::sqrt(r2max);
  // 2x RMS about the centroid — the same measure boundsEstimate reports, so
  // a cloud's own dust scale matches what the renderer used to derive from it.
  if (np) {
    cx /= (double)np; cy /= (double)np; cz /= (double)np;
    double r2sum = 0;
    for (size_t i = 0; i + 2 < starFloats; i += 3) {
      double dx = UVObjectMeshBuffer[i] - cx, dy = UVObjectMeshBuffer[i+1] - cy,
             dz = UVObjectMeshBuffer[i+2] - cz;
      r2sum += dx*dx + dy*dy + dz*dz;
    }
    cloudRmsRadius = (float)std::max(2.0 * std::sqrt(r2sum / (double)np), 0.1);
    measureDustShape(cx, cy, cz, np);
  }
}

void RenderedObject::Rescale(float k, float vk)
{
  if (!(k > 0.0f) || k == 1.0f) return;
  for (CloudParticle& p : cloudParticles) {
    p.position.x *= k;  p.position.y *= k;  p.position.z *= k;
    p.velocity.x *= vk; p.velocity.y *= vk; p.velocity.z *= vk;
  }
  for (float& v : UVObjectMeshBuffer) v *= k;
  for (StarChunk& c : starChunks) { c.center.x *= k; c.center.y *= k; c.center.z *= k; c.extent *= k; }
  galaxyDesc.radius *= k;
  galaxyChunkExtent *= k;
  cloudBoundRadius  *= k;
  cloudRmsRadius    *= k;
  dustScaleH        *= k;
  haloRCore         *= k;
  haloVFlat         *= vk;
  farBakedN = -1;                       // not as it went into the kept far field
  if (isStarfield) return;              // its stars are kept against the chunk's own size
  // The frozen places the stars' identities are read from go with the scale
  // they are read at, so no star changes colour or dust.
  if (!hashDirty && hashVbo && spaceVbo) {
    auto scaleBuffer = [&](unsigned int b, size_t stride, std::initializer_list<int> comps) {
      GLint bytes = 0;
      glBindBuffer(GL_ARRAY_BUFFER, b);
      glGetBufferParameteriv(GL_ARRAY_BUFFER, GL_BUFFER_SIZE, &bytes);
      std::vector<float> v((size_t)std::max(bytes, 0) / sizeof(float));
      if (v.empty()) return;
      glGetBufferSubData(GL_ARRAY_BUFFER, 0, (GLsizeiptr)(v.size() * sizeof(float)), v.data());
      for (size_t i = 0; i + stride <= v.size(); i += stride) for (int c : comps) v[i + (size_t)c] *= k;
      glBufferSubData(GL_ARRAY_BUFFER, 0, (GLsizeiptr)(v.size() * sizeof(float)), v.data());
    };
    scaleBuffer(hashVbo, 4, {0, 1, 2});
    scaleBuffer(spaceVbo, 3, {0, 2});   // y is a ratio
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    hashScale *= k;
    if (!cloudGpuDirty) rescaled = true;
  }
  cloudGpuDirty = true;
}

// What a cloud's first draw works out from its particles, worked out here from
// the particles alone so another thread can do it before the cloud is made
// (CloudObject's galaxy preparation). The same code on the same numbers, so
// the answer is the one the draw would have got.
void RenderedObject::PrepareIdentity(const std::vector<CloudParticle>& pts, IdentityPrep& out, bool smooth)
{
  auto scratch = std::make_unique<RenderedObject>();
  scratch->identSmooth = smooth;
  scratch->LoadCloudFromFormation(pts);
  scratch->measureCloudExtent();
  scratch->buildFrozenIdentity(out.ident);
  out.structure = scratch->dustStructure;
  out.spacing.swap(scratch->identSpacing);
  out.rms       = scratch->cloudRmsRadius;
  out.axis[0] = scratch->dustAxis[0]; out.axis[1] = scratch->dustAxis[1];
  out.axis[2] = scratch->dustAxis[2]; out.axis[3] = scratch->dustAxisQ;
}

void RenderedObject::measureDustShape(double cx, double cy, double cz, size_t np)
{
  PerfCpu perfScope("job: measure cloud shape");
  dustAxis[0] = 0.0f; dustAxis[1] = 0.0f; dustAxis[2] = 1.0f;
  dustFlatten = 1.0f; dustScaleH = 0.0f;
  if (np < 32) return;
  const size_t starFloats = (size_t)std::max(0, starCount()) * 3;
  double c[6] = {0,0,0,0,0,0};                 // xx, yy, zz, xy, xz, yz
  size_t used = 0;
  const size_t stride = std::max<size_t>(1, np / 20000) * 3;
  for (size_t i = 0; i + 2 < starFloats; i += stride) {
    const double dx = UVObjectMeshBuffer[i] - cx;
    const double dy = UVObjectMeshBuffer[i+1] - cy;
    const double dz = UVObjectMeshBuffer[i+2] - cz;
    c[0] += dx*dx; c[1] += dy*dy; c[2] += dz*dz;
    c[3] += dx*dy; c[4] += dx*dz; c[5] += dy*dz;
    ++used;
  }
  if (used < 32) return;
  for (double& v : c) v /= (double)used;
  // Jacobi on the symmetric 3x3 covariance. Tiny and exact enough; the matrix
  // is 3x3 so this converges in a handful of sweeps.
  double a[3][3] = {{c[0],c[3],c[4]},{c[3],c[1],c[5]},{c[4],c[5],c[2]}};
  double v[3][3] = {{1,0,0},{0,1,0},{0,0,1}};
  for (int sweep = 0; sweep < 24; ++sweep) {
    int p_ = 0, q_ = 1; double off = std::fabs(a[0][1]);
    if (std::fabs(a[0][2]) > off) { off = std::fabs(a[0][2]); p_ = 0; q_ = 2; }
    if (std::fabs(a[1][2]) > off) { off = std::fabs(a[1][2]); p_ = 1; q_ = 2; }
    if (off < 1e-18) break;
    const double theta = 0.5 * (a[q_][q_] - a[p_][p_]) / a[p_][q_];
    const double t = (theta >= 0.0 ? 1.0 : -1.0)
                   / (std::fabs(theta) + std::sqrt(theta*theta + 1.0));
    const double cs = 1.0 / std::sqrt(t*t + 1.0), sn = t * cs;
    for (int k = 0; k < 3; ++k) {
      const double akp = a[k][p_], akq = a[k][q_];
      a[k][p_] = cs*akp - sn*akq;  a[k][q_] = sn*akp + cs*akq;
    }
    for (int k = 0; k < 3; ++k) {
      const double apk = a[p_][k], aqk = a[q_][k];
      a[p_][k] = cs*apk - sn*aqk;  a[q_][k] = sn*apk + cs*aqk;
      const double vkp = v[k][p_], vkq = v[k][q_];
      v[k][p_] = cs*vkp - sn*vkq;  v[k][q_] = sn*vkp + cs*vkq;
    }
  }
  int lo = 0, hi = 0;
  for (int i = 1; i < 3; ++i) { if (a[i][i] < a[lo][lo]) lo = i; if (a[i][i] > a[hi][hi]) hi = i; }
  const double cMin = std::sqrt(std::max(a[lo][lo], 0.0));
  const double aMax = std::sqrt(std::max(a[hi][hi], 0.0));
  if (!(aMax > 0.0)) return;
  const double q = std::clamp(cMin / aMax, 0.0, 1.0);
  dustAxis[0] = (float)v[0][lo]; dustAxis[1] = (float)v[1][lo]; dustAxis[2] = (float)v[2][lo];
  // Point it along the cloud's spin, so the Filaments shear (cloudVert) trails
  // the rotation the way arms do. Every other use of the axis is even in it.
  // Measured from the particles' own motion; a generated galaxy with none on
  // hand spins about its local -Z (see GenerateGalaxyStars).
  {
    double L = 0.0;
    const size_t n = std::min(cloudParticles.size(), (size_t)std::max(0, starCount()));
    const size_t st = std::max<size_t>(1, n / 20000);
    for (size_t i = 0; i < n; i += st) {
      const CloudParticle& p = cloudParticles[i];
      const double rx = p.position.x - cx, ry = p.position.y - cy, rz = p.position.z - cz;
      L += (ry * p.velocity.z - rz * p.velocity.y) * dustAxis[0]
         + (rz * p.velocity.x - rx * p.velocity.z) * dustAxis[1]
         + (rx * p.velocity.y - ry * p.velocity.x) * dustAxis[2];
    }
    if (L == 0.0) L = -(double)dustAxis[2];
    if (L < 0.0) { dustAxis[0] = -dustAxis[0]; dustAxis[1] = -dustAxis[1]; dustAxis[2] = -dustAxis[2]; }
  }
  dustAxisQ  = (float)q;
  // Dust settles to about half the stellar scale height in a thin disc, and not
  // at all in a sphere. Both ends fall out of q with no branch.
  dustFlatten = (float)(1.0 - 0.55 * (1.0 - q));
  dustScaleH  = (float)(cMin * (0.40 + 0.60 * q));
}

// aRim (attribute 2) is fetched for all bufferSize particles, so rimVbo must never
// hold fewer floats than that. An under-sized buffer is undefined behaviour in GL:
// Mesa reads zeros, NVIDIA dereferences null and segfaults. A cloud's first frame
// had NO storage at all — the bake runs before setupRender creates rimVbo.
// Real factors first, zero-padded up to bufferSize.
void RenderedObject::uploadRimFactors()
{
  if (!rimVbo) return;
  const size_t need = std::max(rimFactors.size(), (size_t)std::max(0, bufferSize));
  glBindBuffer(GL_ARRAY_BUFFER, rimVbo);
  if (rimFactors.size() >= need) {
    glBufferData(GL_ARRAY_BUFFER, rimFactors.size()*sizeof(float), rimFactors.data(), GL_DYNAMIC_DRAW);
  } else {
    std::vector<float> padded(need, 0.0f);
    std::copy(rimFactors.begin(), rimFactors.end(), padded.begin());
    glBufferData(GL_ARRAY_BUFFER, padded.size()*sizeof(float), padded.data(), GL_DYNAMIC_DRAW);
  }
  rimVboCount = need;
}

// What each star's rim factor is, from the positions alone (no GL, no state:
// a galaxy's are worked out beside its stars on the worker that makes them).
void RenderedObject::RimTargets(const std::vector<float>& UVObjectMeshBuffer, std::vector<float>& out)
{
  const size_t n = UVObjectMeshBuffer.size() / 3;
  out.resize(n);
  if (n == 0) return;
  const int G = 48;
  vec3 lo{1e30f,1e30f,1e30f}, hi{-1e30f,-1e30f,-1e30f};
  double cx=0, cy=0, cz=0;
  for (size_t i = 0; i < n; ++i) {
    float x=UVObjectMeshBuffer[i*3], y=UVObjectMeshBuffer[i*3+1], z=UVObjectMeshBuffer[i*3+2];
    lo.x=std::min(lo.x,x); hi.x=std::max(hi.x,x);
    lo.y=std::min(lo.y,y); hi.y=std::max(hi.y,y);
    lo.z=std::min(lo.z,z); hi.z=std::max(hi.z,z);
    cx+=x; cy+=y; cz+=z;
  }
  vec3 cen{(float)(cx/n), (float)(cy/n), (float)(cz/n)};
  vec3 ext{std::max(hi.x-lo.x,1e-6f), std::max(hi.y-lo.y,1e-6f), std::max(hi.z-lo.z,1e-6f)};

  static thread_local std::vector<float> grid;   // scratch, reused across calls
  grid.assign((size_t)G*G*G, 0.0f);
  auto cellOf = [&](float v, float l, float e) {
    int c = (int)((v - l) / e * (G - 1) + 0.5f);
    return std::clamp(c, 0, G - 1);
  };
  for (size_t i = 0; i < n; ++i) {
    int gx = cellOf(UVObjectMeshBuffer[i*3],   lo.x, ext.x);
    int gy = cellOf(UVObjectMeshBuffer[i*3+1], lo.y, ext.y);
    int gz = cellOf(UVObjectMeshBuffer[i*3+2], lo.z, ext.z);
    grid[(size_t)(gz*G + gy)*G + gx] += 1.0f;
  }
  auto at = [&](int x, int y, int z) {
    x = std::clamp(x,0,G-1); y = std::clamp(y,0,G-1); z = std::clamp(z,0,G-1);
    return grid[(size_t)(z*G + y)*G + x];
  };

  for (size_t i = 0; i < n; ++i) {
    float px=UVObjectMeshBuffer[i*3], py=UVObjectMeshBuffer[i*3+1], pz=UVObjectMeshBuffer[i*3+2];
    int gx=cellOf(px,lo.x,ext.x), gy=cellOf(py,lo.y,ext.y), gz=cellOf(pz,lo.z,ext.z);
    // 3D SURFACE-NESS: a particle on a clump's boundary shell sees a strong
    // density gradient relative to its local density → it is an exposed
    // surface, bathed in the surrounding starlight. Buried particles see a
    // weak relative gradient → dark. View-independent: from above, a clump's
    // whole top face carries high values; edge-on the same shell IS the rim.
    float dx = at(gx+1,gy,gz) - at(gx-1,gy,gz);
    float dy = at(gx,gy+1,gz) - at(gx,gy-1,gz);
    float dz = at(gx,gy,gz+1) - at(gx,gy,gz-1);
    float gm = std::sqrt(dx*dx + dy*dy + dz*dz);
    float surf = std::clamp(gm / (at(gx,gy,gz) + 2.0f), 0.0f, 1.0f);
    // Directional shading (the volumetric "one side fully lit" look): wrapped
    // half-Lambert of the outward normal against the light toward the
    // luminosity centre. Wrapped — not clamped — so the disk's dominant
    // vertical normals still shade smoothly instead of zeroing out; the
    // core-facing flank of every clump reads bright, the far flank dark.
    float f = 0.5f;
    if (gm > 1e-6f) {
      float nx = -dx/gm, ny = -dy/gm, nz = -dz/gm;   // outward normal
      float Lx = cen.x-px, Ly = cen.y-py, Lz = cen.z-pz;
      float ll = std::sqrt(Lx*Lx + Ly*Ly + Lz*Lz);
      if (ll > 1e-12f)
        f = 0.5f + 0.5f * (nx*Lx + ny*Ly + nz*Lz) / ll;
    }
    // Harsh shape-revealing falloff: direct light pops, grazing dies fast.
    f = f * f * f;
    out[i] = surf * f;
  }
}

void RenderedObject::updateCloudRimFactors()
{
  PerfCpu perfScope("job: rim factors");
  // Chunked starfields have no rim attribute buffer (setupRender only wires
  // attribute 0 for them), so the result would never reach the GPU. They also
  // used to skip this entirely — the CPU sample added for the RT view made
  // thousands of galaxies run a 48^3 grid bake every 30 draws, which is a
  // periodic multi-second hitch on a fixed cadence and buys nothing.
  if (isStarfield) return;
  size_t n = UVObjectMeshBuffer.size() / 3;
  if (n < 16) return;
  // Bake once, then only when the positions actually moved. Called before
  // renderCloud uploads, so cloudGpuDirty still says whether they did. When
  // they did not, keep BLENDING toward the cached targets until converged —
  // otherwise a pause or a timeline scrub freezes every factor mid-fade, up
  // to 5/6 short of its true value, and a still frame reached that way keeps
  // slightly wrong edge lighting until something moves again.
  const bool firstBake = rimFactors.size() != n;
  if (!firstBake && !cloudGpuDirty) {
    if (rimTargets.size() != n || rimConverged) return;
    float maxD = 0.0f;
    for (size_t i = 0; i < n; ++i) {
      rimFactors[i] += (rimTargets[i] - rimFactors[i]) * kRimBlend;
      maxD = std::max(maxD, std::fabs(rimTargets[i] - rimFactors[i]));
    }
    if (maxD < 1e-3f) { rimFactors = rimTargets; rimConverged = true; }
    uploadRimFactors();
    return;
  }

  const bool havePrep = preparedRim.size() == n;
  if (havePrep) rimTargets = preparedRim;      // the same numbers, made beside the stars
  else          RimTargets(UVObjectMeshBuffer, rimTargets);
  rimFactors.resize(n);
  rimConverged = firstBake;   // a fresh bake IS its target; a blend has to catch up
  for (size_t i = 0; i < n; ++i) {
    const float target = rimTargets[i];
    rimFactors[i] = firstBake ? target : rimFactors[i] + (target - rimFactors[i]) * kRimBlend;
  }
  if (rimVbo) {
    uploadRimFactors();
    preparedRim = std::vector<float>();
  } else {
    // First draw: this runs BEFORE setupRender has created the VBO, so the bake
    // has nowhere to go. Do not count it as done, or the factors are never
    // uploaded and the rim light on a static cloud silently reads as zero.
    rimFactors.clear();
  }
}

// CPU ports of the shaders' star model (cloudVert.glsl / galaxy_common.glsl):
// same hashes, same luminosity law, same blackbody — so the light we bake is
// the light actually drawn on screen, not an invented approximation.
static vec3 rtBlackbody(float T) {
  T = std::clamp(T, 1000.0f, 40000.0f);
  float t = T / 100.0f, r, g, b;
  if (T <= 6600.0f) r = 1.0f;
  else r = std::clamp(1.2929362f * std::pow(t - 60.0f, -0.1332047592f), 0.0f, 1.0f);
  if (T <= 6600.0f) g = std::clamp(0.39008157876f * std::log(t) - 0.63184144378f, 0.0f, 1.0f);
  else g = std::clamp(1.1298908609f * std::pow(t - 60.0f, -0.0755148492f), 0.0f, 1.0f);
  if (T >= 6600.0f) b = 1.0f;
  else if (T <= 1900.0f) b = 0.0f;
  else b = std::clamp(0.54320678911f * std::log(t - 10.0f) - 1.19625408914f, 0.0f, 1.0f);
  return vec3{r, g, b};
}

// ── In-scatter light bake (RT "lit dust", Option A) ─────────────────────────
// RT dust is otherwise purely subtractive: it can only remove light, never
// glow. Real dust glows because starlight scatters off it — so we precompute,
// per particle, the light ARRIVING there: the core's light attenuated by all
// the dust in between. That march is the self-shadowing that makes a clump
// read as solid — its core-facing flank blazes, its interior stays dark, its
// far flank falls into shadow. Wavelength-dependent extinction (blue absorbed
// ~7x harder than red, the same tilt gxDustExtinction uses) reddens the light
// as it burrows in, so deep dust is lit fiery orange, exactly like real
// reflection nebulae. Done on the CPU once — the GPU just multiplies.
void RenderedObject::updateCloudDustLight(float dustInfluence, float dustClumpScale,
                                          float dustCoverage, float dustContrast,
                                          float dustReddening,
                                          float skinDepth, float skinContrast)
{
  size_t n = UVObjectMeshBuffer.size() / 3;
  if (n < 16 || dustInfluence <= 0.0f) { dustLightRGB.clear(); return; }

  auto mixKey = [](unsigned long long k, float v) {
    unsigned int b; std::memcpy(&b, &v, 4);
    return k * 1000003ull + b;
  };
  const int G = 48;
  float covAdj = std::min(dustCoverage + 0.05f, 1.0f);

  // ── Placement stage: per-particle lane values + optical-density grid.
  // Depends only on WHERE the dust is, so tuning the lighting dials below
  // reuses it (this is the expensive pass — one FBM per particle).
  unsigned long long pkey = (unsigned long long)n * 1000003ull;
  pkey = mixKey(pkey, dustInfluence); pkey = mixKey(pkey, dustClumpScale);
  pkey = mixKey(pkey, dustCoverage);  pkey = mixKey(pkey, dustContrast);
  bool placeStale = (dustLaneCache.size() != n) || (pkey != dustPlaceKey)
                 || ((dustLightCounter++ % 600) == 0);
  if (placeStale) {
    dustPlaceKey = pkey;
    vec3 lo{1e30f,1e30f,1e30f}, hi{-1e30f,-1e30f,-1e30f};
    double cx=0, cy=0, cz=0;
    for (size_t i = 0; i < n; ++i) {
      float x=UVObjectMeshBuffer[i*3], y=UVObjectMeshBuffer[i*3+1], z=UVObjectMeshBuffer[i*3+2];
      lo.x=std::min(lo.x,x); hi.x=std::max(hi.x,x);
      lo.y=std::min(lo.y,y); hi.y=std::max(hi.y,y);
      lo.z=std::min(lo.z,z); hi.z=std::max(hi.z,z);
      cx+=x; cy+=y; cz+=z;
    }
    vec3 ext{std::max(hi.x-lo.x,1e-6f), std::max(hi.y-lo.y,1e-6f), std::max(hi.z-lo.z,1e-6f)};
    dustBakeLo[0]=lo.x; dustBakeLo[1]=lo.y; dustBakeLo[2]=lo.z;
    dustBakeExt[0]=ext.x; dustBakeExt[1]=ext.y; dustBakeExt[2]=ext.z;
    dustBakeCore[0]=(float)(cx/n); dustBakeCore[1]=(float)(cy/n); dustBakeCore[2]=(float)(cz/n);

    dustLaneCache.assign(n, 0.0f);
    dustGridCache.assign((size_t)G*G*G, 0.0f);
    lightGridCache.assign((size_t)G*G*G*3, 0.0f);
    auto cellOf = [&](float v, float l, float e) {
      return std::clamp((int)((v - l) / e * (G - 1) + 0.5f), 0, G - 1);
    };
    for (size_t i = 0; i < n; ++i) {
      float px=UVObjectMeshBuffer[i*3], py=UVObjectMeshBuffer[i*3+1], pz=UVObjectMeshBuffer[i*3+2];
      float L = rtDustLane(px, py, pz, dustInfluence, dustClumpScale, covAdj, dustContrast);
      dustLaneCache[i] = L;
      // Same star this particle renders as: hash its normalised position with
      // the shaders' constants, take the same steep luminosity law, same
      // temperature → colour. A handful of bright stars dominate, exactly as
      // on screen, so the light field peaks where the picture is bright.
      float hx = px/dustInfluence + 17.0f, hy = py/dustInfluence + 17.0f, hz = pz/dustInfluence + 17.0f;
      float h1 = rtHash13(hx + 0.3f,  hy + 1.1f, hz + 5.5f);
      float h2 = rtHash13(hx + 11.0f, hy + 2.0f, hz + 7.7f);
      float baseT = (cachedTemperature > 100.0f) ? cachedTemperature : 5000.0f;
      float Tst   = (2600.0f + 27000.0f * std::pow(h1, 3.5f)) * (baseT / 5000.0f);
      float mag   = h2 * h2 * h2;
      vec3  sc    = rtBlackbody(Tst);
      size_t lc = ((size_t)(cellOf(pz,lo.z,ext.z)*G + cellOf(py,lo.y,ext.y))*G + cellOf(px,lo.x,ext.x)) * 3;
      lightGridCache[lc+0] += mag * sc.x;
      lightGridCache[lc+1] += mag * sc.y;
      lightGridCache[lc+2] += mag * sc.z;
      if (L > 0.01f)
        dustGridCache[(size_t)(cellOf(pz,lo.z,ext.z)*G + cellOf(py,lo.y,ext.y))*G + cellOf(px,lo.x,ext.x)] += L;
    }
    double occSum = 0.0; int occN = 0;
    for (float v : dustGridCache) if (v > 0.0f) { occSum += v; occN++; }
    dustBakeInv   = (occN > 0) ? (float)(occN / std::max(occSum, 1e-9)) : 1.0f;
    // Turn EMISSION into ILLUMINATION. The grid so far holds light emitted
    // inside each cell — a star-density map, where a cell is bright only if
    // stars sit in it. Real light travels: a clump is lit by the cluster
    // NEXT to it, and brightness falls off as 1/r^2.
    //
    // À-trous propagation: blur at geometrically widening strides and sum.
    // A blur of scale s spreads a point source over ~s^3, so weighting each
    // scale by s makes the summed radial profile fall off as 1/r^2 — real
    // light spreading, for a handful of passes over a 48^3 grid.
    {
      std::vector<float> cur = lightGridCache, tmp(lightGridCache.size());
      std::vector<float> illum(lightGridCache.size(), 0.0f);
      float wsum = 0.0f;
      for (int step : {1, 2, 4, 8, 16}) {
        for (int axis = 0; axis < 3; ++axis) {
          tmp = cur;
          for (int z = 0; z < G; ++z) for (int y = 0; y < G; ++y) for (int x = 0; x < G; ++x) {
            int xm = std::clamp(x - (axis==0)*step, 0, G-1);
            int ym = std::clamp(y - (axis==1)*step, 0, G-1);
            int zm = std::clamp(z - (axis==2)*step, 0, G-1);
            int xp = std::clamp(x + (axis==0)*step, 0, G-1);
            int yp = std::clamp(y + (axis==1)*step, 0, G-1);
            int zp = std::clamp(z + (axis==2)*step, 0, G-1);
            size_t c  = ((size_t)(z*G + y)*G + x)*3;
            size_t cm = ((size_t)(zm*G + ym)*G + xm)*3;
            size_t cp = ((size_t)(zp*G + yp)*G + xp)*3;
            for (int k = 0; k < 3; ++k)
              cur[c+k] = 0.25f*tmp[cm+k] + 0.5f*tmp[c+k] + 0.25f*tmp[cp+k];
          }
        }
        float w = (float)step;                       // ∝ scale → 1/r^2 profile
        for (size_t c = 0; c < illum.size(); ++c) illum[c] += w * cur[c];
        wsum += w;
      }
      for (size_t c = 0; c < illum.size(); ++c) lightGridCache[c] = illum[c] / wsum;
    }
    // Reference level = 90th percentile of lit cells, not the mean: the core
    // is orders of magnitude denser than the arms, so a mean-normalised field
    // makes the centre enormous and everything else nothing. Then a soft knee
    // (x/(1+x)) bounds it, so the bulge stays the brightest region without
    // saturating to white and swamping every local light source.
    {
      std::vector<float> lums;
      lums.reserve(lightGridCache.size()/3);
      for (size_t c = 0; c < lightGridCache.size(); c += 3) {
        float lum = lightGridCache[c]+lightGridCache[c+1]+lightGridCache[c+2];
        if (lum > 0.0f) lums.push_back(lum);
      }
      float ref = 1.0f;
      if (!lums.empty()) {
        size_t k = (size_t)(lums.size() * 0.90f);
        if (k >= lums.size()) k = lums.size() - 1;
        std::nth_element(lums.begin(), lums.begin()+k, lums.end());
        ref = std::max(lums[k], 1e-9f);
      }
      for (size_t c = 0; c < lightGridCache.size(); c += 3) {
        float lum = (lightGridCache[c]+lightGridCache[c+1]+lightGridCache[c+2]) / ref;
        float sc  = (lum > 1e-9f) ? (lum / (1.0f + lum)) / lum : 0.0f;
        lightGridCache[c+0] *= sc / ref;
        lightGridCache[c+1] *= sc / ref;
        lightGridCache[c+2] *= sc / ref;
      }
    }
    dustBakeLightInv = 1.0f;
    dustBakeCellW = std::max(std::max(ext.x, ext.y), ext.z) / (float)G;
    dustBakeR0    = 0.20f * std::max(std::max(ext.x, ext.y), ext.z);
    dustLightKey  = 0;   // force the light stage to follow
  }

  // ── Light stage: cheap relative to placement, so the dials below stay
  // responsive while dragging.
  unsigned long long lkey = mixKey(pkey, dustReddening);
  lkey = mixKey(lkey, skinDepth); lkey = mixKey(lkey, skinContrast);
  if (dustLightRGB.size() == n * 3 && lkey == dustLightKey) return;
  dustLightKey = lkey;

  auto cellOf = [&](float v, float l, float e) {
    return std::clamp((int)((v - l) / e * (G - 1) + 0.5f), 0, G - 1);
  };
  const int LOCAL_STEPS = 5;
  // C++ MIRROR of dustExtTilt() in src/shaders/dust_spectrum.glsl — change both
  // together. Milky Way R_V=3.1: 1 : 1.337 : 1.770 at reddening 1.
  float kR = 1.0f, kG = 1.0f + 0.337f * dustReddening, kB = 1.0f + 0.770f * dustReddening;
  float lstep = std::max(dustInfluence * dustClumpScale, 1e-6f) * std::max(skinDepth, 0.01f);

  int cap    = std::max(100, rtCloudPointCap);
  int stride = ((int)n > cap) ? ((int)n / cap) : 1;

  dustLightRGB.assign(n * 3, 0.0f);
  dustLightDir.assign(n * 3, 0.0f);
  for (size_t i = 0; i < n; i += (size_t)stride) {
    // Gate on the SAME group-max lane renderCloudRaytraced uploads: a puff is
    // drawn if ANY particle in its stride group is dusty, so it must be lit on
    // the same test. Gating on particle i alone left whole puffs dark — dust
    // in the picture that the light never touched.
    float groupLane = 0.0f;
    for (size_t j = i; j < i + (size_t)stride && j < n; ++j)
      groupLane = std::max(groupLane, dustLaneCache[j]);
    if (groupLane <= 0.04f) continue;
    float px=UVObjectMeshBuffer[i*3], py=UVObjectMeshBuffer[i*3+1], pz=UVObjectMeshBuffer[i*3+2];
    int cxi = cellOf(px,dustBakeLo[0],dustBakeExt[0]);
    int cyi = cellOf(py,dustBakeLo[1],dustBakeExt[1]);
    int czi = cellOf(pz,dustBakeLo[2],dustBakeExt[2]);
    auto lightAt = [&](int x, int y, int z, int k) {
      x=std::clamp(x,0,G-1); y=std::clamp(y,0,G-1); z=std::clamp(z,0,G-1);
      return lightGridCache[((size_t)(z*G + y)*G + x)*3 + k];
    };
    auto lumAt = [&](int x, int y, int z) {
      return lightAt(x,y,z,0) + lightAt(x,y,z,1) + lightAt(x,y,z,2);
    };

    // Incident starlight here, straight from the field the stars themselves
    // built — no invented falloff, no centroid. Bright where the picture is
    // bright, coloured like the stars doing the lighting.
    float Lr = lightAt(cxi,cyi,czi,0) * dustBakeLightInv;
    float Lg = lightAt(cxi,cyi,czi,1) * dustBakeLightInv;
    float Lb = lightAt(cxi,cyi,czi,2) * dustBakeLightInv;

    // Light DIRECTION = gradient of the light field: which way the nearest
    // concentration of starlight lies. Locally correct everywhere, unlike a
    // single galactic centre.
    float gx = lumAt(cxi+1,cyi,czi) - lumAt(cxi-1,cyi,czi);
    float gy = lumAt(cxi,cyi+1,czi) - lumAt(cxi,cyi-1,czi);
    float gz = lumAt(cxi,cyi,czi+1) - lumAt(cxi,cyi,czi-1);
    float gm = std::sqrt(gx*gx + gy*gy + gz*gz);
    float ux, uy, uz;
    if (gm > 1e-12f) { ux = gx/gm; uy = gy/gm; uz = gz/gm; }
    else {
      float vx = dustBakeCore[0]-px, vy = dustBakeCore[1]-py, vz = dustBakeCore[2]-pz;
      float d = std::max(std::sqrt(vx*vx+vy*vy+vz*vz), 1e-9f);
      ux = vx/d; uy = vy/d; uz = vz/d;
    }

    // Clump-scale skin shadow, marched toward the light: the lit flank of each
    // clump keeps its light, the interior loses it. This is the shape.
    float tauL = 0.0f;
    for (int s2 = 1; s2 <= LOCAL_STEPS; ++s2) {
      float t = lstep * (float)s2;
      tauL += rtDustLane(px + ux*t, py + uy*t, pz + uz*t,
                         dustInfluence, dustClumpScale, covAdj, dustContrast);
    }
    dustLightDir[i*3+0] = ux; dustLightDir[i*3+1] = uy; dustLightDir[i*3+2] = uz;
    dustLightRGB[i*3+0] = Lr * std::exp(-tauL * skinContrast * kR);
    dustLightRGB[i*3+1] = Lg * std::exp(-tauL * skinContrast * kG);
    dustLightRGB[i*3+2] = Lb * std::exp(-tauL * skinContrast * kB);
  }
}

// Dust-density map pass (screen-space rim light): draw the dust sprites once
// more, additively, with the frag in density-only mode. Runs right after the
// main cloud draw each frame, so buffers/uniforms are already current.
// Camera-relative placement for the cloud program: ONE double subtraction per
// cloud (centre - camera), then the GPU applies it per vertex. Shared by the
// main draw and the dust-density pass so neither depends on leftover state.
void RenderedObject::setCloudPlacementUniforms(const double cameraTranslate[3])
{
  {
    const bool live = dustLive && !isStarfield && anchorVbo[0] != 0 && anchorVbo[1] != 0;
    GLint l = ulocCached(program, "uDustLive"); if (l >= 0) glUniform1f(l, live ? 1.0f : 0.0f);
    l = ulocCached(program, "uDustMix");        if (l >= 0) glUniform4f(l, live ? dustMix : 0.0f, 0.0f, dustWide, dustLong);
    // A dust puff covers its star's share (cloudVert, uDustShare). The
    // spacing is of ALL the stars; dust is drawn from the first softRef.
    static const float shareK = []{ const char* e = std::getenv("DUST_SHARE");     return e ? (float)std::atof(e) : 1.0f; }();   // 0 = every puff its set size
    static const float shareM = []{ const char* e = std::getenv("DUST_SHARE_MAX"); return e ? (float)std::atof(e) : 6.0f; }();
    const double nAll = (double)std::max(1, starCount());
    const double nDst = (softRef > 0 && (double)softRef < nAll) ? (double)softRef : nAll;
    const double qd   = std::clamp((double)dustAxisQ, 0.0, 1.0);
    l = ulocCached(program, "uDustShare");
    if (l >= 0) glUniform2f(l, isStarfield ? 0.0f : shareK * (float)std::pow(nAll / nDst, 1.0 / 3.0 + (1.0 - qd) / 6.0), shareM);
  }
  double ox = (coordinates.x - gCamAnchor[0]) + cameraTranslate[0];
  double oy = (coordinates.y - gCamAnchor[1]) + cameraTranslate[1];
  double oz = (coordinates.z - gCamAnchor[2]) + cameraTranslate[2];
  float rm[9] = {1,0,0, 0,1,0, 0,0,1};
  if (rotationDeg.x != 0.0f || rotationDeg.y != 0.0f || rotationDeg.z != 0.0f) {
    double R[9];
    EulerDegToMat3d(rotationDeg, R);
    for (int i = 0; i < 9; ++i) rm[i] = (float)R[i];
  }
  GLint lo = ulocCached(program, "uCloudOrigin");
  if (lo >= 0) glUniform3f(lo, (float)ox, (float)oy, (float)oz);
  GLint lr = ulocCached(program, "uCloudRot");
  if (lr >= 0) glUniformMatrix3fv(lr, 1, GL_TRUE, rm);   // rm is row-major



  // Forward lens: this cloud's own offset from each hole, in double.
  uploadLensForwardUniforms(program, ox, oy, oz);
}

void RenderedObject::renderCloudDustDensity(const double cameraTranslate[3], const float viewRot[9],
                                            float fovDeg, int fbWidth, int fbHeight, float sizeK)
{
  if (!hasBeenRendered || !program) return;
  glBindVertexArray(vao);
  glUseProgram(program);
  transformPerspectiveMesh(program, cameraTranslate, viewRot, fovDeg, fbWidth, fbHeight);
  setCloudPlacementUniforms(cameraTranslate);
  glUniform1i(ulocCached(program, "uRealistic"),   1);
  glUniform1i(ulocCached(program, "uCloudPass"),   3);
  glUniform1i(ulocCached(program, "uDensityOnly"), 1);
  {
    // How large the cloud is in the view, against the size the lit-body
    // edge light (tonemapFrag) is right at: 1 = its radius is 72% of the
    // view's height or more. Smaller, the light is followed less far and
    // fades, and it is gone at a quarter of that size.
    const float sh = isStarfield ? 0.0f : rimViewShare;
    const GLint l  = ulocCached(program, "uRimFade"); if (l >= 0) glUniform1f(l, std::clamp(sh / 0.72f, 0.0f, 1.0f));
  }
  glUniform1f(ulocCached(program, "uHashScale"),   hashScale);   // per-object; the program is shared
  glUniform3f(ulocCached(program, "uDustAxis"), dustAxis[0], dustAxis[1], dustAxis[2]);
    glUniform4f(ulocCached(program, "uWeaveAxis"), weaveAxis[0], weaveAxis[1], weaveAxis[2], weaveAxis[3]);
  glUniform1f(ulocCached(program, "uDustFlatten"), dustFlatten);
  glUniform1f(ulocCached(program, "uDustScaleH"),  dustScaleH);
  glUniform1f(ulocCached(program, "uDustAxisQ"),   dustAxisQ);
  glUniform1f(ulocCached(program, "uCloudRms"),   0.5f * cloudRmsRadius);
  glUniform1f(ulocCached(program, "uCinePixelScale"), 1.0f);
  glUniform1f(ulocCached(program, "uViewportH"), (float)fbHeight * sizeK);   // sizeK: drawn into a part of the map that much smaller (Renderer::RunPostProcess)
  glUniform1f(ulocCached(program, "uSpriteRefH"), gSpriteRefHeight);

  glEnable(GL_PROGRAM_POINT_SIZE);
  glEnable(GL_BLEND);
  glBlendFunc(GL_ONE, GL_ONE);
  glDisable(GL_DEPTH_TEST);
  // NOTE: starfields deliberately draw the flat buffer here, NOT their chunks.
  // Feeding the rim-light density map real chunk density makes the screen-space
  // edge light act on galaxies and brightens them ~25% up close (measured: mean
  // 7.29 -> 9.14 inside a galaxy). That is a LOOK change, and the look is the
  // contract — it needs explicit sign-off, not a drive-by fix. Keep this call
  // byte-identical to the signed-off behaviour until then.
  // The cloud's own draw clamps at the far plane (renderCloud); this pass
  // clipped there. So from further off than the far plane the far side of a
  // cloud had no density, and the edge light went out along a line that
  // swept across it as the camera drew back. Real clouds only: a stand-in
  // past the far plane has never had an edge light, and stays so.
  if (!isStarfield) glEnable(GL_DEPTH_CLAMP);
  glDrawArrays(GL_POINTS, 0, (softRef > 0 && !isStarfield) ? std::min(bufferSize, softRef) : bufferSize);
  if (!isStarfield) glDisable(GL_DEPTH_CLAMP);
  glEnable(GL_DEPTH_TEST);
  // The post chain (bloom/tonemap) relies on overwrite semantics — leaking
  // additive blending here makes every later pass ACCUMULATE frame over frame
  // (runaway brightness), so restore the default state.
  glDisable(GL_BLEND);
  glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

  glUniform1i(ulocCached(program, "uDensityOnly"), 0);
  glBindVertexArray(0);
}

static const float kNoDustLight[3] = {0.0f, 0.0f, 0.0f};

void RenderedObject::renderCloudRaytracedDoppler(const double cameraTranslate[3],
                                                 std::vector<RayTracerObjectDoppler>& list,
                                                 float dustInfluence, float dustClumpScale,
                                                 float dustCoverage, float dustContrast)
{
  int particleCount = (int)UVObjectMeshBuffer.size() / 3;
  if (particleCount <= 0) return;

  bool rot = (rotationDeg.x != 0.0f || rotationDeg.y != 0.0f || rotationDeg.z != 0.0f);
  float R[9]; if (rot) eulerMat3(rotationDeg, R);

  int RT_CLOUD_CAP = std::max(100, rtCloudPointCap);
  int stride = (particleCount > RT_CLOUD_CAP) ? (particleCount / RT_CLOUD_CAP) : 1;

  float pRadius  = (cachedRenderMode == 1) ? 0.08f : 0.001f;
  float pObjType = (cachedRenderMode == 1) ? 4.0f  : 2.0f;

  if (cachedRenderMode == 0 && stride > 1)
    pRadius *= std::sqrt((float)stride);
  // A chunked galaxy's CPU copy is a small SAMPLE of its bufferSize stars —
  // scale the point radius so the RT coverage matches the full population.
  if (isStarfield && cachedRenderMode == 0 && bufferSize > particleCount && particleCount > 0)
    pRadius *= std::sqrt((float)bufferSize / (float)particleCount);

  for (int i = 0; i < particleCount; i += stride)
  {
    int   fi           = i * 3;
    float adjustedMass = cachedNebulaScatterScale * (float)stride;
    if (cachedRenderMode == 0) adjustedMass = cachedNebulaScatterScale;

    float pRad = pRadius;
    if (cachedRenderMode == 1 && cachedParticleSizeSpread > 0.0f) {
      uint32_t h = static_cast<uint32_t>(i) * 2654435761u;
      float t = static_cast<float>(h) / 4294967295.0f;
      float varied;
      if      (t < 0.65f) varied = 0.025f + 0.035f * (t / 0.65f);
      else if (t < 0.90f) varied = 0.060f + 0.040f * ((t - 0.65f) / 0.25f);
      else                varied = 0.100f + 0.120f * ((t - 0.90f) / 0.10f);
      pRad = 0.08f * (1.0f - cachedParticleSizeSpread) + varied * cachedParticleSizeSpread;
    }

    vec3 vel = (i < (int)cloudParticles.size()) ? cloudParticles[i].velocity : vec3{0,0,0};
    float rx = UVObjectMeshBuffer[fi], ry = UVObjectMeshBuffer[fi+1], rz = UVObjectMeshBuffer[fi+2];
    // Per-particle dust lane (raster's predicate, same group-max + coverage
    // calibration as renderCloudRaytraced) so Doppler RT places dust identically.
    float pLane = 0.0f;
    if (cachedRenderMode == 0 && dustInfluence > 0.0f) {
      float covAdj = std::min(dustCoverage + 0.05f, 1.0f);
      for (int j = i; j < i + stride && j < particleCount; ++j)
        pLane = std::max(pLane,
                         rtDustLane(UVObjectMeshBuffer[j*3], UVObjectMeshBuffer[j*3+1], UVObjectMeshBuffer[j*3+2],
                                    dustInfluence, dustClumpScale, covAdj, dustContrast));
    }
    // Same baked in-scatter data the non-Doppler path ships: light colour in
    // the free colour lanes, light direction in the unused rotation lane.
    const float* dl = (dustLightRGB.size() == (size_t)particleCount*3)
                    ? &dustLightRGB[(size_t)i*3] : kNoDustLight;
    const float* dd = (dustLightDir.size() == (size_t)particleCount*3)
                    ? &dustLightDir[(size_t)i*3] : kNoDustLight;
    float ldx = dd[0], ldy = dd[1], ldz = dd[2];
    if (rot) {
      float ox = R[0]*rx + R[1]*ry + R[2]*rz;
      float oy = R[3]*rx + R[4]*ry + R[5]*rz;
      float oz = R[6]*rx + R[7]*ry + R[8]*rz;
      rx = ox; ry = oy; rz = oz;
      float dxr = R[0]*ldx + R[1]*ldy + R[2]*ldz;
      float dyr = R[3]*ldx + R[4]*ldy + R[5]*ldz;
      float dzr = R[6]*ldx + R[7]*ldy + R[8]*ldz;
      ldx = dxr; ldy = dyr; ldz = dzr;
    }
    list.push_back(RayTracerObjectDoppler{
      vec4{
        rx + (float)((coordinates.x - gCamAnchor[0]) + cameraTranslate[0]),
        ry + (float)((coordinates.y - gCamAnchor[1]) + cameraTranslate[1]),
        rz + (float)((coordinates.z - gCamAnchor[2]) + cameraTranslate[2]),
        0},
      adjustedMass, pRad, cachedTemperature, pObjType,
      vec4{pLane, dl[0], dl[1], dl[2]},
      vec4{vel.x, vel.y, vel.z, 0},
      vec4{0,0,0,0}, vec4{0,0,0,0},
      vec4{ldx, ldy, ldz, 0}});
  }
}

void RenderedObject::renderCloudRaytraced(const double cameraTranslate[3], std::vector<RayTracerObject>& raytracerObjectList,
                                          float dustInfluence, float dustClumpScale,
                                          float dustCoverage, float dustContrast)
{
  int particleCount = (int)UVObjectMeshBuffer.size() / 3;
  if (particleCount <= 0) return;

  // Cap the number of particles sent to the GPU SSBO.  Each particle becomes a
  // separate object the shader iterates at every integration step, so large
  // clouds (50k+) in geodesic/acyclic mode cause per-strip work that exceeds
  // the GPU watchdog even with glFinish between strips.  We uniformly subsample
  // to at most RT_CLOUD_CAP representative particles.  For nebula (Beer-Lambert)
  // mode the mass is scaled by the stride so total optical depth is preserved.
  int RT_CLOUD_CAP = std::max(100, rtCloudPointCap);
  int stride = (particleCount > RT_CLOUD_CAP) ? (particleCount / RT_CLOUD_CAP) : 1;

  bool rot = (rotationDeg.x != 0.0f || rotationDeg.y != 0.0f || rotationDeg.z != 0.0f);
  float R[9]; if (rot) eulerMat3(rotationDeg, R);

  float pRadius  = (cachedRenderMode == 1) ? 0.08f : 0.001f;
  float pObjType = (cachedRenderMode == 1) ? 4.0f  : 2.0f;

  // For points mode, widen each representative particle so the total projected
  // coverage (∝ radius²) stays the same after subsampling.
  if (cachedRenderMode == 0 && stride > 1)
    pRadius *= std::sqrt((float)stride);
  // Chunked galaxies: the CPU copy is a sample of bufferSize stars (see above).
  if (isStarfield && cachedRenderMode == 0 && bufferSize > particleCount && particleCount > 0)
    pRadius *= std::sqrt((float)bufferSize / (float)particleCount);

  for (int i = 0; i < particleCount; i += stride)
  {
    int   fi           = i * 3;
    float adjustedMass = cachedNebulaScatterScale * (float)stride; // scale for nebula mode
    if (cachedRenderMode == 0) adjustedMass = cachedNebulaScatterScale; // points mode: no mass scaling

    float pRad = pRadius;
    if (cachedRenderMode == 1 && cachedParticleSizeSpread > 0.0f) {
      uint32_t h = static_cast<uint32_t>(i) * 2654435761u;
      float t = static_cast<float>(h) / 4294967295.0f;
      float varied;
      if      (t < 0.65f) varied = 0.025f + 0.035f * (t / 0.65f);
      else if (t < 0.90f) varied = 0.060f + 0.040f * ((t - 0.65f) / 0.25f);
      else                varied = 0.100f + 0.120f * ((t - 0.90f) / 0.10f);
      pRad = 0.08f * (1.0f - cachedParticleSizeSpread) + varied * cachedParticleSizeSpread;
    }

    float rx = UVObjectMeshBuffer[fi], ry = UVObjectMeshBuffer[fi+1], rz = UVObjectMeshBuffer[fi+2];
    const float* dl = (dustLightRGB.size() == (size_t)particleCount*3)
                    ? &dustLightRGB[(size_t)i*3] : kNoDustLight;
    const float* dd = (dustLightDir.size() == (size_t)particleCount*3)
                    ? &dustLightDir[(size_t)i*3] : kNoDustLight;
    // Dust lane as the MAX over this point's FULL stride group (every real
    // particle it stands in for): the point is dusty if ANY particle it
    // represents is. Keeps the field's crisp 0-or-1 contrast, makes dust
    // coverage track the full particle set (independent of the Star Points
    // cap), and reduces to plain per-particle sampling when stride = 1.
    // Positions are RAW local (the raster's aPos): the raster's exact predicate.
    // Coverage is nudged UP slightly: at equal slider values RT reads ~0.05
    // less covered than the raster (its per-point puffs fill less area than
    // the raster's carved sprites), so this keeps one shared slider matching.
    float pLane = 0.0f;
    if (cachedRenderMode == 0 && dustInfluence > 0.0f) {
      float covAdj = std::min(dustCoverage + 0.05f, 1.0f);
      for (int j = i; j < i + stride && j < particleCount; ++j)
        pLane = std::max(pLane,
                         rtDustLane(UVObjectMeshBuffer[j*3], UVObjectMeshBuffer[j*3+1], UVObjectMeshBuffer[j*3+2],
                                    dustInfluence, dustClumpScale, covAdj, dustContrast));
    }
    float ldx = dd[0], ldy = dd[1], ldz = dd[2];
    if (rot) {
      float ox = R[0]*rx + R[1]*ry + R[2]*rz;
      float oy = R[3]*rx + R[4]*ry + R[5]*rz;
      float oz = R[6]*rx + R[7]*ry + R[8]*rz;
      rx = ox; ry = oy; rz = oz;
      // the light direction lives in the same local frame → rotate it too
      float dxr = R[0]*ldx + R[1]*ldy + R[2]*ldz;
      float dyr = R[3]*ldx + R[4]*ldy + R[5]*ldz;
      float dzr = R[6]*ldx + R[7]*ldy + R[8]*ldz;
      ldx = dxr; ldy = dyr; ldz = dzr;
    }
    raytracerObjectList.push_back(RayTracerObject{
      vec4{
        rx + (float)((coordinates.x - gCamAnchor[0]) + cameraTranslate[0]),
        ry + (float)((coordinates.y - gCamAnchor[1]) + cameraTranslate[1]),
        rz + (float)((coordinates.z - gCamAnchor[2]) + cameraTranslate[2]),
        0},
      adjustedMass, pRad, cachedTemperature, pObjType,
      vec4{pLane, dl[0], dl[1], dl[2]},
      vec4{0,0,0,0}, vec4{0,0,0,0},
      vec4{ldx, ldy, ldz, 0}});
  }
}

void RenderedObject::renderMesh(const double cameraTranslate[3], const float viewRot[9], float fovDeg, int fbWidth, int fbHeight)
{
  if (!hasBeenRendered) {
    setupRender();
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, UVObjectMeshBuffer.size() * sizeof(float),
                 UVObjectMeshBuffer.data(), GL_STATIC_DRAW);
    hasBeenRendered = true;
  }
  glBindVertexArray(vao);
  glUseProgram(program);
  applyStarLighting();

  if (hasTexture && hasTextureUniform != (unsigned int)-1) {
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, textureID);
    glUniform1i(textureSamplerUniform, 0);
    glUniform1i(hasTextureUniform, 1);
  } else if (hasTextureUniform != (unsigned int)-1) {
    glUniform1i(hasTextureUniform, 0);
  }

  if (hasNormalMap && hasNormalMapUniform != (unsigned int)-1) {
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, normalMapID);
    glUniform1i(normalMapUniform, 1);
    glUniform1i(hasNormalMapUniform, 1);
    if (normalStrengthUniform != (unsigned int)-1)
      glUniform1f(normalStrengthUniform, normalStrength);
    glActiveTexture(GL_TEXTURE0);
  } else if (hasNormalMapUniform != (unsigned int)-1) {
    glUniform1i(hasNormalMapUniform, 0);
  }

  if (hasNightMap && hasNightMapUniform != (unsigned int)-1) {
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, nightMapID);
    glUniform1i(nightMapUniform, 2);
    glUniform1i(hasNightMapUniform, 1);
    if (nightStrengthUniform != (unsigned int)-1)
      glUniform1f(nightStrengthUniform, nightStrength);
    glActiveTexture(GL_TEXTURE0);
  } else if (hasNightMapUniform != (unsigned int)-1) {
    glUniform1i(hasNightMapUniform, 0);
  }

  if (realisticUniform != (unsigned int)-1)
    glUniform1i(realisticUniform, realisticShading ? 1 : 0);
  {
    // Only free OBJ meshes need two-sided lighting; spheres don't — flipping
    // their back-face normals lights the silhouette into a bright rim.
    GLint tsLoc = ulocCached(program, "uTwoSided");
    if (tsLoc >= 0) glUniform1i(tsLoc, freeMesh ? 1 : 0);
  }
  {
    // Procedural cloud layer (coverage 0 = off). Per-draw lookup, cost-free.
    GLint c0 = ulocCached(program, "uCloudP0");
    if (c0 >= 0) glUniform4f(c0, rtCloudP0.x, rtCloudP0.y, rtCloudP0.z, rtCloudP0.w);
    GLint c1 = ulocCached(program, "uCloudP1");
    if (c1 >= 0) glUniform4f(c1, rtCloudP1.x, rtCloudP1.y, rtCloudP1.z, rtCloudP1.w);
    // how much of the flat cloud layer shows: less where the ground view's own sky draws the clouds
    GLint cs = ulocCached(program, "uCloudShow");
    if (cs >= 0) glUniform1f(cs, cloudShow);
  }
  {
    // Ring shadows. The count goes up on EVERY draw, not just when this object
    // has rings: the program is shared, so a planet with rings would otherwise
    // leave its uRingCount behind and stripe the next planet drawn after it.
    GLint rcLoc = ulocCached(program, "uRingCount");
    if (rcLoc >= 0) {
      const int n = (int)std::min(resolvedRings.size(), (size_t)8);
      glUniform1i(rcLoc, n);
      if (n > 0) {
        float rot[8 * 9], geom[8 * 4], shape[8 * 4], cen[8 * 4], p0[8 * 4], p1[8 * 4];
        auto pack = [](float* dst, int i, const vec4& v) {
          dst[i*4+0] = v.x; dst[i*4+1] = v.y; dst[i*4+2] = v.z; dst[i*4+3] = v.w;
        };
        for (int i = 0; i < n; i++) {
          std::memcpy(&rot[i * 9], resolvedRings[i].rot, 9 * sizeof(float));
          pack(geom,  i, resolvedRings[i].geom);
          pack(shape, i, resolvedRings[i].shape);
          pack(cen,   i, resolvedRings[i].center);
          pack(p0,    i, resolvedRings[i].prof0);
          pack(p1,    i, resolvedRings[i].prof1);
        }
        GLint l;
        if ((l = ulocCached(program, "uRingRot"))    >= 0) glUniformMatrix3fv(l, n, GL_TRUE, rot);
        if ((l = ulocCached(program, "uRingGeom"))   >= 0) glUniform4fv(l, n, geom);
        if ((l = ulocCached(program, "uRingShape"))  >= 0) glUniform4fv(l, n, shape);
        if ((l = ulocCached(program, "uRingCenter")) >= 0) glUniform4fv(l, n, cen);
        if ((l = ulocCached(program, "uRingProf0"))  >= 0) glUniform4fv(l, n, p0);
        if ((l = ulocCached(program, "uRingProf1"))  >= 0) glUniform4fv(l, n, p1);
      }
    }
  }

  {
    // Blasts on the cloud deck, in the body's own axes (the deck is read in them).
    GLint bn = ulocCached(program, "uBlastN");
    if (bn >= 0) {
      const int n = std::min(blastN, 4);
      glUniform1i(bn, n);
      GLint l;
      if (n > 0 && (l = ulocCached(program, "uBlastA")) >= 0) glUniform4fv(l, n, blastA);
      if (n > 0 && (l = ulocCached(program, "uBlastB")) >= 0) glUniform4fv(l, n, blastB);
    }
  }
  {
    // Craters. The count goes up on every draw, as the ring count does.
    GLint cn = ulocCached(program, "uCraterN");
    if (cn >= 0) {
      const int n = std::min(craterN, 4);
      glUniform1i(cn, n);
      if (n > 0) {
        double R[9]; EulerDegToMat3d(rotationDeg, R);
        float a[16];
        for (int i = 0; i < n; ++i) {
          const float* d = &craterA[i * 4];
          a[i*4+0] = (float)(R[0]*d[0] + R[1]*d[1] + R[2]*d[2]);
          a[i*4+1] = (float)(R[3]*d[0] + R[4]*d[1] + R[5]*d[2]);
          a[i*4+2] = (float)(R[6]*d[0] + R[7]*d[1] + R[8]*d[2]);
          a[i*4+3] = d[3];
        }
        GLint l;
        if ((l = ulocCached(program, "uCraterA")) >= 0) glUniform4fv(l, n, a);
        if ((l = ulocCached(program, "uCraterB")) >= 0) glUniform4fv(l, n, craterB);
        if ((l = ulocCached(program, "uCraterC")) >= 0) glUniform4fv(l, n, craterC);
        if ((l = ulocCached(program, "uCraterD")) >= 0) glUniform4fv(l, n, craterD);
        if ((l = ulocCached(program, "uCraterE")) >= 0) glUniform4fv(l, n, craterE);
        if ((l = ulocCached(program, "uCraterF")) >= 0) glUniform4fv(l, n, craterF);
        if ((l = ulocCached(program, "uCraterG")) >= 0) glUniform4fv(l, n, craterG);
        if ((l = ulocCached(program, "uCraterH")) >= 0) glUniform4fv(l, n, craterH);
      }
    }
  }

  // Star surface params. The apparent radius in pixels rides in p0.w, and every
  // layer of the surface is gated on it, so a distant star costs nothing. Only
  // uploaded when the surface is actually on, so a plain star is untouched.
  if (starP0.y > 0.0f) {
    GLint l0 = ulocCached(program, "uStarP0");
    if (l0 >= 0) {
      float px = 0.0f;
      const double rx = (coordinates.x - gCamAnchor[0]) + cameraTranslate[0] + localOffset.x;
      const double ry = (coordinates.y - gCamAnchor[1]) + cameraTranslate[1] + localOffset.y;
      const double rz = (coordinates.z - gCamAnchor[2]) + cameraTranslate[2] + localOffset.z;
      const double depth = -((double)viewRot[6]*rx + (double)viewRot[7]*ry + (double)viewRot[8]*rz);
      const double tanV  = std::tan((double)fovDeg * 3.14159265358979 / 180.0 * 0.5);
      if (depth > 1e-12 && tanV > 1e-12)
        px = (float)((double)radius / (tanV * depth) * 0.5 * (double)fbHeight);
      glUniform4f(l0, starP0.x, starP0.y, starP0.z, px);
      GLint l1 = ulocCached(program, "uStarP1");
      if (l1 >= 0) glUniform4f(l1, starP1.x, starP1.y, starP1.z, starP1.w);
      GLint lt = ulocCached(program, "uStarTime");
      if (lt >= 0) glUniform1f(lt, starTime);
    }
  }

  transformPerspectiveMesh(program, cameraTranslate, viewRot, fovDeg, fbWidth, fbHeight);
  if (isNebulaVolume) {
    // The sphere is only the bounds of a ray-march (nebulaFrag.glsl). The
    // shader keeps just the far face, so culling is irrelevant; the result is
    // premultiplied emission over transmittance: dst = col + T * dst.
    GLint l;
    if (!nebVolumeTex) return;                          // not baked yet (Renderer::BakeNebulaVolume)
    if ((l = ulocCached(program, "uNebRadius"))     >= 0) glUniform1f(l, radius);
    if ((l = ulocCached(program, "uNebExtent"))     >= 0) glUniform3f(l, nebExtent.x, nebExtent.y, nebExtent.z);
    if ((l = ulocCached(program, "uNebSeed"))       >= 0) glUniform1f(l, nebSeed);
    if ((l = ulocCached(program, "uNebPalette"))    >= 0) glUniform1i(l, nebPalette);
    // Emission on the star-field scale in the cinematic view (the nav view has
    // no such scale: its clouds are plain points). Absorption is untouched.
    if ((l = ulocCached(program, "uNebEmission"))   >= 0) glUniform1f(l, nebEmission * (realisticShading ? cineStarFieldGain : 1.0f));
    if ((l = ulocCached(program, "uNebDust"))       >= 0) glUniform1f(l, nebDust);
    if ((l = ulocCached(program, "uNebSteps"))      >= 0) glUniform1i(l, realisticShading ? nebSteps : std::max(nebSteps / 2, 12));
    glActiveTexture(GL_TEXTURE5);
    glBindTexture(GL_TEXTURE_3D, nebVolumeTex);
    if ((l = ulocCached(program, "uVolume"))        >= 0) glUniform1i(l, 5);
    glActiveTexture(GL_TEXTURE0);
    // ONE fragment per pixel, chosen WITHOUT the proxy's depth or winding — both
    // failed under this project's extreme near/far ratio (depth ties in facet
    // patterns close up) and the sphere's inconsistent winding (culling punched
    // polygon holes far away). Cull nothing, DISABLE depth entirely, and let the
    // shader keep a fragment only if it is the FRONT (nearest) box intersection
    // (uNebPickFront): exactly the near face survives, and it marches the whole
    // analytic [t0,t1]. Occlusion by solids in front is done in the shader
    // against the blitted scene depth, sampled as a texture (uSceneDepth).
    // No depth: the shader's near/far pick dedupes. (A solid in front is not
    // occluded here — follow-up.)
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    // Into the ACCUMULATION buffer (cleared to col 0, T 1): colour composites
    // over what is there, transmittance MULTIPLIES. (ONE, SRC_ALPHA) for the
    // alpha too would give T + T·1 = 2T — the background came out twice as
    // bright. The scene composite (EndNebulaPass) then applies dst = col + T·scene.
    glBlendFuncSeparate(GL_ONE, GL_SRC_ALPHA, GL_ZERO, GL_SRC_ALPHA);
    glDrawArrays(GL_TRIANGLES, 0, bufferSize);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDisable(GL_BLEND);
    glEnable(GL_DEPTH_TEST);
    return;
  }
  // Cull the inside (back) faces of a solid sphere. Without this the far
  // hemisphere's triangles z-fight through the near one at high zoom (the
  // night-side horizontal stripes). The sphere is wound CCW-outside and the app
  // never changes glFrontFace (default GL_CCW — this is the ONLY glFrontFace/
  // glCullFace user besides the atmosphere, which sets its own each draw), so
  // GL_BACK is correct and leaves no state the atmosphere/rings depend on:
  // we do NOT touch glFrontFace, and disable culling again right after.
  const bool cullSolid = (meshType == MeshType::sphere);
  if (cullSolid) { glEnable(GL_CULL_FACE); glCullFace(GL_BACK); }
  glDrawArrays(GL_TRIANGLES, 0, bufferSize);
  if (cullSolid) glDisable(GL_CULL_FACE);
}

//Plane is also a raytracer screen
void RenderedObject::renderPlane(const double cameraTranslate[3],
                                 const std::vector<RayTracerObject>& rayTracedObjectList,
                                 const float viewRot[9], float fovDeg,
                                 int fbWidth, int fbHeight)
{
  if(!hasBeenRendered) { setupRender(); }

  // Upload all raytrace objects to the SSBO so the shader can see them
  glBindBuffer(GL_SHADER_STORAGE_BUFFER, ssboObjects);
  glBufferData(GL_SHADER_STORAGE_BUFFER,
               rayTracedObjectList.size() * sizeof(RayTracerObject),
               rayTracedObjectList.data(),
               GL_DYNAMIC_DRAW);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, ssboObjects);

  glBindVertexArray(vao);
  glBindBuffer(GL_ARRAY_BUFFER, vbo);
  glBufferData(GL_ARRAY_BUFFER, UVObjectMeshBuffer.size()*sizeof(float), &UVObjectMeshBuffer[0], GL_STATIC_DRAW);
  glUseProgram(program);

  // Upload object count uniform
  if (objectCountUniform != (unsigned int)-1)
    glUniform1i(objectCountUniform, (int)rayTracedObjectList.size());

  transformPerspectiveMesh(program, cameraTranslate, viewRot, fovDeg, fbWidth, fbHeight);
  glDrawArrays(GL_TRIANGLES, 0, bufferSize);
  hasBeenRendered=true;
}

void RenderedObject::renderSkybox(const double cameraTranslate[3], const float viewRot[9], float fovDeg,
                                  int fbWidth, int fbHeight, float exposure)
{
  if (!hasTexture) return;
  if (!hasBeenRendered) { setupRender(); }

  glBindVertexArray(vao);
  glBindBuffer(GL_ARRAY_BUFFER, vbo);
  glBufferData(GL_ARRAY_BUFFER, UVObjectMeshBuffer.size()*sizeof(float), UVObjectMeshBuffer.data(), GL_STATIC_DRAW);
  glUseProgram(program);
  transformPerspectiveMesh(program, cameraTranslate, viewRot, fovDeg, fbWidth, fbHeight);

  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, textureID);
  if (textureSamplerUniform != (unsigned int)-1)
    glUniform1i(textureSamplerUniform, 0);
  GLint expLoc = ulocCached(program, "uExposure");
  if (expLoc >= 0) glUniform1f(expLoc, exposure);

  // Sky is infinitely far: draw first, never write depth
  glDepthMask(GL_FALSE);
  glDrawArrays(GL_TRIANGLES, 0, bufferSize);
  glDepthMask(GL_TRUE);
  hasBeenRendered = true;
}

// A unit annulus: (radial 0..1, azimuth) per vertex, laid out exactly like a
// generated sphere (pos/normal/uv) so it rides the existing sphere attribute
// path. ringVert turns it into the actual ring, which is what lets ONE mesh
// serve every ring on the planet — a second ring costs a draw call, not memory.
void RenderedObject::GenerateRingMesh(int radialSegments, int azimuthSegments)
{
  meshType        = MeshType::sphere;   // pos(3)+normal(3)+uv(2) attribute layout
  hasBeenRendered = false;
  freeMesh        = false;
  radius          = 0.0f;
  freeUnitBuffer.clear();
  bvhTris.clear();
  bvhNodes.clear();

  const int nr = std::max(radialSegments, 1);
  const int na = std::max(azimuthSegments, 3);
  const float kTwoPi = 6.28318530717958647692f;

  bufferSize = nr * na * 6;
  UVObjectMeshBuffer.clear();
  UVObjectMeshBuffer.resize((size_t)bufferSize * 8);

  int idx = 0;
  auto emit = [&](float u, float th) {
    UVObjectMeshBuffer[idx++] = std::cos(th);
    UVObjectMeshBuffer[idx++] = 0.0f;
    UVObjectMeshBuffer[idx++] = std::sin(th);
    UVObjectMeshBuffer[idx++] = 0.0f;
    UVObjectMeshBuffer[idx++] = 1.0f;
    UVObjectMeshBuffer[idx++] = 0.0f;
    UVObjectMeshBuffer[idx++] = u;
    UVObjectMeshBuffer[idx++] = th;
  };

  for (int i = 0; i < nr; i++) {
    const float u0 = (float)i / (float)nr;
    const float u1 = (float)(i + 1) / (float)nr;
    for (int j = 0; j < na; j++) {
      const float t0 = kTwoPi * (float)j / (float)na;
      const float t1 = kTwoPi * (float)(j + 1) / (float)na;
      emit(u0, t0); emit(u1, t0); emit(u1, t1);
      emit(u0, t0); emit(u1, t1); emit(u0, t1);
    }
  }
}

void RenderedObject::renderRing(const double cameraTranslate[3], const float viewRot[9], float fovDeg,
                                int fbWidth, int fbHeight,
                                float planetRadius, const PlanetRing& ring, bool realistic)
{
  if (!program || ring.outerRadius <= ring.innerRadius) return;
  if (!hasBeenRendered) {
    setupRender();
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, UVObjectMeshBuffer.size() * sizeof(float),
                 UVObjectMeshBuffer.data(), GL_STATIC_DRAW);
    hasBeenRendered = true;
  }
  glBindVertexArray(vao);
  glUseProgram(program);
  applyStarLighting();
  transformPerspectiveMesh(program, cameraTranslate, viewRot, fovDeg, fbWidth, fbHeight);

  // Ring local -> world: the mean plane, then the extra tilt about the ring's
  // own X axis (so the tilt slider stays independent of the Euler triple).
  float R[9];
  eulerMat3(ring.orientation, R);
  const float d2r = 0.01745329252f;
  const float ct = std::cos(ring.tilt * d2r), st = std::sin(ring.tilt * d2r);
  const float T[9] = { 1, 0, 0,  0, ct, -st,  0, st, ct };
  float M[9];
  for (int r = 0; r < 3; r++)
    for (int c = 0; c < 3; c++)
      M[r * 3 + c] = R[r * 3 + 0] * T[0 * 3 + c]
                   + R[r * 3 + 1] * T[1 * 3 + c]
                   + R[r * 3 + 2] * T[2 * 3 + c];

  glUniformMatrix3fv(ulocCached(program, "uRingRot"), 1, GL_TRUE, M);
  glUniform1f(ulocCached(program, "uRingInner"),    ring.innerRadius * planetRadius);
  glUniform1f(ulocCached(program, "uRingOuter"),    ring.outerRadius * planetRadius);
  glUniform1f(ulocCached(program, "uRingEcc"),      ring.eccentricity);
  glUniform1f(ulocCached(program, "uRingEccAngle"), ring.eccentricityAngle * d2r);
  glUniform1f(ulocCached(program, "uRingWarp"),     ring.warp);
  glUniform3f(ulocCached(program, "uRingCenter"),
              ring.centerOffset.x * planetRadius,
              ring.centerOffset.y * planetRadius,
              ring.centerOffset.z * planetRadius);

  glUniform1f(ulocCached(program, "uPlanetRadius"),  planetRadius);
  glUniform3f(ulocCached(program, "uRingColorInner"),
              ring.color.x, ring.color.y, ring.color.z);
  glUniform3f(ulocCached(program, "uRingColorOuter"),
              ring.colorOuter.x, ring.colorOuter.y, ring.colorOuter.z);
  glUniform1f(ulocCached(program, "uRingOpacity"),   ring.opacity);
  glUniform1f(ulocCached(program, "uRingEdgeSoft"),  ring.edgeSoftness);
  glUniform4f(ulocCached(program, "uRingProf0"),
              ring.banding, ring.gapCount, ring.gapWidth, ring.gapDepth);
  glUniform4f(ulocCached(program, "uRingProf1"),
              ring.zoneContrast, ring.detail, ring.seed, 0.0f);
  glUniform1f(ulocCached(program, "uRingFalloff"),   ring.verticalFalloff);
  // Thickness only ever appears as the ratio that decides where edge-on
  // thickening stops (past it the ray leaves the ring radially instead).
  glUniform1f(ulocCached(program, "uRingMaxPath"),
              ring.outerRadius / std::max(ring.thickness, 1e-6f));
  glUniform1i(ulocCached(program, "uRealistic"), realistic ? 1 : 0);

  // Translucent and two-sided: depth-TESTED so the planet hides the far half,
  // but never depth-written, so the two halves blend instead of clipping.
  glEnable(GL_BLEND);
  glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  glDisable(GL_CULL_FACE);
  glDepthMask(GL_FALSE);

  glDrawArrays(GL_TRIANGLES, 0, bufferSize);

  glDepthMask(GL_TRUE);
  glDisable(GL_BLEND);
  glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
}

void RenderedObject::renderAtmosphere(const double cameraTranslate[3], const float viewRot[9], float fovDeg,
                                      int fbWidth, int fbHeight,
                                      float planetRadius, float atmoRadius,
                                      float falloff, float intensity, vec3 scatter, float show,
                                      const AirShock* shock)
{
  if (!hasBeenRendered) {
    setupRender();
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, UVObjectMeshBuffer.size() * sizeof(float),
                 UVObjectMeshBuffer.data(), GL_STATIC_DRAW);
    hasBeenRendered = true;
  }
  glBindVertexArray(vao);
  glUseProgram(program);
  applyStarLighting();
  transformPerspectiveMesh(program, cameraTranslate, viewRot, fovDeg, fbWidth, fbHeight);

  glUniform1f(ulocCached(program, "uPlanetRadius"),     planetRadius);
  glUniform1f(ulocCached(program, "uAtmosphereRadius"), atmoRadius);
  glUniform1f(ulocCached(program, "uDensityFalloff"),   falloff);
  glUniform1f(ulocCached(program, "uIntensity"),        intensity);
  glUniform1f(ulocCached(program, "uShow"),             show);
  glUniform3f(ulocCached(program, "uScatterColor"),     scatter.x, scatter.y, scatter.z);
  const AirShock none;
  const AirShock& sh = shock ? *shock : none;
  glUniform1f(ulocCached(program, "uColl"), sh.on);       // every draw: the program is shared
  {
    // The shape of the air: the planet's stretch (identity when round), and its inverse.
    const float* q = sh.shape;
    const double M[3][3] = {{q[0], q[3], q[4]}, {q[3], q[1], q[5]}, {q[4], q[5], q[2]}};
    const double det = M[0][0] * (M[1][1] * M[2][2] - M[1][2] * M[2][1]) - M[0][1] * (M[1][0] * M[2][2] - M[1][2] * M[2][0]) + M[0][2] * (M[1][0] * M[2][1] - M[1][1] * M[2][0]);
    float S[9], Si[9];
    for (int r = 0; r < 3; ++r) for (int c = 0; c < 3; ++c) S[r * 3 + c] = (float)M[r][c];
    if (std::abs(det) > 1e-9) {
      const double inv[9] = {
        (M[1][1] * M[2][2] - M[1][2] * M[2][1]) / det, (M[0][2] * M[2][1] - M[0][1] * M[2][2]) / det, (M[0][1] * M[1][2] - M[0][2] * M[1][1]) / det,
        (M[1][2] * M[2][0] - M[1][0] * M[2][2]) / det, (M[0][0] * M[2][2] - M[0][2] * M[2][0]) / det, (M[0][2] * M[1][0] - M[0][0] * M[1][2]) / det,
        (M[1][0] * M[2][1] - M[1][1] * M[2][0]) / det, (M[0][1] * M[2][0] - M[0][0] * M[2][1]) / det, (M[0][0] * M[1][1] - M[0][1] * M[1][0]) / det};
      for (int i = 0; i < 9; ++i) Si[i] = (float)inv[i];
    } else for (int i = 0; i < 9; ++i) Si[i] = (i % 4 == 0) ? 1.0f : 0.0f;
    glUniformMatrix3fv(ulocCached(program, "uShape"), 1, GL_TRUE, S);
    glUniformMatrix3fv(ulocCached(program, "uShapeInv"), 1, GL_TRUE, Si);
  }
  if (sh.on > 0.0f) {
    glUniform3f(ulocCached(program, "uCollOther"), sh.other.x, sh.other.y, sh.other.z);
    glUniform1f(ulocCached(program, "uCollOtherR"), sh.otherR);
    glUniform3f(ulocCached(program, "uCollHit"), sh.hit.x, sh.hit.y, sh.hit.z);
    glUniform4f(ulocCached(program, "uCollT"), sh.since, sh.rate, sh.hard, sh.hotGain);
    glUniform3f(ulocCached(program, "uCollP"), sh.band, sh.plasma, sh.scale);
    glUniform1f(ulocCached(program, "uHotSqueeze"), sh.hotSqueeze);
    glUniform1f(ulocCached(program, "uCollS"), sh.blow);
    glUniform1f(ulocCached(program, "uCollF"), sh.front);
    glUniform4fv(ulocCached(program, "uImpG"), 1, sh.impG);
    glUniform4fv(ulocCached(program, "uImpH"), 1, sh.impH);
    glUniform4fv(ulocCached(program, "uImpK"), 1, sh.impK);
    glUniform4fv(ulocCached(program, "uImpS"), 1, sh.impS);
  }

  // Back faces only so the shell renders from inside the atmosphere too.
  // Its own planet is handled analytically in the shader. Other bodies hide it
  // through the depth test: the shader writes the depth of the ray's ENTRY into
  // the shell (not the back face being rasterised), tested but never written.
  glEnable(GL_BLEND);
  glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  glEnable(GL_CULL_FACE);
  glCullFace(GL_FRONT);
  glEnable(GL_DEPTH_TEST);
  glDepthFunc(GL_GREATER);   // reversed-Z
  glDepthMask(GL_FALSE);

  glDrawArrays(GL_TRIANGLES, 0, bufferSize);

  glDepthMask(GL_TRUE);
  glEnable(GL_DEPTH_TEST);
  glDisable(GL_CULL_FACE);
  glDisable(GL_BLEND);
}


// ── Starfield loading ────────────────────────────────────────────────────────
// Reads the chunked .starfield index plus its .part payloads (see
// tools/gaia_to_starfield.py). Everything lands in ONE static VBO of int16
// triples; the chunk table records where each chunk lives so it can be culled
// and level-of-detailed independently.
void RenderedObject::LoadStarfield(const std::string& indexPath)
{
  std::ifstream idx(indexPath, std::ios::binary);
  if (!idx) { std::cerr << "[starfield] cannot open " << indexPath << "\n"; return; }
  std::vector<char> hdr((std::istreambuf_iterator<char>(idx)), std::istreambuf_iterator<char>());
  if (hdr.size() < 24 || std::memcmp(hdr.data(), "SFLD", 4) != 0) {
    std::cerr << "[starfield] bad magic in " << indexPath << "\n"; return;
  }
  uint32_t ver, nChunks, nParts; uint64_t nStars;
  std::memcpy(&ver,     hdr.data()+4,  4);
  std::memcpy(&nChunks, hdr.data()+8,  4);
  std::memcpy(&nStars,  hdr.data()+12, 8);
  std::memcpy(&nParts,  hdr.data()+20, 4);
  if (ver != 3) { std::cerr << "[starfield] unsupported version " << ver << "\n"; return; }
  if (hdr.size() < 24 + (size_t)nChunks * 40) { std::cerr << "[starfield] index truncated\n"; return; }

  std::string base = indexPath.substr(0, indexPath.rfind(".starfield"));
  std::vector<size_t> partBase(nParts, 0);
  std::vector<char>   blob;
  blob.reserve((size_t)nStars * 6);
  for (uint32_t p = 0; p < nParts; ++p) {
    char nb[32]; std::snprintf(nb, sizeof(nb), ".%03u.part", p);
    std::ifstream pf(base + nb, std::ios::binary);
    if (!pf) { std::cerr << "[starfield] missing part " << base << nb << "\n"; return; }
    partBase[p] = blob.size();
    blob.insert(blob.end(), std::istreambuf_iterator<char>(pf), std::istreambuf_iterator<char>());
  }

  starChunks.clear(); starChunks.reserve(nChunks);
  for (uint32_t i = 0; i < nChunks; ++i) {
    const char* r = hdr.data() + 24 + (size_t)i * 40;
    uint32_t part, off, cnt; double cx, cy, cz; float ext;
    std::memcpy(&part,&r[0],4); std::memcpy(&off,&r[4],4); std::memcpy(&cnt,&r[8],4);
    std::memcpy(&cx,&r[12],8);  std::memcpy(&cy,&r[20],8); std::memcpy(&cz,&r[28],8);
    std::memcpy(&ext,&r[36],4);
    if (part >= nParts) continue;
    StarChunk sc;
    sc.center = dvec3{cx, cy, cz};
    sc.extent = ext;
    sc.first  = (int)((partBase[part] + off) / 6);
    sc.count  = (int)cnt;
    starChunks.push_back(sc);
  }

  isStarfield   = true;
  meshType      = MeshType::cloud;
  bufferSize    = (int)nStars;
  hasBeenRendered = true;         // VAO/VBO/attribs are built below, not by setupRender
  cloudGpuDirty = false;          // uploaded right here, once
  ++positionsVersion;

  if (!vao) { glGenVertexArrays(1, &vao); }
  glBindVertexArray(vao);
  if (!vbo) glGenBuffers(1, &vbo);
  glBindBuffer(GL_ARRAY_BUFFER, vbo);
  glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)blob.size(), blob.data(), GL_STATIC_DRAW);
  glVertexAttribPointer(0, 3, GL_SHORT, GL_TRUE, 3 * sizeof(short), (void*)0);
  glEnableVertexAttribArray(0);
  glBindVertexArray(0);

  std::cout << "[starfield] " << nStars << " stars in " << starChunks.size()
            << " chunks, " << (blob.size() / (1024*1024)) << " MB VRAM\n";
}


// ── Far-field flux: how much light one drawn sample is still entitled to ─────
// Brightness here is proportional to points drawn, and the falloff with
// distance comes from an object covering fewer pixels — not from any 1/d² term.
// That works only while the sprites and the sample count can keep shrinking.
// Both hit floors (a sprite is at least a pixel, a visible chunk draws at least
// eight points), and past that an object's light stops falling off at all: a
// galaxy 0.001 px across was drawing eight full-brightness stars, which is why
// the far field outshone nearby stars and every galaxy looked the same
// brightness no matter how far away it was.
//
// wantSamples is what the object's true angular size is worth (the same stars-
// per-pixel rule the budget uses). Dividing by what was actually drawn is
// EXACT, so how many points the LOD ladder happens to be holding cannot change
// how bright an object is — that is what stops the rungs from popping.
//
// The object's own light is compressed below the floor rather than followed
// exactly: one fixed exposure has to span 1 AU to 1e15 AU, and the honest
// answer (falloff 1) makes anything past a few Gly mathematically correct and
// completely invisible. Lower keeps a distant galaxy visible while still
// ranking it by distance — it is a look control (Stars → Star Haze →
// "Distance"), so it lives in SceneSettings. FAR_FALLOFF overrides it for
// headless A/Bs.
static float FarFieldDim(double wantSamples, int drawnSamples, float falloff)
{
  if (drawnSamples <= 0) return 1.0f;
  const double kFloorSamples = 8.0;      // the draw never goes below this
  static const double envGamma = []{
    const char* e = std::getenv("FAR_FALLOFF");
    return e ? std::clamp(std::atof(e), 0.05, 1.0) : 0.0;   // 0 = not set
  }();
  const double gamma = (envGamma > 0.0) ? envGamma
                                        : std::clamp((double)falloff, 0.05, 1.0);
  double eff = wantSamples;
  if (eff < kFloorSamples)
    eff = std::pow(kFloorSamples, 1.0 - gamma) * std::pow(std::max(eff, 1e-12), gamma);
  return (float)std::clamp(eff / (double)drawnSamples, 0.0, 1.0);
}

// A galaxy among others (farRefDist > 0) that is too small to resolve. The flux
// rule above keeps every such galaxy at nearly the same brightness, so the one
// next door looks like the one at the edge of the universe. This lifts the near
// ones: at or inside the typical gap between galaxies it draws at full strength
// and its glow is given up to three pixels, falling off as gap / distance, and
// never below what FarFieldDim already gave it, so the far field is unchanged.
//
// gGalaxyVoid is how far out in the open the camera is: 0 among a galaxy's own
// stars, 1 well clear of every galaxy. Exposure is already at its ceiling in a
// frame of stars, so it cannot open up further when the stars around the camera
// are gone; out there the galaxies are what there is to see, so all of them
// come up and grow, the way stars do for a camera inside a galaxy.
double gGalaxyVoid = 0.0;
float  gFarGalaxyStops = 0.0f;
float  gRealStarStops  = 0.0f;
float  gNearGalaxyStops = 0.0f;

// Nearby Galaxies. A galaxy's light is its points, and a galaxy some tens of
// pixels across holds the most points to the pixel it ever will: smaller and
// its count is cut to its size, larger and the same count is spread thinner.
// So the galaxies next door outshone the one the camera is beside. This is
// the dial on that: nothing under 4 px (the far field is untouched), all of
// it from 16 px of bounding radius, and gone again only as the galaxy comes
// to fill the view (bounding radius a quarter to the whole of the view's
// height; the part you see is a few times smaller than that), so a galaxy
// flown into arrives as it always did.
float gNearGalaxyViewH = 1080.0f;
static float MidGalaxyDim(float screenPx) {
  if (gNearGalaxyStops == 0.0f || !(screenPx > 4.0f)) return 1.0f;
  const float k = std::pow(2.0f, gNearGalaxyStops);
  auto smooth = [](float t) { t = std::clamp(t, 0.0f, 1.0f); return t * t * (3.0f - 2.0f * t); };
  const float in  = smooth((std::log(screenPx) - std::log(4.0f)) / (std::log(16.0f) - std::log(4.0f)));
  const float h   = std::max(gNearGalaxyViewH, 1.0f);
  const float out = smooth((std::log(screenPx) - std::log(0.25f * h)) / (std::log(1.0f * h) - std::log(0.25f * h)));
  return 1.0f + (k - 1.0f) * in * (1.0f - out);
}
// Hold Look With Distance. A cloud's light sprites are a set size on screen
// with a set light, so its whole light stays the same while it takes up fewer
// pixels as it recedes: nine times the light to the pixel at three times the
// distance, and from a few diameters off a galaxy was a flat white sheet. From
// its own edge outward, its light goes as the area it covers, so it is the
// picture seen on leaving it, smaller. Returns the share of their size its
// sprites are worth (light = that squared); holdT is how fully it holds.
// - Starts AT the cloud's edge (edgeR: a galaxy's radius, else the furthest
//   particle) and is 1 there, so nothing steps. The first version started
//   from a share of the view reached well inside the cloud and was switched
//   on at the edge: the glow dropped by half in one frame on the way out,
//   and what it then held was a thinner look than the one just inside.
// - A zoomed view is a telescope (as for star points, PrepCloudLook): what
//   it magnifies counts as that much nearer. Wider than the ordinary view
//   changes nothing.
// - Lets go between a bounding radius of pxFar and 4 px: a galaxy that small
//   is a dot of the deep field, whose brightness is the far field's own
//   (Distant Galaxies, Distance) and stays as it was.
// One rule for real particles (renderCloud, where the sprites shrink) and
// for a galaxy's stand-in (its light is scaled), so the two meet.
// HOLD_REACH=<k> starts it at k edges; LIGHT_HOLD=0 / the dial at 0 = off.
float  gLightHold = 1.0f;
static float LightHold(float edgeR, float boundPx, float tanV, float dist, float nLight, bool galaxy, float& holdT)
{
  holdT = 0.0f;
  static const float reachK = []{ const char* e = std::getenv("HOLD_REACH"); return e ? std::max((float)std::atof(e), 1e-3f) : 1.0f; }();
  if (!(gLightHold > 0.0f) || !(edgeR > 0.0f) || !(dist > 0.0f) || !(tanV > 1e-9f)) return 1.0f;
  const float near = edgeR * reachK / (dist * std::min(tanV / 0.34922f, 1.0f));
  if (near >= 1.0f) return 1.0f;
  const float pxFar = galaxy ? 32.0f : std::max(std::sqrt(std::max(nLight, 1.0f) / 16.0f), 12.0f);
  float t = std::clamp((std::log(std::max(boundPx, 1e-6f)) - std::log(4.0f)) / (std::log(pxFar) - std::log(4.0f)), 0.0f, 1.0f);
  holdT = t * t * (3.0f - 2.0f * t) * std::min(gLightHold, 1.0f);
  return std::pow(near, holdT);
}

// A real galaxy's dot. The lift Distant Galaxies gives is for a deep field
// billions of light-years off; on real ones a few tens of millions away it made
// hundreds of dots blaze with spikes and pulled the exposure down on the Milky
// Way. So most of it is taken back here, by the same ramp it is given by, and
// under a disc of 2.5 px (where a galaxy's card takes over) the light goes
// down with the size: a small one is a faint speck, and zooming in brings it up.
static float RealDotLight(float px) {
  const float keep = 0.10f;
  const float t = std::clamp((std::log(std::max(px, 1e-6f)) - std::log(4.0f)) / (std::log(36.0f) - std::log(4.0f)), 0.0f, 1.0f);
  return std::pow(keep, 1.0f - t * t * (3.0f - 2.0f * t)) * std::pow(std::min(std::max(px, 1e-4f) / 2.5f, 1.0f), 0.8f);
}

static float NearGalaxyLift(float dim, double want, int drawn, double dist, double ref,
                            float& screenPx, float holdT = 0.0f)
{
  if (!(ref > 0.0) || !(dist > 0.0) || drawn <= 0) return dim;
  // Distant Galaxies: full for a galaxy a few pixels across, gone by the size
  // it nears the real pipeline at, so there is no step at that handover.
  // (Nearby Galaxies was the dial against the pile-up the hold removes: where
  // the look holds, it does nothing.)
  float farGain = std::pow(MidGalaxyDim(screenPx), 1.0f - holdT);
  if (gFarGalaxyStops != 0.0f) {
    const float t = std::clamp((std::log(std::max(screenPx, 1e-6f)) - std::log(4.0f)) / (std::log(36.0f) - std::log(4.0f)), 0.0f, 1.0f);
    farGain *= std::pow(2.0f, gFarGalaxyStops * (1.0f - t * t * (3.0f - 2.0f * t)));
  }
  const double near = std::clamp(ref / dist, 0.0, 1.0);
  static const double kVoid = []{ const char* e = std::getenv("GALAXY_VOID_GAIN"); return e ? std::atof(e) : 3.0; }();
  const double v = std::clamp(gGalaxyVoid, 0.0, 1.0);
  screenPx = std::max(screenPx, (float)std::min(3.0 + 3.0 * v, (1.0 + 2.0 * near) * (1.0 + v)));
  if (want >= 8.0) return dim * farGain;
  static const double kLift = []{ const char* e = std::getenv("NEAR_GALAXY_GAIN"); return e ? std::atof(e) : 3.0; }();
  return std::max(dim, (float)(std::min(1.0, 8.0 / (double)drawn) * near * kLift)) * (float)(1.0 + kVoid * v) * farGain;
}

// One chunk against the view: is any of it on screen, and if so how much it is
// worth. Shared by the chunk draw and by probeFarGalaxy so the two can never
// disagree about what is visible. The view-space position is filled in even
// when the chunk is rejected, so a caller can ask HOW far off screen it is.
struct ChunkVis {
  float weight; int cap; float want; float screenPx;
  double cx, cy, cz;                 // camera-relative centre
  float vx, vy, depth, d, r;         // view-space centre, clamped depth, bounding radius
};
static bool chunkVisibility(const RenderedObject::StarChunk& sc, double ox, double oy, double oz,
                            bool hasRot, const double rotD[9], const float viewRot[9],
                            float tanH, float tanV, int fbWidth, int fbHeight, ChunkVis& o)
{
  double lx = sc.center.x, ly = sc.center.y, lz = sc.center.z;
  if (hasRot) {
    double rx = rotD[0]*lx + rotD[1]*ly + rotD[2]*lz;
    double ry = rotD[3]*lx + rotD[4]*ly + rotD[5]*lz;
    double rz = rotD[6]*lx + rotD[7]*ly + rotD[8]*lz;
    lx = rx; ly = ry; lz = rz;
  }
  const double wx = ox + lx, wy = oy + ly, wz = oz + lz;
  // chunk centre in camera space (viewRot is row-major; camera looks down -Z)
  // Camera-relative in DOUBLE, then narrowed: the difference is small even
  // when both terms are ~1e15, which is the whole point of the hierarchy.
  float px = (float)wx, py = (float)wy, pz = (float)wz;
  float vx = viewRot[0]*px + viewRot[1]*py + viewRot[2]*pz;
  float vy = viewRot[3]*px + viewRot[4]*py + viewRot[5]*pz;
  float vz = viewRot[6]*px + viewRot[7]*py + viewRot[8]*pz;
  float r  = sc.extent * 1.7320508f;            // cube half-diagonal
  float depth = -vz;
  float d = (depth > 1e-6f) ? depth : 1e-6f;
  o.cx = wx; o.cy = wy; o.cz = wz;
  o.vx = vx; o.vy = vy; o.depth = depth; o.d = d; o.r = r;
  if (depth < -r) return false;                  // fully behind the camera
  if (std::fabs(vx) > tanH * d + r) return false;    // outside left/right
  if (std::fabs(vy) > tanV * d + r) return false;    // outside top/bottom
  // Weight by how much of the chunk actually lands ON SCREEN, not merely how
  // big it is. Project its bounding box to NDC and clip to the viewport: a
  // chunk enclosing the camera covers the whole screen but spreads its stars
  // over the entire sky, so only ~10% of anything drawn from it can ever be
  // visible — weighting by size alone poured the budget into exactly those.
  float ndcx = vx / (tanH * d), ndcy = vy / (tanV * d);
  float rx   = r  / (tanH * d), ry   = r  / (tanV * d);
  float oxw = std::min(ndcx + rx, 1.0f) - std::max(ndcx - rx, -1.0f);
  float oyw = std::min(ndcy + ry, 1.0f) - std::max(ndcy - ry, -1.0f);
  if (oxw < 0.0f) oxw = 0.0f;
  if (oyw < 0.0f) oyw = 0.0f;
  float onScreen = oxw * oyw;                                   // NDC area, max 4
  float frac = (rx > 1e-9f && ry > 1e-9f) ? onScreen / (4.0f * rx * ry) : 1.0f;
  if (frac > 1.0f) frac = 1.0f;
  float w = onScreen * frac;   // area it covers, discounted by wasted draws
  if (w <= 0.0f) return false;
  // How many pixels does this chunk actually occupy? Drawing thousands of
  // stars into a chunk that covers four pixels is pure waste AND sums to a
  // blown-out white dot. Cap what it can be given by its own screen area.
  float pixels = onScreen * 0.25f * (float)fbWidth * (float)fbHeight;
  // What this chunk's angular size is actually worth, at the same stars-per-
  // pixel the cap uses. The cap adds a floor on top so a chunk is never
  // blank; the floor is what the flux correction below then pays back.
  float want = pixels * 4.0f;
  int   capByArea = (int)want + 8;
  // Projected radius in pixels — the haze lobe is capped by it so a galaxy a
  // few pixels wide is not drawn as a stack of much larger glowing sprites.
  float screenPx = ry * 0.5f * (float)fbHeight;
  o.weight = w; o.cap = capByArea; o.want = want; o.screenPx = screenPx;
  return true;
}

// ── Starfield draw: frustum-cull chunks, then spend a fixed point budget ─────
// Two jobs at once. Culling removes chunks that are off-screen or behind the
// camera. The budget then shares the remaining points out by how much SCREEN
// AREA each chunk covers, so the total drawn stays near starBudget no matter
// how many of the 8M stars are technically in view. Because each chunk's stars
// were shuffled at build time, drawing the first N of a chunk is an unbiased
// sample of it rather than a corner.
void RenderedObject::drawStarfieldChunks(const float viewRot[9], float fovDeg,
                                         int fbWidth, int fbHeight,
                                         const double cameraTranslate[3])
{
  if (starChunks.empty()) return;
  const double ox = (coordinates.x - gCamAnchor[0]) + cameraTranslate[0];
  const double oy = (coordinates.y - gCamAnchor[1]) + cameraTranslate[1];
  const double oz = (coordinates.z - gCamAnchor[2]) + cameraTranslate[2];

  const float aspect  = (fbHeight > 0) ? (float)fbWidth / (float)fbHeight : 1.7778f;
  const float tanV    = std::tan(fovDeg * 3.14159265358979f / 180.0f * 0.5f);
  const float tanH    = tanV * aspect;

  // The cloud's rotation, applied to chunk centres about the cloud origin (in
  // double — a float rotation quantises to ~1e8 AU at universe scale). The
  // stars inside each chunk are rotated by the SAME matrix on the GPU
  // (uCloudRot in cloudVert.glsl), so the whole cloud turns as one body.
  double rotD[9];
  const bool hasRot = (rotationDeg.x != 0.0f || rotationDeg.y != 0.0f || rotationDeg.z != 0.0f);
  if (hasRot) EulerDegToMat3d(rotationDeg, rotD);

  struct Vis { int idx; float weight; int cap; float want; float screenPx; int drew; double cx, cy, cz; };
  static std::vector<Vis> vis;      // reused: this runs every frame
  vis.clear();
  double wsum = 0.0;

  for (int i = 0; i < (int)starChunks.size(); ++i) {
    ChunkVis cv;
    if (!chunkVisibility(starChunks[i], ox, oy, oz, hasRot, rotD, viewRot, tanH, tanV,
                         fbWidth, fbHeight, cv)) continue;
    vis.push_back({i, cv.weight, cv.cap, cv.want, cv.screenPx, 0, cv.cx, cv.cy, cv.cz});
    wsum += cv.weight;
  }

  lastVisibleChunks = (int)vis.size();
  if (vis.empty()) {
    lastDrawnStars = 0;
    if (std::getenv("STARDEBUG")) std::cerr << "[starfield] 0 chunks visible\n";
    return;
  }

  GLint lc = ulocCached(program, "uChunkCenter");
  GLint le = ulocCached(program, "uChunkExtent");
  GLint lp = ulocCached(program, "uChunkScreenPx");
  GLint ld = ulocCached(program, "uPointDim");

  const int budget = (starBudget > 0) ? starBudget : 80000;

  // Water-fill the budget: hand out points in proportion to screen area, clamp
  // each chunk to the stars it actually has, then redistribute what the clamped
  // ones could not use. Without the redistribution a few small chunks cap out
  // and most of the budget is simply never spent.
  static std::vector<int> alloc;
  alloc.assign(vis.size(), 0);
  double remaining = (double)budget, wleft = wsum;
  for (int pass = 0; pass < 4 && remaining > 1.0 && wleft > 0.0; ++pass) {
    double spent = 0.0, saturated = 0.0;
    for (size_t k = 0; k < vis.size(); ++k) {
      const StarChunk& sc = starChunks[vis[k].idx];
      int lim = std::min(sc.count, vis[k].cap);
      if (alloc[k] >= lim) continue;
      int want = alloc[k] + (int)(remaining * (vis[k].weight / wleft));
      if (want > lim) { spent += lim - alloc[k]; saturated += vis[k].weight; alloc[k] = lim; }
      else            { spent += want - alloc[k]; alloc[k] = want; }
    }
    remaining -= spent; wleft -= saturated;
    if (spent <= 0.0) break;
  }

  if (std::getenv("STARDEBUG2")) {
    static bool once=false;
    if (!once) { once=true;
      std::vector<size_t> ord(vis.size()); for (size_t k=0;k<ord.size();++k) ord[k]=k;
      std::sort(ord.begin(), ord.end(), [&](size_t a,size_t b){return alloc[a]>alloc[b];});
      for (size_t t=0; t<ord.size() && t<6; ++t) {
        size_t k=ord[t]; const StarChunk& sc=starChunks[vis[k].idx];
        float px=(float)vis[k].cx, py=(float)vis[k].cy, pz=(float)vis[k].cz;
        float d=std::sqrt(px*px+py*py+pz*pz);
        std::cerr << "   alloc " << alloc[k] << "/" << sc.count
                  << "  extent " << sc.extent << "  dist " << d
                  << "  angRatio " << (sc.extent*1.732f/std::max(d,1.0f)) << "\n";
      }
    }
  }

  int drawn = 0;
  for (size_t k = 0; k < vis.size(); ++k) {
    const StarChunk& sc = starChunks[vis[k].idx];
    int n = alloc[k];
    if (n < 32) n = 32;                            // never blank a visible chunk
    if (n > vis[k].cap) n = vis[k].cap;            // never exceed its screen area
    if (n > sc.count) n = sc.count;
    if (n <= 0) continue;
    // uChunkCenter is already CAMERA-RELATIVE for starfields (and rotated
    // about the cloud origin), so the shader adds nothing large to it.
    if (lc >= 0) glUniform3f(lc, (float)vis[k].cx,
                                 (float)vis[k].cy,
                                 (float)vis[k].cz);
    // Per-chunk double view-space centre (overrides the cloud-wide one set in
    // transformPerspectiveMesh) so a deeply-zoomed chunk galaxy doesn't jitter.
    uploadViewCentre(program, vis[k].cx, vis[k].cy, vis[k].cz, fovDeg);
    // The vertex shader offsets from uChunkCenter here, so the lens's delta0
    // must be measured from the CHUNK, not from the galaxy's centre.
    uploadLensForwardUniforms(program, vis[k].cx, vis[k].cy, vis[k].cz);
    if (le >= 0) glUniform1f(le, sc.extent);
    float spx = vis[k].screenPx;
    const float distK = (float)std::sqrt(vis[k].cx * vis[k].cx + vis[k].cy * vis[k].cy + vis[k].cz * vis[k].cz);
    float holdT = 0.0f;
    const float holdF = (isGalaxy && galaxyDesc.radius > 0.0f)
                      ? LightHold(galaxyDesc.radius, spx, std::tan(fovDeg * 3.14159265358979f / 180.0f * 0.5f), distK, 0.0f, true, holdT) : 1.0f;
    const float dimK = NearGalaxyLift(FarFieldDim(vis[k].want, n, cineFarFalloff), vis[k].want, n,
                                      distK, farRefDist, spx, holdT) * holdF * holdF * ownLight * (realGalaxy ? RealDotLight(vis[k].screenPx) : 1.0f);
    if (lp >= 0) glUniform1f(lp, spx);
    if (ld >= 0) glUniform1f(ld, dimK);
    glDrawArrays(GL_POINTS, sc.first, n);
    vis[k].drew = n;
    drawn += n;
  }
  // STARDEBUG4: the far-field ledger — what a chunk's angular size is worth,
  // what was drawn, and the flux correction that closes the gap.
  if (std::getenv("STARDEBUG4")) {
    std::vector<size_t> ord(vis.size()); for (size_t k=0;k<ord.size();++k) ord[k]=k;
    std::sort(ord.begin(), ord.end(), [&](size_t a,size_t b){return vis[a].screenPx>vis[b].screenPx;});
    for (size_t t=0; t<ord.size() && t<3; ++t) {
      size_t k=ord[t];
      std::cerr << "[far] screenPx " << vis[k].screenPx << "  want " << vis[k].want
                << "  built " << starChunks[vis[k].idx].count << "  drawn " << vis[k].drew
                << "  dim " << FarFieldDim(vis[k].want, vis[k].drew, cineFarFalloff) << "\n";
    }
  }
  lastDrawnStars = drawn;
  if (starBudgetOverride > 0 && std::getenv("STARDEBUG3"))
    std::cerr << "[detail] drawn " << drawn << " / " << bufferSize
              << "  budget " << starBudget << "  extent " << starChunks[0].extent << "\n";
  if (std::getenv("STARDEBUG")) {
    static int f = 0;
    if ((f++ % 120) == 0)
      std::cerr << "[starfield] visible " << lastVisibleChunks << "/" << starChunks.size()
                << " chunks, drawn " << drawn << " / " << bufferSize << " stars\n";
  }
  if (le >= 0) glUniform1f(le, 0.0f);              // back to plain float positions
  if (lp >= 0) glUniform1f(lp, 0.0f);              // cap off for non-chunk draws
  if (ld >= 0) glUniform1f(ld, 1.0f);              // full light for non-chunk draws
}


// ── Procedural universe → chunked starfield (see docs/universe.md) ──────────
// A galaxy is generated straight into ONE chunk. Galaxies are compact and
// spatially coherent, so this makes each galaxy the unit the renderer culls
// and budgets — the chunked path needs no changes at all.
void RenderedObject::BuildProceduralUniverse(const UniverseParams& p)
{
  std::vector<GalaxyDesc> galaxies;
  GenerateUniverseGalaxies(p, galaxies);
  if (galaxies.empty()) return;

  starChunks.clear();
  starChunks.reserve(galaxies.size());
  std::vector<short> blob;
  blob.reserve((size_t)galaxies.size() * p.starsPerGalaxy * 3);

  std::vector<vec3> stars;
  size_t total = 0;
  for (const GalaxyDesc& g : galaxies) {
    GenerateGalaxyStars(g, p.starsPerGalaxy, stars);
    if (stars.empty()) continue;

    // Tight bounds so the culling sphere hugs the galaxy and the int16
    // quantisation step stays small (a loose box wastes both).
    vec3 lo{1e30f,1e30f,1e30f}, hi{-1e30f,-1e30f,-1e30f};
    for (const vec3& s : stars) {
      lo.x=std::min(lo.x,s.x); hi.x=std::max(hi.x,s.x);
      lo.y=std::min(lo.y,s.y); hi.y=std::max(hi.y,s.y);
      lo.z=std::min(lo.z,s.z); hi.z=std::max(hi.z,s.z);
    }
    vec3  c{(lo.x+hi.x)*0.5f, (lo.y+hi.y)*0.5f, (lo.z+hi.z)*0.5f};
    float ext = std::max(std::max(hi.x-lo.x, hi.y-lo.y), hi.z-lo.z) * 0.5f;
    if (ext <= 0.0f) ext = 1.0f;

    StarChunk sc;
    sc.center = dvec3{ g.position.x + (double)c.x,
                       g.position.y + (double)c.y,
                       g.position.z + (double)c.z };
    sc.extent = ext;
    sc.first  = (int)(blob.size() / 3);
    sc.count  = (int)stars.size();
    starChunks.push_back(sc);

    for (const vec3& s : stars) {
      blob.push_back((short)std::clamp(std::lround((s.x - c.x) / ext * 32767.0f), -32767L, 32767L));
      blob.push_back((short)std::clamp(std::lround((s.y - c.y) / ext * 32767.0f), -32767L, 32767L));
      blob.push_back((short)std::clamp(std::lround((s.z - c.z) / ext * 32767.0f), -32767L, 32767L));
    }
    total += stars.size();
  }
  if (starChunks.empty()) return;

  isStarfield     = true;
  meshType        = MeshType::cloud;
  bufferSize      = (int)total;
  hasBeenRendered = true;
  cloudGpuDirty   = false;

  if (!vao) glGenVertexArrays(1, &vao);
  glBindVertexArray(vao);
  if (!vbo) glGenBuffers(1, &vbo);
  glBindBuffer(GL_ARRAY_BUFFER, vbo);
  glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(blob.size()*sizeof(short)), blob.data(), GL_STATIC_DRAW);
  glVertexAttribPointer(0, 3, GL_SHORT, GL_TRUE, 3*sizeof(short), (void*)0);
  glEnableVertexAttribArray(0);
  glBindVertexArray(0);

  std::cout << "[universe] " << galaxies.size() << " galaxies, " << total
            << " stars, " << (blob.size()*sizeof(short)/(1024*1024)) << " MB VRAM\n";
}


void RenderedObject::BuildGalaxyStarfield(const GalaxyDesc& d, int starCount)
{
  PerfCpu perfScope("job: build stand-in");
  std::vector<vec3> stars;
  GenerateGalaxyStars(d, starCount, stars);
  if (stars.empty()) return;

  vec3 lo{1e30f,1e30f,1e30f}, hi{-1e30f,-1e30f,-1e30f};
  for (const vec3& s : stars) {
    lo.x=std::min(lo.x,s.x); hi.x=std::max(hi.x,s.x);
    lo.y=std::min(lo.y,s.y); hi.y=std::max(hi.y,s.y);
    lo.z=std::min(lo.z,s.z); hi.z=std::max(hi.z,s.z);
  }
  vec3  c{(lo.x+hi.x)*0.5f, (lo.y+hi.y)*0.5f, (lo.z+hi.z)*0.5f};
  float ext = std::max(std::max(hi.x-lo.x, hi.y-lo.y), hi.z-lo.z) * 0.5f;
  if (ext <= 0.0f) ext = 1.0f;

  std::vector<short> blob;
  blob.reserve(stars.size()*3);
  for (const vec3& s : stars) {
    blob.push_back((short)std::clamp(std::lround((s.x - c.x) / ext * 32767.0f), -32767L, 32767L));
    blob.push_back((short)std::clamp(std::lround((s.y - c.y) / ext * 32767.0f), -32767L, 32767L));
    blob.push_back((short)std::clamp(std::lround((s.z - c.z) / ext * 32767.0f), -32767L, 32767L));
  }
  farPrefix.assign(blob.begin(), blob.begin() + (std::ptrdiff_t)std::min(blob.size(), (size_t)kFarBatchStars * 3));

  starChunks.clear();
  StarChunk sc;
  sc.center = dvec3{ (double)c.x, (double)c.y, (double)c.z };   // galaxy-local: small
  sc.extent = ext;
  sc.first  = 0;
  sc.count  = (int)stars.size();
  starChunks.push_back(sc);

  // Small CPU sample (a generator PREFIX, so it is a valid sub-galaxy) for
  // everything that needs positions on the CPU: the RT view, the dust-light
  // bake and the rim factors. The render VBO stays int16 — this is never
  // uploaded (renderCloud's re-upload path is gated on !isStarfield).
  const size_t sampleN = std::min(stars.size(), (size_t)2000);
  UVObjectMeshBuffer.clear();
  UVObjectMeshBuffer.reserve(sampleN * 3);
  for (size_t i = 0; i < sampleN; ++i) {
    UVObjectMeshBuffer.push_back(stars[i].x);
    UVObjectMeshBuffer.push_back(stars[i].y);
    UVObjectMeshBuffer.push_back(stars[i].z);
  }

  isStarfield     = true;
  meshType        = MeshType::cloud;
  bufferSize      = (int)stars.size();
  hasBeenRendered = true;
  cloudGpuDirty   = false;
  // Remember what built this so the galaxy can be regenerated at another
  // density later without the caller having to hold onto anything.
  galaxyDesc      = d;
  isGalaxy        = true;
  galaxyStarCount = (int)stars.size();
  if (galaxyFullStars == 0) galaxyFullStars = galaxyStarCount;
  // Generation IS the level of detail for a galaxy: the count was already chosen
  // from how much screen it covers, so the global star budget must not second-
  // guess it and drop stars we deliberately built.
  starBudgetOverride = galaxyStarCount;

  if (!vao) glGenVertexArrays(1, &vao);
  glBindVertexArray(vao);
  if (!vbo) glGenBuffers(1, &vbo);
  glBindBuffer(GL_ARRAY_BUFFER, vbo);
  glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(blob.size()*sizeof(short)), blob.data(), GL_STATIC_DRAW);
  glVertexAttribPointer(0, 3, GL_SHORT, GL_TRUE, 3*sizeof(short), (void*)0);
  glEnableVertexAttribArray(0);
  glBindVertexArray(0);
}

void RenderedObject::releaseNebulaGlObjects()
{
  if (nebVolumeTex) { glDeleteTextures(1, &nebVolumeTex); nebVolumeTex = 0; }
  if (nebSourceTex) { glDeleteTextures(1, &nebSourceTex); nebSourceTex = 0; }
  nebVolumeN = 0; nebBakeDirty = true;
}

void RenderedObject::releaseCloudGlObjects()
{
  if (vao)           { glDeleteVertexArrays(1, &vao); vao = 0; }
  if (vbo)           { glDeleteBuffers(1, &vbo); vbo = 0; }
  if (rimVbo)        { glDeleteBuffers(1, &rimVbo); rimVbo = 0; rimVboCount = 0; }
  if (hashVbo)       { glDeleteBuffers(1, &hashVbo); hashVbo = 0; }
  for (unsigned int& v : anchorVbo) if (v) { glDeleteBuffers(1, &v); v = 0; }
  if (spaceVbo)      { glDeleteBuffers(1, &spaceVbo); spaceVbo = 0; }
  if (ssboParticles) { glDeleteBuffers(1, &ssboParticles); ssboParticles = 0; }
  if (ssboObjects)   { glDeleteBuffers(1, &ssboObjects); ssboObjects = 0; }
  hasBeenRendered = false;
  hashDirty = true;
}

void RenderedObject::BuildStarfieldFromParticles()
{
  const size_t n = cloudParticles.size();
  if (n == 0) return;

  vec3 lo{1e30f,1e30f,1e30f}, hi{-1e30f,-1e30f,-1e30f};
  for (const auto& p : cloudParticles) {
    lo.x=std::min(lo.x,p.position.x); hi.x=std::max(hi.x,p.position.x);
    lo.y=std::min(lo.y,p.position.y); hi.y=std::max(hi.y,p.position.y);
    lo.z=std::min(lo.z,p.position.z); hi.z=std::max(hi.z,p.position.z);
  }
  vec3  c{(lo.x+hi.x)*0.5f, (lo.y+hi.y)*0.5f, (lo.z+hi.z)*0.5f};
  float ext = std::max(std::max(hi.x-lo.x, hi.y-lo.y), hi.z-lo.z) * 0.5f;
  if (ext <= 0.0f) ext = 1.0f;

  std::vector<short> blob;
  blob.reserve(n*3);
  for (const auto& p : cloudParticles) {
    blob.push_back((short)std::clamp(std::lround((p.position.x - c.x) / ext * 32767.0f), -32767L, 32767L));
    blob.push_back((short)std::clamp(std::lround((p.position.y - c.y) / ext * 32767.0f), -32767L, 32767L));
    blob.push_back((short)std::clamp(std::lround((p.position.z - c.z) / ext * 32767.0f), -32767L, 32767L));
  }
  farPrefix.assign(blob.begin(), blob.begin() + (std::ptrdiff_t)std::min(blob.size(), (size_t)kFarBatchStars * 3));

  starChunks.clear();
  StarChunk sc;
  sc.center = dvec3{ (double)c.x, (double)c.y, (double)c.z };
  sc.extent = ext;
  sc.first  = 0;
  // No shuffle: particle order is generator order, which is a proper prefix
  // (the LOD ladder property), and simulation never reorders it.
  sc.count  = (int)n;
  starChunks.push_back(sc);

  releaseCloudGlObjects();
  isStarfield     = true;
  meshType        = MeshType::cloud;
  bufferSize      = (int)n;
  hasBeenRendered = true;    // the VBO is filled below; setupRender must not re-gen
  cloudGpuDirty   = false;
  galaxyStarCount = (int)n;
  if (galaxyFullStars == 0) galaxyFullStars = (int)n;
  starBudgetOverride = (int)n;

  glGenVertexArrays(1, &vao);
  glBindVertexArray(vao);
  glGenBuffers(1, &vbo);
  glBindBuffer(GL_ARRAY_BUFFER, vbo);
  glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(blob.size()*sizeof(short)), blob.data(), GL_STATIC_DRAW);
  glVertexAttribPointer(0, 3, GL_SHORT, GL_TRUE, 3*sizeof(short), (void*)0);
  glEnableVertexAttribArray(0);
  glBindVertexArray(0);
}

void RenderedObject::setupRender()
{
  // IDEMPOTENT: reuse existing GL objects. This used to glGen unconditionally,
  // so any path that re-runs it (setupShaders resets hasBeenRendered to
  // re-cache uniforms; formation respawns) leaked the old VAO/VBO — and for a
  // universe galaxy it silently REPLACED the VBO BuildGalaxyStarfield had just
  // filled with an empty one, collapsing every star to the chunk centre until
  // the first LOD rebuild re-uploaded data (a galaxy already at full count
  // never rebuilds, so it stayed a saturated point forever).
  if (!vao) glGenVertexArrays(1, &vao);
  glBindVertexArray(vao);

  if (!vbo) glGenBuffers(1, &vbo);
  glBindBuffer(GL_ARRAY_BUFFER, vbo);

  if (isStarfield) {
    // 3 x int16, normalised to [-1,1] within the chunk; the shader scales by the
    // chunk's extent. Half the bandwidth and VRAM of floats.
    glVertexAttribPointer(0, 3, GL_SHORT, GL_TRUE, 3 * sizeof(short), (void*)0);
    glEnableVertexAttribArray(0);
  }
  else if (meshType == MeshType::sphere) {
    // pos(3) + normal(3) + uv(2) = 8 floats per vertex
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 8 * sizeof(float), (void*)0);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 8 * sizeof(float), (void*)(3 * sizeof(float)));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, 8 * sizeof(float), (void*)(6 * sizeof(float)));
    glEnableVertexAttribArray(2);
  } else {
    // All other mesh types: position-only, 3 floats per vertex
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 3 * sizeof(float), (void*)0);
    glEnableVertexAttribArray(0);
    if (meshType == MeshType::cloud) {
      // Attribute 1 = per-frame camera-relative position (computed in double on
      // the CPU) so the galaxy doesn't shimmer under camera motion at 1e9 AU.
      // Attribute 2 = world-lit rim factor (3D-correct dust edge lighting).
      if (!rimVbo) glGenBuffers(1, &rimVbo);
      glBindBuffer(GL_ARRAY_BUFFER, rimVbo);
      glVertexAttribPointer(2, 1, GL_FLOAT, GL_FALSE, sizeof(float), (void*)0);
      glEnableVertexAttribArray(2);
      // Attribute 3 = frozen hash position (see hashVbo in the header).
      if (!hashVbo) glGenBuffers(1, &hashVbo);
      glBindBuffer(GL_ARRAY_BUFFER, hashVbo);
      glVertexAttribPointer(3, 4, GL_FLOAT, GL_FALSE, 4 * sizeof(float), (void*)0);
      glEnableVertexAttribArray(3);
      // Attribute 9 = how far apart the stars are around each (see identSpacing).
      if (!spaceVbo) glGenBuffers(1, &spaceVbo);
      glBindBuffer(GL_ARRAY_BUFFER, spaceVbo);
      glVertexAttribPointer(9, 3, GL_FLOAT, GL_FALSE, 3 * sizeof(float), (void*)0);
      glEnableVertexAttribArray(9);
      // Attributes 7, 8 = the two dust anchors (see anchorVbo in the header).
      for (int a = 0; a < 2; ++a) {
        if (!anchorVbo[a]) glGenBuffers(1, &anchorVbo[a]);
        glBindBuffer(GL_ARRAY_BUFFER, anchorVbo[a]);
        glVertexAttribPointer(7 + (GLuint)a, 4, GL_FLOAT, GL_FALSE, 4 * sizeof(float), (void*)0);
        glEnableVertexAttribArray(7 + (GLuint)a);
      }
    }
  }

  if (!ssboParticles) glGenBuffers(1, &ssboParticles);
  glBindBuffer(GL_SHADER_STORAGE_BUFFER,ssboParticles);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER,0, ssboParticles);

  if (!ssboObjects) glGenBuffers(1, &ssboObjects);
  glBindBuffer(GL_SHADER_STORAGE_BUFFER,ssboObjects);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER,1, ssboObjects);

  cameraTranslateUniform  = ulocCached(program, "uCamera");
  viewRotUniform          = ulocCached(program, "uViewRot");
  pointCountUniform       = ulocCached(program, "uPointCount");
  objectCoordinateUniform = ulocCached(program, "uPointCoordinates");
  objectCountUniform      = ulocCached(program, "uObjectCount");
  resolutionUniform       = ulocCached(program, "uResolution");
  temperatureUniform      = ulocCached(program, "uTemperature");
  renderModeUniform       = ulocCached(program, "uRenderMode");
  gridScaleUniform        = ulocCached(program, "uScale");
  gridAlphaUniform        = ulocCached(program, "uGridAlpha");
  gridExtentUniform       = ulocCached(program, "uGridExtent");
  realisticUniform        = ulocCached(program, "uRealistic");
  lightCountUniform       = ulocCached(program, "uLightCount");
  lightPositionsUniform   = ulocCached(program, "uLightPositions");
  lightColorsUniform      = ulocCached(program, "uLightColors");
  planetColorUniform      = ulocCached(program, "uPlanetColor");
  hasTextureUniform       = ulocCached(program, "uHasTexture");
  textureSamplerUniform   = ulocCached(program, "uTexture");
  normalMapUniform        = ulocCached(program, "uNormalMap");
  hasNormalMapUniform     = ulocCached(program, "uHasNormalMap");
  normalStrengthUniform   = ulocCached(program, "uNormalStrength");
  nightMapUniform         = ulocCached(program, "uNightMap");
  hasNightMapUniform      = ulocCached(program, "uHasNightMap");
  nightStrengthUniform    = ulocCached(program, "uNightStrength");
  uniformsCached = true;
}

void RenderedObject::UploadSSBOParticles(const std::vector<vec4>& points){
  glUseProgram(program);
  glBindBuffer(GL_SHADER_STORAGE_BUFFER,ssboParticles);
  glBufferData(GL_SHADER_STORAGE_BUFFER, points.size()*sizeof(vec4), points.data(), GL_STATIC_DRAW);
  glUniform1i(pointCountUniform,points.size());
}

void RenderedObject::UploadSSBOObjects(const std::vector<RayTracerObject>& objects){
  glUseProgram(program);
  glBindBuffer(GL_SHADER_STORAGE_BUFFER,ssboObjects);
  glBufferData(GL_SHADER_STORAGE_BUFFER, objects.size()*sizeof(RayTracerObject), objects.data(), GL_STATIC_DRAW);

  glUniform1i(objectCountUniform,objects.size());
}

void RenderedObject::uploadPlanetColor(const vec3& color)
{
  glUseProgram(program);
  if (planetColorUniform != (unsigned int)-1)
    glUniform3f(planetColorUniform, color.x, color.y, color.z);
}

// Flip an RGBA8 image left to right, in place (see loadTexture's mirrorU).
static void MirrorRowsRGBA(unsigned char* data, int w, int h, bool flipNormalX)
{
  for (int y = 0; y < h; ++y) {
    unsigned char* row = data + (size_t)y * w * 4;
    for (int x = 0; x < w / 2; ++x) {
      unsigned char* a = row + (size_t)x * 4;
      unsigned char* b = row + (size_t)(w - 1 - x) * 4;
      for (int c = 0; c < 4; ++c) std::swap(a[c], b[c]);
    }
    if (flipNormalX)
      for (int x = 0; x < w; ++x) row[(size_t)x * 4] = (unsigned char)(255 - row[(size_t)x * 4]);
  }
}

// A finer picture beside the ordinary one: <picture>_hi.tex, made by
// tools/planet_heights.py --picture. DXT1 blocks with their smaller copies,
// so a 16384-wide map is 90 MB on the GPU and is not decoded at load.
static bool LoadPackedPicture(const std::string& path, bool mirrorU, GLuint& texOut, vec3& meanOut)
{
  const size_t dot = path.find_last_of('.');
  const std::string packed = (dot == std::string::npos ? path : path.substr(0, dot)) + "_hi.tex";
  FILE* fp = std::fopen(packed.c_str(), "rb");
  if (!fp) return false;
  unsigned char hd[28];
  uint32_t w = 0, h = 0, levels = 0;
  float mean[3] = {0.5f, 0.5f, 0.5f};
  bool ok = std::fread(hd, 1, 28, fp) == 28 && hd[0] == 'P' && hd[1] == 'T' && hd[2] == 'X' && hd[3] == '1';
  if (ok) { std::memcpy(&w, hd + 4, 4); std::memcpy(&h, hd + 8, 4); std::memcpy(&levels, hd + 12, 4); std::memcpy(mean, hd + 16, 12); }
  GLint maxSize = 0, nExt = 0;
  glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxSize);
  glGetIntegerv(GL_NUM_EXTENSIONS, &nExt);
  bool s3tc = false;
  for (GLint i = 0; i < nExt && !s3tc; ++i) {
    const char* e = (const char*)glGetStringi(GL_EXTENSIONS, (GLuint)i);
    s3tc = e && std::strcmp(e, "GL_EXT_texture_compression_s3tc") == 0;
  }
  if (!ok || !s3tc || w < 8 || h < 4 || (w & 3) || (h & 3) || (GLint)w > maxSize || levels < 1 || levels > 16) { std::fclose(fp); return false; }
  unsigned char rev[256];                      // a row of a block's four 2-bit picks, turned round
  for (int i = 0; i < 256; ++i) rev[i] = (unsigned char)(((i & 3) << 6) | ((i & 12) << 2) | ((i & 48) >> 2) | ((i & 192) >> 6));
  GLuint tex = 0;
  glGenTextures(1, &tex);
  glBindTexture(GL_TEXTURE_2D, tex);
  std::vector<unsigned char> buf;
  uint32_t lw = w, lh = h, done = 0;
  for (; done < levels && lw >= 4 && lh >= 4; ++done, lw /= 2, lh /= 2) {
    const size_t bw = lw / 4, bh = lh / 4, n = bw * bh * 8;
    buf.resize(n);
    if (std::fread(buf.data(), 1, n, fp) != n) break;
    if (mirrorU)
      for (size_t y = 0; y < bh; ++y) {
        unsigned char* row = buf.data() + y * bw * 8;
        for (size_t x = 0; x < bw / 2; ++x) std::swap_ranges(row + x * 8, row + x * 8 + 8, row + (bw - 1 - x) * 8);
        for (size_t x = 0; x < bw; ++x) for (int k = 4; k < 8; ++k) row[x * 8 + k] = rev[row[x * 8 + k]];
      }
    glCompressedTexImage2D(GL_TEXTURE_2D, (GLint)done, 0x83F0 /* COMPRESSED_RGB_S3TC_DXT1 */, (GLsizei)lw, (GLsizei)lh, 0, (GLsizei)n, buf.data());
  }
  std::fclose(fp);
  if (done == 0) { glDeleteTextures(1, &tex); return false; }
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, (GLint)done - 1);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  texOut = tex;
  meanOut = vec3{ mean[0], mean[1], mean[2] };
  std::cout << "[texture] " << packed << " (" << w << " x " << h << ")\n";
  return true;
}

bool RenderedObject::loadTexture(const std::string& path, bool mirrorU)
{
  PerfCpu perfScope("job: texture load");
  // Release any previously loaded texture
  clearTexture();
  if (LoadPackedPicture(path, mirrorU, textureID, meanColor)) { hasTexture = true; return true; }

  int w, h, channels;
  // Do not flip: v=0 in our UV is the north pole (top row of an equirectangular map)
  stbi_set_flip_vertically_on_load(false);
  unsigned char* data = stbi_load(path.c_str(), &w, &h, &channels, 4);
  if (!data) {
    std::cerr << "[texture] failed to load '" << path << "': " << stbi_failure_reason() << "\n";
    return false;
  }
  if (mirrorU) MirrorRowsRGBA(data, w, h, false);

  glGenTextures(1, &textureID);
  glBindTexture(GL_TEXTURE_2D, textureID);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, data);
  glGenerateMipmap(GL_TEXTURE_2D);
  // Longitude wraps, latitude clamps (avoids pole seam artefacts)
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  // Average albedo, for the far impostor (Renderer::DrawObjectImpostor). A
  // textured planet's `data.color` is usually still the spawn default — the
  // surface shader reads the TEXTURE as its albedo (defaultFrag: baseColor =
  // texture(uTexture, vTexCoord).rgb), so that is what a distant dot has to be
  // coloured by, or Earth reads as generic brown instead of blue.
  // Weighted by sin(theta): an equirectangular map devotes as many rows to a
  // pole as to the equator, and an unweighted mean is dominated by ice.
  {
    double acc[3] = {0.0, 0.0, 0.0}, wsum = 0.0;
    const int step = std::max(1, std::min(w, h) / 128);   // sample, do not scan 8k maps
    for (int yy = 0; yy < h; yy += step) {
      const double theta = (double)(yy + 0.5) / (double)h * M_PI;
      const double wgt   = std::sin(theta);
      for (int xx = 0; xx < w; xx += step) {
        const unsigned char* px = data + ((size_t)yy * w + xx) * 4;
        acc[0] += wgt * px[0]; acc[1] += wgt * px[1]; acc[2] += wgt * px[2];
        wsum   += wgt;
      }
    }
    if (wsum > 0.0)
      meanColor = vec3{ (float)(acc[0] / wsum / 255.0),
                        (float)(acc[1] / wsum / 255.0),
                        (float)(acc[2] / wsum / 255.0) };
  }
  stbi_image_free(data);

  hasTexture = true;
  return true;
}

bool RenderedObject::loadTextureHDR(const std::string& path)
{
  clearTexture();

  int w, h, channels;
  stbi_set_flip_vertically_on_load(false);
  float* data = stbi_loadf(path.c_str(), &w, &h, &channels, 3);
  if (!data) {
    std::cerr << "[texture] failed to load HDR '" << path << "': " << stbi_failure_reason() << "\n";
    return false;
  }

  glGenTextures(1, &textureID);
  glBindTexture(GL_TEXTURE_2D, textureID);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB16F, w, h, 0, GL_RGB, GL_FLOAT, data);
  glGenerateMipmap(GL_TEXTURE_2D);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  stbi_image_free(data);

  hasTexture = true;
  return true;
}

void RenderedObject::clearTexture()
{
  if (textureID) {
    glDeleteTextures(1, &textureID);
    textureID = 0;
  }
  hasTexture = false;
}

bool RenderedObject::loadNormalMap(const std::string& path, bool mirrorU)
{
  clearNormalMap();

  int w, h, channels;
  stbi_set_flip_vertically_on_load(false);
  unsigned char* data = stbi_load(path.c_str(), &w, &h, &channels, 4);
  if (!data) {
    std::cerr << "[normalmap] failed to load '" << path << "': " << stbi_failure_reason() << "\n";
    return false;
  }
  if (mirrorU) MirrorRowsRGBA(data, w, h, true);

  glGenTextures(1, &normalMapID);
  glBindTexture(GL_TEXTURE_2D, normalMapID);
  // Normal maps are linear data (not sRGB) — upload as plain RGBA.
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, data);
  glGenerateMipmap(GL_TEXTURE_2D);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  stbi_image_free(data);

  hasNormalMap = true;
  return true;
}

void RenderedObject::clearNormalMap()
{
  if (normalMapID) {
    glDeleteTextures(1, &normalMapID);
    normalMapID = 0;
  }
  hasNormalMap = false;
}

bool RenderedObject::loadNightMap(const std::string& path, bool mirrorU)
{
  clearNightMap();

  int w, h, channels;
  stbi_set_flip_vertically_on_load(false);
  unsigned char* data = stbi_load(path.c_str(), &w, &h, &channels, 4);
  if (!data) {
    std::cerr << "[nightmap] failed to load '" << path << "': " << stbi_failure_reason() << "\n";
    return false;
  }
  if (mirrorU) MirrorRowsRGBA(data, w, h, false);

  glGenTextures(1, &nightMapID);
  glBindTexture(GL_TEXTURE_2D, nightMapID);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, data);
  glGenerateMipmap(GL_TEXTURE_2D);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  stbi_image_free(data);

  hasNightMap = true;
  return true;
}

void RenderedObject::clearNightMap()
{
  if (nightMapID) {
    glDeleteTextures(1, &nightMapID);
    nightMapID = 0;
  }
  hasNightMap = false;
}

void RenderedObject::uploadStarLighting(const std::vector<vec3>& positions,
                                         const std::vector<vec3>& colors)
{
  glUseProgram(program);
  int count = (int)std::min(positions.size(), (size_t)8);
  litPositions.assign(positions.begin(), positions.begin() + count);
  litColors.assign(colors.begin(), colors.begin() + std::min((size_t)count, colors.size()));
  if (lightCountUniform != (unsigned int)-1)
    glUniform1i(lightCountUniform, count);
  if (lightPositionsUniform != (unsigned int)-1 && count > 0)
    glUniform3fv(lightPositionsUniform, count, &positions[0].x);
  if (lightColorsUniform != (unsigned int)-1 && count > 0)
    glUniform3fv(lightColorsUniform, count, &colors[0].x);
}

// The lights live on the OBJECT; the uniforms live on a program every planet
// shares. Uploading them only when they are set left each planet drawing with
// whichever body set its lights last — invisible while every body had the same
// list (one sun), wrong the moment each got its own. So every lit draw
// re-sends this object's lights right before drawing.
void RenderedObject::applyStarLighting()
{
  const int count = (int)std::min(litPositions.size(), (size_t)8);
  if (lightCountUniform != (unsigned int)-1)
    glUniform1i(lightCountUniform, count);
  if (lightPositionsUniform != (unsigned int)-1 && count > 0)
    glUniform3fv(lightPositionsUniform, count, &litPositions[0].x);
  if (lightColorsUniform != (unsigned int)-1 && count > 0 && (int)litColors.size() >= count)
    glUniform3fv(lightColorsUniform, count, &litColors[0].x);
  {
    GLint l = ulocCached(program, "uOccN");
    if (l >= 0) {
      const int n = (int)std::min(litOcc.size(), (size_t)4);
      glUniform1i(l, n);
      if (n > 0) glUniform4fv(ulocCached(program, "uOcc"), n, &litOcc[0].x);
      glUniform1f(ulocCached(program, "uSunR"), litSunR);
    }
  }
}

void RenderedObject::uploadTemperature(float kelvin)
{
  cachedTemperature = kelvin;
  glUseProgram(program);
  if (temperatureUniform != (unsigned int)-1)
    glUniform1f(temperatureUniform, kelvin);
}

void RenderedObject::uploadRenderMode(int mode)
{
  cachedRenderMode = mode;
  glUseProgram(program);
  if (renderModeUniform != (unsigned int)-1)
    glUniform1i(renderModeUniform, mode);
}

// Join Glow as drawn: the cloud's setting, or GLOW_JOIN for an A/B.
float RenderedObject::glowJoinNow() const {
  static const float env = []{ const char* e = std::getenv("GLOW_JOIN"); return e ? (float)std::atof(e) : -1.0f; }();
  return env >= 0.0f ? env : cineGlowJoin;
}

void RenderedObject::uploadDustParams(float strength, float reddening, float darkest,
                                      float settle, float popColour, float lumSpread,
                                      float lumPivot, float lumPivotH, float coverage,
                                      float clumpScale, float influence, float contrast)
{
  glUseProgram(program);
  GLint l;
  l = ulocCached(program, "uDustStrength");   if (l >= 0) glUniform1f(l, strength);
  l = ulocCached(program, "uDustWeave");      if (l >= 0) glUniform1f(l, cineDustWeave);
  { static const float e = []{ const char* v = std::getenv("ARM_LIGHT"); return v ? (float)std::atof(v) : -1.0f; }();
    l = ulocCached(program, "uArmLight");     if (l >= 0) glUniform1f(l, e >= 0.0f ? e : cineArmLight); }
  { auto ev = [](const char* k){ const char* e = std::getenv(k); return e ? (float)std::atof(e) : -1.0f; };
    static const float lt = ev("LANE_THIN"), cg = ev("CORE_GLOW");
    l = ulocCached(program, "uLaneThin"); if (l >= 0) glUniform1f(l, lt >= 0.0f ? lt : cineLaneThin);
    l = ulocCached(program, "uGlowJoin"); if (l >= 0) glUniform1f(l, glowJoinNow());
    // How far apart this cloud's stars are, for the glow of the ones near the
    // camera (cloudVert, "glow seen from among the stars"): half of them lie
    // in a slab one rms across and q of that thick. HAZE_SMOOTH scales the
    // effect for an A/B; 0 = off.
    { static const float hs = []{ const char* e = std::getenv("HAZE_SMOOTH"); return e ? (float)std::atof(e) : 1.0f; }();
      // (seen from among its stars a cloud's glow is drawn from its first softRef particles)
      const double n = isStarfield ? 0.0 : (double)((softRef > 0) ? std::min(particles().size(), (size_t)softRef) : particles().size());
      const double q = std::clamp((double)dustAxisQ, 0.02, 1.0);
      const float gap = (n > 8.0 && cloudRmsRadius > 0.0f)
          ? (float)((double)cloudRmsRadius * std::cbrt(4.0 * 3.14159265 * q / n)) : 0.0f;
      l = ulocCached(program, "uHazeGap"); if (l >= 0) glUniform2f(l, gap, hs); }
    {
      static const char* e = std::getenv("LOOK3_TEST");   // "flat,tear,sharp" for an A/B
      float t[3] = {cineDustFlat, cineDustTear, cinePointSharp};
      if (e) std::sscanf(e, "%f,%f,%f", &t[0], &t[1], &t[2]);
      l = ulocCached(program, "uDustFlat");   if (l >= 0) glUniform1f(l, t[0]);
      l = ulocCached(program, "uDustTear");   if (l >= 0) glUniform1f(l, t[1]);
      l = ulocCached(program, "uPointSharp"); if (l >= 0) glUniform1f(l, t[2]);
    }
    l = ulocCached(program, "uDustStruct"); if (l >= 0) glUniform1f(l, starChunks.empty() ? (dustLive ? anchorStruct[0] + (anchorStruct[1] - anchorStruct[0]) * dustMix : dustStructure) : 1.0f);
    l = ulocCached(program, "uCoreGlow"); if (l >= 0) glUniform1f(l, cg >= 0.0f ? cg : cineCoreGlow); }
  { static const float e = []{ const char* v = std::getenv("ARM_BIAS"); return v ? (float)std::atof(v) : -1.0f; }();
    l = ulocCached(program, "uArmBias");      if (l >= 0) glUniform1f(l, e >= 0.0f ? e : cineArmBias); }
  l = ulocCached(program, "uDustReddening");  if (l >= 0) glUniform1f(l, reddening);
  l = ulocCached(program, "uDustDarkest");    if (l >= 0) glUniform1f(l, darkest);
  l = ulocCached(program, "uDustSettle");     if (l >= 0) glUniform1f(l, settle);
  l = ulocCached(program, "uPopColour");      if (l >= 0) glUniform1f(l, popColour);
  l = ulocCached(program, "uStarLumSpread"); if (l >= 0) glUniform1f(l, lumSpread);
  l = ulocCached(program, "uStarLumPivotC"); if (l >= 0) glUniform1f(l, lumPivot);
  l = ulocCached(program, "uStarLumPivotH"); if (l >= 0) glUniform1f(l, lumPivotH);
  // Per-sprite optical depth ceiling. 2.2: at the old 1.5 one maxed sprite still
  // passed 22% of the red, so a lane could never block in one layer; at 3.5 the
  // ridged lanes stacked into a solid black mass. Measured on an edge-on capture:
  // 1.5 -> mean 13.76, 2.2 -> 12.41, 3.5 -> 10.92 against 18.30 before the noise
  // change. NOTE this is the wrong knob to be tuning — the binary clear/opaque
  // look is structural (see the volumetric column work), not a constant.
  // Per-sprite optical depth ceiling. 0.22, and the small number is the point:
  // the ridged field (dust_common.glsl) carries ~7-11x the mean optical depth of
  // the smooth FBM it replaced at the same nominal setting, because ridged noise
  // SATURATES near 1 inside a ridge where smooth FBM only just cleared its
  // threshold. Calibrating the new field on dust AREA alone — which is what I
  // did first — matched coverage and multiplied extinction eightfold, and
  // blackhole.json went from mean 45.5 to 4.3.
  //
  // Measured, sweeping this constant against the two reference scenes whose
  // CONTENT did not change:
  //     depth  milky_way  blackhole      (HEAD: 25.545 / 45.554)
  //      2.2     25.34       4.27
  //      1.0       -         8.88
  //      0.5       -        20.84
  //      0.22    25.556     44.13   <-
  // universe.json is deliberately not part of this: its galaxies changed shape.
  // 1.5 is the SMOOTH field's ceiling, and it is paired with the smooth field
  // in dust_common.glsl — the two must move together. 0.22 existed only to
  // absorb the ridged multifractal's 7-11x higher mean optical depth (ridged
  // noise saturates inside a ridge where smooth noise barely clears its
  // threshold). Leave it at 0.22 with smooth noise and the dust all but
  // disappears; put the ridged field back without restoring 0.22 and
  // blackhole.json renders at mean 4.3 instead of 45.5.
  l = ulocCached(program, "uDustDepth");      if (l >= 0) glUniform1f(l, 1.5f);
  l = ulocCached(program, "uDustCoverage");   if (l >= 0) glUniform1f(l, coverage);
  l = ulocCached(program, "uDustClumpScale"); if (l >= 0) glUniform1f(l, clumpScale);
  l = ulocCached(program, "uDustInfluence");  if (l >= 0) glUniform1f(l, influence);
  l = ulocCached(program, "uDustContrast");   if (l >= 0) glUniform1f(l, contrast);
}

void RenderedObject::uploadNebulaScatterScale(float scale)
{
  cachedNebulaScatterScale = scale;
}

void RenderedObject::uploadParticleSizeSpread(float spread)
{
  cachedParticleSizeSpread = spread;
}

void RenderedObject::uploadResolution(int w, int h)
{
  glUseProgram(program);
  if (resolutionUniform != (unsigned int)-1)
    glUniform2f(resolutionUniform, (float)w, (float)h);
}

// Minimal #include support for raster shaders (mirrors the renderer's compute
// loader): lines of the form  #include "file.glsl"  are inlined relative to the
// including file's directory. Lets defaultFrag share clouds_common.glsl with RT.
static std::string readRasterShaderWithIncludes(const std::string& path, int depth = 0) {
  std::string out;
  if (depth > 4) return out;
  std::ifstream f(path);
  std::string dir = path.substr(0, path.find_last_of('/') + 1);
  std::string line;
  while (std::getline(f, line)) {
    size_t h = line.find("#include");
    if (h != std::string::npos) {
      size_t q1 = line.find('"', h);
      size_t q2 = (q1 == std::string::npos) ? std::string::npos : line.find('"', q1 + 1);
      if (q2 != std::string::npos) {
        out += readRasterShaderWithIncludes(dir + line.substr(q1 + 1, q2 - q1 - 1), depth + 1);
        continue;
      }
    }
    out += line + "\n";
  }
  return out;
}

// Long bent images are set aside by the cloud vertex shader and drawn as
// strips (cloudVert.glsl, uArcStage). What it sets aside is every value it
// hands the fragment shader, and the code that writes those to the list and
// reads them back is made here from the shader's own list of outputs, so a
// value added there is carried without anything to keep in step.
static int    sArcStride = 0;       // floats per entry of the list
static GLuint sArcBuf = 0;
static size_t sArcBufCap = 0;       // entries
static void expandArcIo(std::string& vert)
{
  const size_t mark = vert.find("//@ARC_IO");
  if (mark == std::string::npos) return;
  struct Var { std::string type, name; };
  std::vector<Var> vars;
  {
    std::istringstream in(vert);
    std::string line;
    while (std::getline(in, line)) {
      std::istringstream ls(line);
      std::string a, b, c, d;
      ls >> a >> b >> c;
      Var v;
      if (a == "flat" && b == "out") { ls >> d; v = {c, d}; }
      else if (a == "out")           { v = {b, c}; }
      else continue;
      const size_t semi = v.name.find(';');
      if (semi == std::string::npos) continue;
      v.name.erase(semi);
      if (v.name.find('[') != std::string::npos || v.name.rfind("gl_", 0) == 0) continue;
      vars.push_back(v);
    }
  }
  std::string store = "void arcStore(int slot) {\n  int o = slot * ARC_STRIDE;\n"
                      "  arcData[o] = gl_Position.x; arcData[o + 1] = gl_Position.y; arcData[o + 2] = gl_Position.z; arcData[o + 3] = gl_Position.w;\n"
                      "  arcData[o + 4] = gl_PointSize;\n";
  std::string load  = "void arcLoad(int slot) {\n  int o = slot * ARC_STRIDE;\n"
                      "  gArcPos = vec4(arcData[o], arcData[o + 1], arcData[o + 2], arcData[o + 3]);\n"
                      "  gArcSize = arcData[o + 4];\n";
  int at = 5;
  static const char* comp[4] = {".x", ".y", ".z", ".w"};
  for (const Var& v : vars) {
    const int n = v.type == "float" ? 1 : v.type == "vec2" ? 2 : v.type == "vec3" ? 3 : v.type == "vec4" ? 4 : 0;
    if (!n) { std::cerr << "[vert] ERROR: bent-image list cannot carry " << v.type << " " << v.name << "\n"; return; }
    for (int i = 0; i < n; ++i) {
      const std::string el = "arcData[o + " + std::to_string(at + i) + "]";
      const std::string m  = v.name + (n == 1 ? "" : comp[i]);
      store += "  " + el + " = " + m + ";\n";
      load  += "  " + m + " = " + el + ";\n";
    }
    at += n;
  }
  store += "}\n"; load += "}\n";
  sArcStride = at;
  vert.replace(mark, 9, "const int ARC_STRIDE = " + std::to_string(at) + ";\n" + store + load);
}

// One program per SHADER PAIR, not per object. Every galaxy in a universe is
// its own RenderedObject asking for the same cloudVert/cloudFrag, and compiling
// a private copy cost ~1.4 ms and ~70 KB each — 30 s and 2 GB for 20k galaxies,
// against 15 MB of actual star data. Programs live for the run; the map is
// bounded by the number of distinct shader files on disk.
static std::unordered_map<std::string, GLuint> s_programCache;

void RenderedObject::setupShaders(const std::string& vertPath, const std::string& fragPath){
  PerfCpu perfScope("job: shader setup");

  const std::string key = vertPath + "|" + fragPath;
  auto cached = s_programCache.find(key);
  if (cached != s_programCache.end()) {
    program = cached->second;
    hasBeenRendered = false;      // uniform locations are re-fetched by setupRender
    uniformsCached  = false;      // ...and stay invalid until it actually runs
    return;
  }

  std::string fragShader = readRasterShaderWithIncludes(fragPath);
  std::string vertShader = readRasterShaderWithIncludes(vertPath);
  expandArcIo(vertShader);

  // No glDeleteProgram here: the program this object is dropping may be shared
  // with every other object using the same pair.
  program = glCreateProgram();
  vertexShader = glCreateShader(GL_VERTEX_SHADER);
  const char* vertShaderCharBuffer = vertShader.c_str();
  glShaderSource(vertexShader, 1, &vertShaderCharBuffer, nullptr);
  glCompileShader(vertexShader);
  {
    GLint ok = 0; glGetShaderiv(vertexShader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
      char buf[512]; glGetShaderInfoLog(vertexShader, 512, nullptr, buf);
      std::cerr << "[vert] " << vertPath << ": " << buf << "\n";
    }
  }

  const char* fragShaderCharBuffer = fragShader.c_str();
  fragmentShader = glCreateShader(GL_FRAGMENT_SHADER);
  glShaderSource(fragmentShader, 1, &fragShaderCharBuffer, nullptr);
  glCompileShader(fragmentShader);
  {
    GLint ok = 0; glGetShaderiv(fragmentShader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
      char buf[512]; glGetShaderInfoLog(fragmentShader, 512, nullptr, buf);
      std::cerr << "[frag] " << fragPath << ": " << buf << "\n";
    }
  }

  glAttachShader(program, vertexShader);
  glAttachShader(program, fragmentShader);
  glLinkProgram(program);
  {
    GLint ok = 0; glGetProgramiv(program, GL_LINK_STATUS, &ok);
    if (!ok) {
      char buf[512]; glGetProgramInfoLog(program, 512, nullptr, buf);
      std::cerr << "[link] " << fragPath << ": " << buf << "\n";
    }
  }
  glDeleteShader(vertexShader);
  glDeleteShader(fragmentShader);
  s_programCache[key] = program;

  // After re-linking, uniform locations need refreshing.
  // setupRender() fetches them — mark as needing re-init.
  hasBeenRendered = false;
  uniformsCached  = false;
}

void RenderedObject::uploadViewCentre(GLuint program, double cx, double cy, double cz, float fovDeg)
{
  GLint lh = ulocCached(program, "uHasViewCentre");
  if (lh < 0) return;                       // shader doesn't use it (lines, RT, …)
  if (fovDeg >= kViewCentreFovDeg) { glUniform1i(lh, 0); return; }   // normal FOV: float path
  // View-space centre in DOUBLE (row-major gViewRotD · centre). The transverse
  // components (x,y) are small near the view axis, so they survive the cast to
  // float precisely — which is exactly the precision the shader's float rotation
  // of the huge centre threw away. Depth (z) stays large but only feeds 1/w.
  const double* R = gViewRotD;
  double vx = R[0]*cx + R[1]*cy + R[2]*cz;
  double vy = R[3]*cx + R[4]*cy + R[5]*cz;
  double vz = R[6]*cx + R[7]*cy + R[8]*cz;
  GLint lv = ulocCached(program, "uViewCentre");
  if (lv >= 0) glUniform3f(lv, (float)vx, (float)vy, (float)vz);
  glUniform1i(lh, 1);
}

void RenderedObject::transformPerspectiveMesh(GLuint program, const double cameraTranslate[3], const float viewRot[9],
                                                float fovDeg,
                                                int fbWidth, int fbHeight)
{
  //we bind the uniforms
  GLuint projectionMatrixBuffer = ulocCached(program, "uProj");
  GLuint worldMatrixBuffer = ulocCached(program, "uWorld");
  float proj[16];
  float aspect = (fbHeight > 0) ? (float)fbWidth / (float)fbHeight : (800.0f / 600.0f);
  float fovy   = fovDeg * M_PI / 180.0f;
  perspective(fovy, aspect, sZNear, sZFar, proj);
  //we fill perspective uniform
  glUniformMatrix4fv(projectionMatrixBuffer, 1, GL_FALSE, proj);

  // Camera-relative rendering for positioned meshes: the object→camera offset
  // is computed here in DOUBLE, so positions stay precise anywhere in the
  // galaxy (float uniforms quantise to ~100 AU at 1e9 AU coordinates).
  // Lines and clouds carry world-space float vertex buffers, so they keep the
  // legacy absolute path (their scales tolerate float).
  // Clouds join the relative path so object rotation (below) applies to the
  // particle offsets only, not the camera offset — and it improves precision.
  bool relative = (meshType == MeshType::sphere || meshType == MeshType::grid ||
                   meshType == MeshType::plane  || meshType == MeshType::cloud);

  // The large part is differenced against the anchor FIRST, then the exact
  // local offset is added — the whole point of the split. Adding them the
  // other way round would round the sum before the subtraction and throw the
  // precision away again.
  double relPosD[3] = {
    (coordinates.x - gCamAnchor[0]) + cameraTranslate[0] + localOffset.x,
    (coordinates.y - gCamAnchor[1]) + cameraTranslate[1] + localOffset.y,
    (coordinates.z - gCamAnchor[2]) + cameraTranslate[2] + localOffset.z
  };
  float relPos[3] = { (float)relPosD[0], (float)relPosD[1], (float)relPosD[2] };
  float absPos[3] = { (float)coordinates.x, (float)coordinates.y, (float)coordinates.z };
  // Legacy absolute path (lines): vertex buffers are world-space floats, so
  // they need the ABSOLUTE camera translate — recombine anchor + local.
  float camF[3]   = { (float)(cameraTranslate[0] - gCamAnchor[0]),
                      (float)(cameraTranslate[1] - gCamAnchor[1]),
                      (float)(cameraTranslate[2] - gCamAnchor[2]) };
  float zero[3]   = { 0, 0, 0 };

  const float* worldPos = relative ? relPos : absPos;
  const float* camUp    = relative ? zero   : camF;

  // World transform = Translation · Rotation. Rotation (Euler X/Y/Z) only
  // applies to spheres — grids/planes stay axis-aligned. Column-major layout.
  float r00 = 1, r01 = 0, r02 = 0;
  float r10 = 0, r11 = 1, r12 = 0;
  float r20 = 0, r21 = 0, r22 = 1;
  if ((meshType == MeshType::sphere || meshType == MeshType::cloud) &&
      (rotationDeg.x != 0.0f || rotationDeg.y != 0.0f || rotationDeg.z != 0.0f)) {
    const float d2r = 3.14159265358979323846f / 180.0f;
    float ca = std::cos(rotationDeg.x*d2r), sa = std::sin(rotationDeg.x*d2r);
    float cb = std::cos(rotationDeg.y*d2r), sb = std::sin(rotationDeg.y*d2r);
    float cc = std::cos(rotationDeg.z*d2r), sc = std::sin(rotationDeg.z*d2r);
    // R = Rz · Ry · Rx
    r00 = cc*cb;            r01 = cc*sb*sa - sc*ca; r02 = cc*sb*ca + sc*sa;
    r10 = sc*cb;            r11 = sc*sb*sa + cc*ca; r12 = sc*sb*ca - cc*sa;
    r20 = -sb;             r21 = cb*sa;            r22 = cb*ca;
  }
  // The lens draws the black hole's silhouette at its SHADOW radius, not its
  // horizon: no image can land inside 2.598 rs, so anything smaller leaves an
  // annulus of plain background between the disc and the ring — which reads as
  // the ring being detached from a small dot. 1.0 for everything else.
  if (lensMeshScale != 1.0f) {
    r00 *= lensMeshScale; r01 *= lensMeshScale; r02 *= lensMeshScale;
    r10 *= lensMeshScale; r11 *= lensMeshScale; r12 *= lensMeshScale;
    r20 *= lensMeshScale; r21 *= lensMeshScale; r22 *= lensMeshScale;
  }
  float worldEarth[16] = {
    r00, r10, r20, 0,
    r01, r11, r21, 0,
    r02, r12, r22, 0,
    worldPos[0], worldPos[1], worldPos[2], 1
  };

  //we fill the world transform uniform
  glUniformMatrix4fv(worldMatrixBuffer, 1, GL_FALSE, worldEarth);

  glUniform3fv(cameraTranslateUniform, 1, camUp);
  glUniform3fv(objectCoordinateUniform, 1, worldPos);
  if (viewRotUniform != (unsigned int)-1)
    glUniformMatrix3fv(viewRotUniform, 1, GL_TRUE, viewRot);

  // Upload resolution if uniform exists (raytracer plane uses this)
  if (resolutionUniform != (unsigned int)-1) {
    glUniform2f(resolutionUniform, (float)fbWidth, (float)fbHeight);
  }

  // Deep-zoom precision: the shader's centre is worldPos (= relPos for the
  // relative path). Hand it the double-computed view-space centre so the float
  // rotation of the huge relative centre cannot jitter the frame on playback.
  // The chunk path overrides this per chunk below. No-op above kViewCentreFovDeg.
  if (relative)
    uploadViewCentre(program, relPosD[0], relPosD[1], relPosD[2], fovDeg);
}

void RenderedObject::perspective(float fovyRadians, float aspect, float zNear, float zFar, float out[16]) {
  float f = 1.0f / std::tan(fovyRadians * 0.5f);

  for (int i=0; i<16; i++) out[i] = 0.0f;

  out[0]  = f / aspect;
  out[5]  = f;
  // Reversed-Z with clip z in [0, w] (glClipControl ZERO_TO_ONE at init):
  // near -> 1, far -> 0, so window depth is n/d. The far plane stays finite so
  // far clipping and GL_DEPTH_CLAMP behave exactly as before; only the mapping
  // of distance to depth changed.
  out[10] = zNear / (zFar - zNear);
  out[11] = -1.0f;
  out[14] = (zFar * zNear) / (zFar - zNear);
}

void RenderedObject::GenerateMeshLine(vec3&& origin){
  this->coordinates=(vec3){0.0f,0.0f,0.0f};
  this->hasBeenRendered=false;
  meshType=MeshType::line;
  linePoints.clear();
  linePoints.reserve(500);
  linePoints.emplace_back(origin);
  bufferSize = linePoints.size();
}

void RenderedObject::AddPointToLine(const vec3& point){
  this->hasBeenRendered=false;
  linePoints.emplace_back(point);
  bufferSize = linePoints.size();
}

void RenderedObject::TrimLinePoints(size_t maxPoints){
  if (maxPoints == 0 || linePoints.size() <= maxPoints) return;
  size_t excess = linePoints.size() - maxPoints;
  linePoints.erase(linePoints.begin(), linePoints.begin() + static_cast<ptrdiff_t>(excess));
  bufferSize = linePoints.size();
  hasBeenRendered = false;
}


void RenderedObject::renderLine(const double cameraTranslate[3], const float viewRot[9], float fovDeg, int fbWidth, int fbHeight){
  if(!hasBeenRendered) { setupRender(); }
  glBindVertexArray(vao);
  glBindBuffer(GL_ARRAY_BUFFER, vbo);
  // Re-uploaded every frame and grows with the trail length — GL_STREAM_DRAW so
  // the driver orphans/reuses storage instead of accumulating VRAM allocations.
  glBufferData(GL_ARRAY_BUFFER, linePoints.size()*sizeof(vec3), &linePoints[0], GL_STREAM_DRAW);
  glUseProgram(program);
  transformPerspectiveMesh(program, cameraTranslate, viewRot, fovDeg, fbWidth, fbHeight);
  glDrawArrays(GL_LINE_STRIP, 0, (GLsizei)linePoints.size());
  hasBeenRendered=true;
}

// Everything renderCloud uploads before its passes, apart from the projection.
// Split out so the far-galaxy batch sets the scene-wide values exactly the way
// an ordinary cloud draw does.
void RenderedObject::uploadCloudFrameUniforms(const double cameraTranslate[3], int fbHeight)
{
  glUseProgram(program);
  setCloudPlacementUniforms(cameraTranslate);
  {
    glUniform3f(ulocCached(program, "uDustAxis"), dustAxis[0], dustAxis[1], dustAxis[2]);
    glUniform4f(ulocCached(program, "uWeaveAxis"), weaveAxis[0], weaveAxis[1], weaveAxis[2], weaveAxis[3]);
    glUniform1f(ulocCached(program, "uDustFlatten"), dustFlatten);
    glUniform1f(ulocCached(program, "uDustScaleH"),  dustScaleH);
    glUniform1f(ulocCached(program, "uDustAxisQ"),   dustAxisQ);
    glUniform1f(ulocCached(program, "uCloudRms"),   0.5f * cloudRmsRadius);
    GLint hl = ulocCached(program, "uHashScale");
    if (hl >= 0) glUniform1f(hl, hashScale);
  }

  if (realisticUniform != (unsigned int)-1)
    glUniform1i(realisticUniform, realisticShading ? 1 : 0);
  // Dark-matter draw flag: default OFF; the debug branch flips it on for the
  // gray DM points only. Set every frame so the shared program never leaks it.
  const GLint dmDrawLoc = ulocCached(program, "uDMDraw");
  if (dmDrawLoc >= 0) glUniform1i(dmDrawLoc, 0);
  {
    GLint psLoc = ulocCached(program, "uCinePixelScale");
    if (psLoc >= 0) glUniform1f(psLoc, cinePixelScale);
    GLint hsLoc = ulocCached(program, "uUnresolvedStrength");
    if (hsLoc >= 0) glUniform1f(hsLoc, cineHazeStrength);
    GLint hzLoc = ulocCached(program, "uUnresolvedSize");
    if (hzLoc >= 0) glUniform1f(hzLoc, cineHazeSpread);
    { GLint rl = ulocCached(program, "uSpriteRefH"); if (rl >= 0) glUniform1f(rl, gSpriteRefHeight); }
    GLint vhLoc = ulocCached(program, "uViewportH");
    if (vhLoc >= 0) glUniform1f(vhLoc, (float)fbHeight);
    GLint rcLoc = ulocCached(program, "uResolvedCut");
    if (rcLoc >= 0) glUniform1f(rcLoc, cineResolvedCut);
    { GLint dl = ulocCached(program, "uDepthG");   if (dl >= 0) glUniform1f(dl, cineDepth);
      GLint dr = ulocCached(program, "uDepthRef"); if (dr >= 0) glUniform1f(dr, cineDepthRef);
      GLint dq = ulocCached(program, "uDepthOut"); if (dq >= 0) glUniform1f(dq, cineDepthOut); }
    GLint bzLoc = ulocCached(program, "uBlazeMax");
    if (bzLoc >= 0) glUniform1f(bzLoc, cineBlazeMax);
    {
      static float maxPoint = 0.0f;
      if (maxPoint <= 0.0f) { GLfloat r[2] = {1.0f, 64.0f}; glGetFloatv(GL_POINT_SIZE_RANGE, r); maxPoint = r[1]; }
      GLint sv = ulocCached(program, "uStreakView");
      if (sv >= 0) glUniform3f(sv, gStreakView[0], gStreakView[1], gStreakView[2]);
      GLint sm = ulocCached(program, "uStreakMaxPx");
      if (sm >= 0) glUniform1f(sm, maxPoint);
    }
    GLint sfLoc = ulocCached(program, "uStarfield");
    if (sfLoc >= 0) glUniform1i(sfLoc, 0);
    GLint ssLoc = ulocCached(program, "uStarSize");
    if (ssLoc >= 0) glUniform1f(ssLoc, cineStarSize);
    GLint gsLoc = ulocCached(program, "uGasStrength");
    if (gsLoc >= 0) glUniform1f(gsLoc, cineGasStrength);
    // Always uploaded: an unset uniform reads 0, which would black out every star.
    GLint sfgLoc = ulocCached(program, "uStarFieldGain");
    if (sfgLoc >= 0) glUniform1f(sfgLoc, cineStarFieldGain);
  }
}

RenderedObject::FarGalaxyResult RenderedObject::probeFarGalaxy(
    const float viewRot[9], float fovDeg, int fbWidth, int fbHeight,
    const double cameraTranslate[3], float farFalloff, float dustInfluenceFallback,
    float spriteReach, bool allowSkip, bool allowBatch,
    std::vector<FarGalaxyRecord>& recs, std::vector<FarGalaxyVert>& verts, FarBake* bake)
{
  if (!isStarfield || !isGalaxy || starChunks.size() != 1 || bufferSize <= 0 || !program)
    return FarGalaxyResult::Normal;
  const StarChunk& sc = starChunks[0];
  // Same arithmetic as drawStarfieldChunks, through the same helper.
  const double ox = (coordinates.x - gCamAnchor[0]) + cameraTranslate[0];
  const double oy = (coordinates.y - gCamAnchor[1]) + cameraTranslate[1];
  const double oz = (coordinates.z - gCamAnchor[2]) + cameraTranslate[2];
  const float aspect = (fbHeight > 0) ? (float)fbWidth / (float)fbHeight : 1.7778f;
  const float tanV   = std::tan(fovDeg * 3.14159265358979f / 180.0f * 0.5f);
  const float tanH   = tanV * aspect;
  double rotD[9] = {1,0,0, 0,1,0, 0,0,1};
  const bool hasRot = (rotationDeg.x != 0.0f || rotationDeg.y != 0.0f || rotationDeg.z != 0.0f);
  if (hasRot) EulerDegToMat3d(rotationDeg, rotD);

  // For a bake the view is turned to face the galaxy, so what it is given
  // (points, size, brightness) does not depend on where in the frame it was
  // when the bake happened to run.
  float faceRot[9];
  if (bake) {
    double lx = sc.center.x, ly = sc.center.y, lz = sc.center.z;
    if (hasRot) {
      const double rx = rotD[0]*lx + rotD[1]*ly + rotD[2]*lz, ry = rotD[3]*lx + rotD[4]*ly + rotD[5]*lz,
                   rz = rotD[6]*lx + rotD[7]*ly + rotD[8]*lz;
      lx = rx; ly = ry; lz = rz;
    }
    double fx = ox + lx, fy = oy + ly, fz = oz + lz;
    const double fl = std::sqrt(fx*fx + fy*fy + fz*fz);
    if (!(fl > 0.0)) return FarGalaxyResult::Normal;
    fx /= fl; fy /= fl; fz /= fl;
    double ax = 0.0, ay = 1.0, az = 0.0;
    if (std::fabs(fy) > 0.9) { ax = 1.0; ay = 0.0; }
    double sx = ay*fz - az*fy, sy = az*fx - ax*fz, sz = ax*fy - ay*fx;
    const double sl = std::sqrt(sx*sx + sy*sy + sz*sz);
    sx /= sl; sy /= sl; sz /= sl;
    const double ux = fy*sz - fz*sy, uy = fz*sx - fx*sz, uz = fx*sy - fy*sx;
    faceRot[0] = (float)sx;  faceRot[1] = (float)sy;  faceRot[2] = (float)sz;
    faceRot[3] = (float)ux;  faceRot[4] = (float)uy;  faceRot[5] = (float)uz;
    faceRot[6] = (float)-fx; faceRot[7] = (float)-fy; faceRot[8] = (float)-fz;
    viewRot = faceRot;
  }
  ChunkVis cv;
  const bool visible = chunkVisibility(sc, ox, oy, oz, hasRot, rotD, viewRot, tanH, tanV,
                                       fbWidth, fbHeight, cv);
  // FAR ONLY. A galaxy the camera is in or near always takes the ordinary
  // path, whatever the tests below would say about it.
  const double dist = std::sqrt(cv.cx * cv.cx + cv.cy * cv.cy + cv.cz * cv.cz);
  if (!(dist > 4.0 * (double)cv.r)) return FarGalaxyResult::Normal;

  if (!visible) {
    if (!allowSkip) return FarGalaxyResult::Normal;
    // The chunk draw would reject it too, so nothing of it is drawn today. Skip
    // the setup as well, but only when it is outside the view by more than the
    // largest sprite any pass could draw: the bounding-box test alone says
    // nothing about a sprite centred just past the edge.
    bool off = cv.depth < -cv.r;
    if (!off) {
      const float reach = spriteReach * tanV * cv.d;
      off = std::fabs(cv.vx) > tanH * cv.d + cv.r + reach ||
            std::fabs(cv.vy) > tanV * cv.d + cv.r + reach;
    }
    if (!off) return FarGalaxyResult::Normal;
    lastVisibleChunks = 0;
    lastDrawnStars    = 0;
    return FarGalaxyResult::Skipped;
  }

  if (!allowBatch) return FarGalaxyResult::Normal;
  if (!realisticShading && cachedRenderMode != 0) return FarGalaxyResult::Normal;   // the plain view batches solid points only
  // The count the chunk draw would settle on for a galaxy whose budget is its
  // own star count: min(built, screen-area cap).
  if (starBudgetOverride != sc.count || sc.first != 0) return FarGalaxyResult::Normal;
  const int n = std::min(sc.count, cv.cap);
  if (n <= 0 || n > kFarBatchStars || (int)farPrefix.size() < n * 3)
    return FarGalaxyResult::Normal;

  // The dust-density pass still runs per galaxy and reads the cached uniform
  // locations, so they must exist exactly as they would after a first draw.
  if (!hasBeenRendered) { setupRender(); cloudGpuDirty = true; hasBeenRendered = true; }
  else if (!uniformsCached) setupRender();

  FarGalaxyRecord g{};
  g.c0[0] = (float)cv.cx; g.c0[1] = (float)cv.cy; g.c0[2] = (float)cv.cz; g.c0[3] = sc.extent;
  float rm[9] = {1,0,0, 0,1,0, 0,0,1};                 // row-major, as setCloudPlacementUniforms
  if (hasRot) for (int i = 0; i < 9; ++i) rm[i] = (float)rotD[i];
  float spx = cv.screenPx;
  float holdT = 0.0f;
  const float holdF = (isGalaxy && galaxyDesc.radius > 0.0f)
                    ? LightHold(galaxyDesc.radius, spx, std::tan(fovDeg * 3.14159265358979f / 180.0f * 0.5f), (float)dist, 0.0f, true, holdT) : 1.0f;
  const float dimG = NearGalaxyLift(FarFieldDim(cv.want, n, farFalloff), cv.want, n, dist, farRefDist, spx, holdT) * holdF * holdF * ownLight * (realGalaxy ? RealDotLight(cv.screenPx) : 1.0f);
  g.r0[0] = rm[0]; g.r0[1] = rm[3]; g.r0[2] = rm[6]; g.r0[3] = spx;
  g.r1[0] = rm[1]; g.r1[1] = rm[4]; g.r1[2] = rm[7]; g.r1[3] = dimG;
  g.r2[0] = rm[2]; g.r2[1] = rm[5]; g.r2[2] = rm[8]; g.r2[3] = cachedTemperature;
  const double* R = gViewRotD;                          // as uploadViewCentre
  g.v0[0] = (float)(R[0]*cv.cx + R[1]*cv.cy + R[2]*cv.cz);
  g.v0[1] = (float)(R[3]*cv.cx + R[4]*cv.cy + R[5]*cv.cz);
  g.v0[2] = (float)(R[6]*cv.cx + R[7]*cv.cy + R[8]*cv.cz);
  g.v0[3] = ownDustInfluence(dustInfluenceFallback);
  g.d0[0] = dustAxis[0]; g.d0[1] = dustAxis[1]; g.d0[2] = dustAxis[2]; g.d0[3] = dustFlatten;
  g.d1[0] = dustScaleH;  g.d1[1] = dustAxisQ;   g.d1[2] = 0.5f * cloudRmsRadius; g.d1[3] = hashScale;
  for (int h = 0; h < gLfCount && h < 4; ++h) {         // as uploadLensForwardUniforms
    const double rx = cv.cx - gLfHoleRelD[h][0];
    const double ry = cv.cy - gLfHoleRelD[h][1];
    const double rz = cv.cz - gLfHoleRelD[h][2];
    g.l0[h] = (float)(rx * (double)gLfHoleDirW[h * 3 + 0]
                    + ry * (double)gLfHoleDirW[h * 3 + 1]
                    + rz * (double)gLfHoleDirW[h * 3 + 2]);
  }
  const unsigned int gal = (unsigned int)recs.size();
  recs.push_back(g);
  for (int i = 0; i < n; ++i)
    verts.push_back({farPrefix[(size_t)i*3], farPrefix[(size_t)i*3+1], farPrefix[(size_t)i*3+2],
                     (unsigned short)i, gal});
  lastVisibleChunks = 1;
  lastDrawnStars    = n;
  if (bake) { bake->cx = cv.cx; bake->cy = cv.cy; bake->cz = cv.cz; bake->r = cv.r; bake->n = n; bake->cap = cv.cap; }
  return FarGalaxyResult::Batched;
}

void RenderedObject::renderFarGalaxyBatch(const std::vector<FarGalaxyRecord>& recs,
                                          const std::vector<FarGalaxyVert>& verts,
                                          const double cameraTranslate[3], const float viewRot[9],
                                          float fovDeg, int fbWidth, int fbHeight,
                                          bool nav, int cacheSlot, bool uploadVerts,
                                          const std::vector<int>* firsts, const std::vector<int>* counts)
{
  if (recs.empty() || verts.empty() || !program) return;
  // A kept far field holds every far galaxy, and draws the ones in view.
  const bool some = firsts && counts;
  if (some && firsts->empty() && !uploadVerts) return;
  auto drawPoints = [&](GLsizei all) {
    if (!some) glDrawArrays(GL_POINTS, 0, all);
    else if (!firsts->empty())
      glMultiDrawArrays(GL_POINTS, firsts->data(), counts->data(), (GLsizei)firsts->size());
  };
  // One set of buffers for the batch built every frame, and one for each kept
  // far field, whose points are sent once and stay on the GPU.
  static GLuint sVao[3] = {0, 0, 0}, sVbo[3] = {0, 0, 0}, bSsbo = 0;
  const int bi = (cacheSlot >= 0 && cacheSlot < 2) ? cacheSlot + 1 : 0;
  GLuint& bVao = sVao[bi];
  GLuint& bVbo = sVbo[bi];
  if (!bSsbo) glGenBuffers(1, &bSsbo);
  if (!bVao) {
    glGenVertexArrays(1, &bVao);
    glGenBuffers(1, &bVbo);
    glBindVertexArray(bVao);
    glBindBuffer(GL_ARRAY_BUFFER, bVbo);
    glVertexAttribPointer(0, 3, GL_SHORT, GL_TRUE, sizeof(FarGalaxyVert), (void*)0);
    glEnableVertexAttribArray(0);
    glVertexAttribIPointer(4, 1, GL_UNSIGNED_SHORT, sizeof(FarGalaxyVert), (void*)offsetof(FarGalaxyVert, vid));
    glEnableVertexAttribArray(4);
    glVertexAttribIPointer(5, 1, GL_UNSIGNED_INT, sizeof(FarGalaxyVert), (void*)offsetof(FarGalaxyVert, gal));
    glEnableVertexAttribArray(5);
  }
  glBindVertexArray(bVao);
  glBindBuffer(GL_ARRAY_BUFFER, bVbo);
  { PerfScope ps("far field: send points");
  if (bi == 0)          glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(verts.size() * sizeof(FarGalaxyVert)), verts.data(), GL_STREAM_DRAW);
  else if (uploadVerts) glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(verts.size() * sizeof(FarGalaxyVert)), verts.data(), GL_STATIC_DRAW);
  }
  { PerfScope ps("far field: send records");
  // The records go to one of a few buffers in turn, written in place: the
  // one written now was last drawn from some frames ago and is idle. A new
  // store every frame (glBufferData) was now and then an 11 ms wait in the
  // driver. FAR_RING=0 = a new store every frame.
  static const bool ringOn = []{ const char* e = std::getenv("FAR_RING"); return !e || std::atoi(e) != 0; }();
  if (ringOn) {
    static GLuint ring[4] = {0, 0, 0, 0}; static size_t cap[4] = {0, 0, 0, 0}; static unsigned at = 0;
    at = (at + 1) & 3;
    if (!ring[at]) glGenBuffers(1, &ring[at]);
    const size_t need = recs.size() * sizeof(FarGalaxyRecord);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, ring[at]);
    if (cap[at] < need) { cap[at] = need + need / 2; glBufferData(GL_SHADER_STORAGE_BUFFER, (GLsizeiptr)cap[at], nullptr, GL_DYNAMIC_DRAW); }
    glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, (GLsizeiptr)need, recs.data());
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 9, ring[at]);
  } else {
  glBindBuffer(GL_SHADER_STORAGE_BUFFER, bSsbo);
  glBufferData(GL_SHADER_STORAGE_BUFFER, (GLsizeiptr)(recs.size() * sizeof(FarGalaxyRecord)), recs.data(), GL_STREAM_DRAW);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 9, bSsbo);
  }
  }
  PerfScope psDraw("far field: draws");

  uploadCloudFrameUniforms(cameraTranslate, fbHeight);
  transformPerspectiveMesh(program, cameraTranslate, viewRot, fovDeg, fbWidth, fbHeight);
  const GLint batchLoc = ulocCached(program, "uBatch");
  const GLint passLoc  = ulocCached(program, "uCloudPass");
  if (batchLoc >= 0) glUniform1i(batchLoc, 1);

  // The plain view: one draw of solid two-pixel points, in the state
  // renderCloud's own plain branch draws a point cloud in.
  if (nav) {
    glUniform1i(ulocCached(program, "uRealistic"), 0);
    glUniform1i(ulocCached(program, "uRenderMode"), 0);
    glUniform1i(ulocCached(program, "uDMDraw"), 0);
    glEnable(GL_DEPTH_CLAMP);
    glDepthFunc(GL_GEQUAL);
    glPointSize(2);
    drawPoints((GLsizei)verts.size());
    glDisable(GL_DEPTH_CLAMP);
    glDepthFunc(GL_GREATER);
    if (batchLoc >= 0) glUniform1i(batchLoc, 0);
    glBindVertexArray(0);
    return;
  }
  glUniform1i(ulocCached(program, "uRealistic"), 1);

  // Same state and pass order as renderCloud's realistic branch: every light
  // pass, then the dust. The caller runs this after every cloud's light and
  // before any cloud's dust, which is where both phases belong.
  const GLsizei count = (GLsizei)verts.size();
  glEnable(GL_PROGRAM_POINT_SIZE);
  glEnable(GL_DEPTH_CLAMP);
  glDepthFunc(GL_GEQUAL);
  glEnable(GL_BLEND);
  glDepthMask(GL_FALSE);
  glBlendFunc(GL_ONE, GL_ONE);
  if (passLoc >= 0) glUniform1i(passLoc, 0);
  drawPoints(count);
  if (cineGasStrength > 0.0f) {
    if (passLoc >= 0) glUniform1i(passLoc, 4);
    drawPoints(count);
  }
  if (passLoc >= 0) glUniform1i(passLoc, 1);
  drawPoints(count);
  glBlendFunc(GL_ZERO, GL_SRC_COLOR);
  if (passLoc >= 0) glUniform1i(passLoc, 3);
  drawPoints(count);
  glDisable(GL_BLEND);
  glDepthMask(GL_TRUE);
  glDisable(GL_PROGRAM_POINT_SIZE);
  glDisable(GL_DEPTH_CLAMP);
  glDepthFunc(GL_GREATER);

  if (batchLoc >= 0) glUniform1i(batchLoc, 0);
  glBindVertexArray(0);
}

void RenderedObject::updateFarCacheRecords(std::vector<FarGalaxyRecord>& recs, const std::vector<dvec3>& centres,
                                           const double cameraTranslate[3])
{
  const double* R = gViewRotD;
  const size_t n = std::min(recs.size(), centres.size());
  for (size_t i = 0; i < n; ++i) {
    FarGalaxyRecord& g = recs[i];
    const double cx = (centres[i].x - gCamAnchor[0]) + cameraTranslate[0];
    const double cy = (centres[i].y - gCamAnchor[1]) + cameraTranslate[1];
    const double cz = (centres[i].z - gCamAnchor[2]) + cameraTranslate[2];
    g.c0[0] = (float)cx; g.c0[1] = (float)cy; g.c0[2] = (float)cz;
    g.v0[0] = (float)(R[0]*cx + R[1]*cy + R[2]*cz);
    g.v0[1] = (float)(R[3]*cx + R[4]*cy + R[5]*cz);
    g.v0[2] = (float)(R[6]*cx + R[7]*cy + R[8]*cz);
    for (int h = 0; h < 4; ++h) {
      if (h >= gLfCount) { g.l0[h] = 0.0f; continue; }
      const double rx = cx - gLfHoleRelD[h][0], ry = cy - gLfHoleRelD[h][1], rz = cz - gLfHoleRelD[h][2];
      g.l0[h] = (float)(rx * (double)gLfHoleDirW[h * 3 + 0] + ry * (double)gLfHoleDirW[h * 3 + 1]
                      + rz * (double)gLfHoleDirW[h * 3 + 2]);
    }
  }
}

void RenderedObject::uploadDustInfluenceOnly(float influence)
{
  glUseProgram(program);
  const GLint l = ulocCached(program, "uDustInfluence");
  if (l >= 0) glUniform1f(l, influence);
}

// Real star objects inside this cloud, drawn by the cloud's own core pass with
// everything the cloud's stars are drawn with. Their positions are relative to
// the CAMERA (differenced in double by the caller), because a star you fly up
// to needs far more precision than an offset from the cloud's centre has.
void RenderedObject::drawHostedStars()
{
  static GLuint hvao = 0, hvbo = 0;
  if (!hvao) {
    glGenVertexArrays(1, &hvao); glGenBuffers(1, &hvbo);
    glBindVertexArray(hvao); glBindBuffer(GL_ARRAY_BUFFER, hvbo);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 10 * sizeof(float), (void*)0);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(3, 3, GL_FLOAT, GL_FALSE, 10 * sizeof(float), (void*)(3 * sizeof(float)));
    glEnableVertexAttribArray(3);
    glVertexAttribPointer(6, 4, GL_FLOAT, GL_FALSE, 10 * sizeof(float), (void*)(6 * sizeof(float)));
    glEnableVertexAttribArray(6);
  }
  glBindVertexArray(hvao);
  glBindBuffer(GL_ARRAY_BUFFER, hvbo);
  glBufferData(GL_ARRAY_BUFFER, hostedStars.size() * sizeof(float), hostedStars.data(), GL_STREAM_DRAW);
  const float ident[9] = {1,0,0, 0,1,0, 0,0,1};
  glUniform1i(ulocCached(program, "uExplicit"), 1);
  glUniform1f(ulocCached(program, "uRealStarLift"), gRealStarStops * 0.30103f);
  glUniform3f(ulocCached(program, "uCloudOrigin"), 0.0f, 0.0f, 0.0f);
  glUniformMatrix3fv(ulocCached(program, "uCloudRot"), 1, GL_TRUE, ident);
  glUniform1f(ulocCached(program, "uChunkExtent"), 0.0f);
  glUniform1i(ulocCached(program, "uHasViewCentre"), 0);
  uploadLensForwardUniforms(program, 0.0, 0.0, 0.0);
  glDrawArrays(GL_POINTS, 0, (GLsizei)(hostedStars.size() / 10));
  glUniform1i(ulocCached(program, "uExplicit"), 0);
  glBindVertexArray(vao);
}

void RenderedObject::renderCloud(const double cameraTranslate[3], const float viewRot[9], float fovDeg, int fbWidth, int fbHeight){
  // A starfield keeps no CPU-side copy: its positions live only in the static
  // VBO built by LoadStarfield, so the usual "empty buffer" guard must not fire.
  if(bufferSize == 0 || (!isStarfield && UVObjectMeshBuffer.empty())) return;
  if(!hasBeenRendered) { setupRender(); cloudGpuDirty = true; }
  else if (!uniformsCached) setupRender();   // built before first draw (LOD rebuild)
  glBindVertexArray(vao);

  // Positions are STATIC in the cloud's own frame, so they upload only when they
  // actually change (formation load, or a physics step writing new positions).
  // Previously this buffer — and a second camera-relative copy built by a CPU
  // loop over every particle — was re-uploaded every frame.
  if (cloudGpuDirty && !isStarfield) {
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, UVObjectMeshBuffer.size()*sizeof(float),
                 &UVObjectMeshBuffer[0], GL_STATIC_DRAW);
    cloudGpuDirty = false;
    ++positionsVersion;
    if (!hashDirty && !rescaled) movedSinceFreeze = true;
    rescaled = false;
    measureCloudExtent();
    // Freeze the star identities: the same positions and the same scale the
    // live hash would use RIGHT NOW, so an unmoved cloud renders identically.
    // Only when the particle set was redefined — a physics step or a snapshot
    // restore re-uploads positions but keeps every star who it is.
    if (hashDirty) {
      if (!hashVbo) glGenBuffers(1, &hashVbo);
      glBindBuffer(GL_ARRAY_BUFFER, hashVbo);
      std::vector<float> ident;
      // Worked out ahead on another thread, if that was from these particles.
      static const int prepEnv = []{ const char* e = std::getenv("IDENT_PREP"); return e ? std::atoi(e) : 1; }();   // 0 = always work it out here, 2 = say which
      if (prepEnv == 2) std::fprintf(stderr, "[prep] identity for %zu stars: %s\n", UVObjectMeshBuffer.size() / 3,
                                     prepared.ident.empty() ? "none prepared" :
                                     (prepared.rms == cloudRmsRadius && prepared.axis[3] == dustAxisQ) ? "prepared" : "prepared but does not fit");
      if (prepEnv != 0 && !prepared.ident.empty() && prepared.ident.size() == (UVObjectMeshBuffer.size() / 3) * 4 &&
          prepared.rms == cloudRmsRadius && prepared.axis[0] == dustAxis[0] && prepared.axis[1] == dustAxis[1] &&
          prepared.axis[2] == dustAxis[2] && prepared.axis[3] == dustAxisQ) {
        ident.swap(prepared.ident);
        identSpacing.swap(prepared.spacing);
        if (prepEnv == 3) {
          std::vector<float> here; buildFrozenIdentity(here);
          size_t bad = 0, badW = 0; double worst = 0;
          for (size_t i = 0; i < here.size() && i < ident.size(); ++i) if (here[i] != ident[i]) { ++bad; if ((i & 3) == 3) ++badW; worst = std::max(worst, (double)std::fabs(here[i] - ident[i])); }
          std::fprintf(stderr, "[prep] check %zu stars: %zu values differ (%zu crowding), worst %.6g, structure %.9g vs %.9g\n",
                       ident.size() / 4, bad, badW, worst, (double)dustStructure, (double)prepared.structure);
        }
        dustStructure = prepared.structure;
      } else {
        buildFrozenIdentity(ident);
      }
      prepared.ident = std::vector<float>();
      prepared.spacing = std::vector<float>();
      {
        identSpacing.resize(ident.size() / 4 * 3, 0.0f);
        if (!spaceVbo) glGenBuffers(1, &spaceVbo);
        glBindBuffer(GL_ARRAY_BUFFER, spaceVbo);
        glBufferData(GL_ARRAY_BUFFER, identSpacing.size()*sizeof(float), identSpacing.data(), GL_STATIC_DRAW);
        identSpacing = std::vector<float>();
        glBindBuffer(GL_ARRAY_BUFFER, hashVbo);
      }
      glBufferData(GL_ARRAY_BUFFER, ident.size()*sizeof(float), ident.data(), GL_STATIC_DRAW);
      {
        // Both dust anchors start as the frozen identity: nothing has moved.
        frozenCrowd.resize(ident.size() / 4);
        for (size_t i = 0; i < frozenCrowd.size(); ++i) frozenCrowd[i] = ident[i*4 + 3];
        for (int a = 0; a < 2; ++a) {
          if (!anchorVbo[a]) glGenBuffers(1, &anchorVbo[a]);
          glBindBuffer(GL_ARRAY_BUFFER, anchorVbo[a]);
          glBufferData(GL_ARRAY_BUFFER, ident.size()*sizeof(float), ident.data(), GL_DYNAMIC_DRAW);
          anchorBuf[a]    = std::vector<float>();
          anchorSend[a]   = false;
          anchorStruct[a] = dustStructure;
        }
        frozenStructure  = dustStructure;
        movedSinceFreeze = false;
        dustLive         = false;
        ++identityGen;
      }
      hashScale = std::max(cloudRmsRadius * 0.04f, 1e-6f);
      // The Filaments pattern lives in these frozen positions, so it is wound
      // about the axis they had. Following the live measurement instead moves
      // the whole pattern a little on every physics step, most at the rim.
      weaveAxis[0] = dustAxis[0]; weaveAxis[1] = dustAxis[1]; weaveAxis[2] = dustAxis[2];
      weaveAxis[3] = dustAxisQ;
      hashDirty = false;
    }
  }
  // Every draw below fetches aRim; see uploadRimFactors for why this cannot wait
  // for the bake.
  if (!isStarfield && rimVboCount < (size_t)bufferSize) uploadRimFactors();
  for (int a = 0; a < 2; ++a) {
    if (!anchorSend[a]) continue;
    anchorSend[a] = false;
    if (isStarfield || !anchorVbo[a] || anchorBuf[a].size() != (UVObjectMeshBuffer.size() / 3) * 4) continue;
    glBindBuffer(GL_ARRAY_BUFFER, anchorVbo[a]);
    glBufferSubData(GL_ARRAY_BUFFER, 0, anchorBuf[a].size()*sizeof(float), anchorBuf[a].data());
  }

  uploadCloudFrameUniforms(cameraTranslate, fbHeight);
  const GLint dmDrawLoc = ulocCached(program, "uDMDraw");
  transformPerspectiveMesh(program, cameraTranslate, viewRot, fovDeg, fbWidth, fbHeight);

  // Float-path far-field cap: give the haze pass the cloud's projected radius
  // in pixels, exactly like drawStarfieldChunks does per chunk. Far away the
  // lobe is capped to the cloud's true angular size (flux returned via
  // vHazeBoost); near, the radius is huge and the cap does nothing, so close
  // views are untouched. Without this a distant promoted or hand-made cloud
  // rendered as a stack of 8px+ lobes — a bloated ball, the same bug the chunk
  // path already had fixed.
  // How much of the view the cloud takes up: 1 = its radius is the view's
  // height, and anything the camera is inside of counts as filling it.
  float cloudViewShare = 0.0f;
  // A cloud a few pixels across is drawn from its first few hundred
  // particles: every one of them lands on the same few pixels, and the far
  // field's dim is worked out for the number drawn, so its light is the same.
  // All of them were going through every pass to make one dot. TINY_CLOUD=0 = all.
  float tinyK = 1.0f;
  // A cloud keeps its close look as it gets small in the view (LightHold,
  // above; cloudVert, uHold): holdF is the share of their size its light
  // sprites are drawn at. Not a cluster inside a galaxy: its look is tuned
  // at the size it is seen.
  float holdF = 1.0f, holdT = 0.0f;
  if (!isStarfield) {
    GLint spLoc = ulocCached(program, "uChunkScreenPx");
    if (spLoc >= 0) {
      float screenPx = 0.0f;
      if (cloudBoundRadius > 0.0f) {
        float px = (float)((coordinates.x - gCamAnchor[0]) + cameraTranslate[0]);
        float py = (float)((coordinates.y - gCamAnchor[1]) + cameraTranslate[1]);
        float pz = (float)((coordinates.z - gCamAnchor[2]) + cameraTranslate[2]);
        float depth = -(viewRot[6]*px + viewRot[7]*py + viewRot[8]*pz);
        if (depth > 1e-6f) {
          float tanV = std::tan(fovDeg * 3.14159265358979f / 180.0f * 0.5f);
          screenPx = cloudBoundRadius / (tanV * depth) * 0.5f * (float)fbHeight;
        }
        cloudViewShare = (px*px + py*py + pz*pz <= cloudBoundRadius * cloudBoundRadius) ? 1e9f
                       : (fbHeight > 0 ? screenPx / (float)fbHeight : 0.0f);
      }
      {
        float cx = (float)((coordinates.x - gCamAnchor[0]) + cameraTranslate[0]);
        float cy = (float)((coordinates.y - gCamAnchor[1]) + cameraTranslate[1]);
        float cz = (float)((coordinates.z - gCamAnchor[2]) + cameraTranslate[2]);
        const float dist = std::sqrt(cx*cx + cy*cy + cz*cz);
        const float tanV = std::tan(fovDeg * 3.14159265358979f / 180.0f * 0.5f);
        if (realisticShading && !cardSplit && cloudBoundRadius > 0.0f && bufferSize >= 2000 && tanV > 1e-9f && fbHeight > 0)
          holdF = LightHold((isGalaxy && galaxyDesc.radius > 0.0f) ? galaxyDesc.radius : cloudBoundRadius,
                            cloudBoundRadius / (tanV * dist) * 0.5f * (float)fbHeight, tanV, dist,
                            (float)((lightCount > 0) ? lightCount : bufferSize), isGalaxy, holdT);
      }
      // 0 = inactive (camera inside/behind the cloud, or radius unknown).
      glUniform1f(spLoc, screenPx);
      rimViewShare = cloudViewShare;
      // Same far-field flux rule the chunked path uses, so a hand-made cloud
      // and a galaxy seen from the same distance dim by the same amount. A
      // chunk's own pixel area works out to (2 x radius)^2, hence 16 x r^2.
      {
        static const bool tinyOn = []{ const char* e = std::getenv("TINY_CLOUD"); return !e || std::atoi(e) != 0; }();
        const int all = std::min(bufferSize, std::max(0, starCount()));
        if (tinyOn && screenPx > 0.0f && screenPx < 4.0f && cloudViewShare < 1e8f && all > 512 && hostedStars.empty() && realisticShading && softRef <= 0 && lightCount <= 0)
          tinyK = std::clamp(512.0f / (float)all + (1.0f - 512.0f / (float)all) * std::clamp((screenPx - 2.0f) * 0.5f, 0.0f, 1.0f), 0.0f, 1.0f);
      }
      GLint pdLoc = ulocCached(program, "uPointDim");
      if (pdLoc >= 0)
        glUniform1f(pdLoc, ownLight * ((screenPx > 0.0f)
                             ? FarFieldDim(16.0 * (double)screenPx * (double)screenPx, std::max(1, (int)std::lround((float)((lightCount > 0) ? lightCount : bufferSize) * tinyK)), cineFarFalloff)
                                 * ((isGalaxy && farRefDist > 0.0) ? std::pow(MidGalaxyDim(screenPx), 1.0f - holdT) : 1.0f)
                             : 1.0f));
    }
  }

  // Check render mode: if nebula, enable blending and larger point sprites
  // Use the value we uploaded rather than reading it back off the GPU.
  // glGetUniformiv wrote into this 4-byte stack slot through a cached location,
  // which is the only call in this function that can smash the stack, and it also
  // forced a driver round-trip PER CLOUD PER FRAME — 200 of them once a universe
  // exists. uploadRenderMode always sets cachedRenderMode alongside the uniform,
  // so the value is identical.
  const int curRenderMode = cachedRenderMode;

  // Stars occupy [0, nStars); dark-matter particles (if any) fill the tail
  // [nStars, bufferSize). The pretty/HDR passes draw only the stars; the debug
  // view adds the DM as gray dots.
  const int nStarsAll = std::min(bufferSize, std::max(0, starCount()));
  const int nStars = (tinyK < 1.0f) ? std::max(1, (int)std::lround((float)nStarsAll * tinyK)) : nStarsAll;
  const int nDM    = bufferSize - nStarsAll;

  // ── A cloud with more particles than the soft passes need (softRef) ──────
  // Glow is the sum of lobes of a set size on screen, so its cost goes with
  // particles x lobe area, and so does how smooth it is. More particles at the
  // same lobe size is the same picture, brighter, at several times the cost.
  // The same number of particles at a smaller lobe is a sharper picture that
  // falls apart into blobs. Both together is what there is to gain: a cloud
  // with k times softRef particles may shrink its lobes by sqrt(k), down to a
  // set share of its own size, and each lobe is brightened by the area it
  // lost, so the light is where the stars are and not smeared over the gaps
  // between arms. That only shows while the cloud is seen from outside. From
  // inside it the lobes are their full size, the first softRef particles
  // carry the glow, and nothing costs or looks different from a cloud of
  // softRef particles. SOFT_REF=0 draws everything from every particle.
  int   nSoft = nStars, nHaze = nStars;
  float hazeFineCap = 0.0f, hazeFineMin = 1.0f;
  {
    static const bool on = []{ const char* e = std::getenv("SOFT_REF"); return !e || std::atoi(e) != 0; }();
    static const float capK = []{ const char* e = std::getenv("HAZE_FINE"); return e ? (float)std::atof(e) : 0.16f; }();
    if (on && softRef > 0 && !isStarfield && nStars > softRef) {
      nSoft = softRef;
      const float kMin = std::sqrt((float)softRef / (float)nStars);
      const double dx = (coordinates.x - gCamAnchor[0]) + cameraTranslate[0];
      const double dy = (coordinates.y - gCamAnchor[1]) + cameraTranslate[1];
      const double dz = (coordinates.z - gCamAnchor[2]) + cameraTranslate[2];
      const double d  = std::sqrt(dx*dx + dy*dy + dz*dz);
      const float tanV  = std::tan(fovDeg * 3.14159265358979f / 180.0f * 0.5f);
      // its rms radius as a share of the view's height
      const float share = (d > 1e-20 && tanV > 1e-9f) ? (float)((double)cloudRmsRadius / ((double)tanV * d) * 0.5) : 1e9f;
      // Too small in the view to have arms to show: as it was, so nothing far
      // away changes brightness.
      const float ft   = std::clamp((share - 0.03f) / 0.05f, 0.0f, 1.0f);
      const float fade = ft * ft * (3.0f - 2.0f * ft);
      const float refH = (gSpriteRefHeight > 0.0f) ? gSpriteRefHeight : (float)fbHeight / std::max(cinePixelScale, 1e-3f);
      const float lobe = 19.0f * (0.3f + cineHazeSpread * 0.03f) / std::max(refH, 1.0f);   // a middling lobe, share of the view's height
      const float kC   = std::clamp(capK * share / std::max(lobe * holdF, 1e-9f), kMin, 1.0f);   // (holdF: the lobes are already that much smaller)
      const float kEff = 1.0f + (kC - 1.0f) * fade;
      nHaze = std::clamp((int)std::lround((float)softRef / (kEff * kEff)), softRef, nStars);
      hazeFineCap = capK * cloudRmsRadius;
      hazeFineMin = 1.0f + (0.8f * kMin - 1.0f) * fade;
    }
  }
  static const int lightEnv = []{ const char* e = std::getenv("LIGHT_COUNT"); return e ? std::atoi(e) : 0; }();   // an A/B of a softRef cloud's light
  const int lightN = (lightEnv > 0 && softRef > 0) ? lightEnv : lightCount;
  const float hazeGain = (!isStarfield && nHaze > 0 && (lightN > 0 || nHaze != nStars))
                       ? (float)(lightN > 0 ? lightN : nStars) / (float)nHaze : 1.0f;
  {
    // A glow lobe is at least this many star spacings across (cloudVert,
    // uHazeLocal). The spacing is of ALL the stars; the glow is drawn from
    // nHaze of them, which lie that much further apart.
    static const float localK = []{ const char* e = std::getenv("HAZE_LOCAL"); return e ? (float)std::atof(e) : 7.5f; }();
    const double thin = (nHaze > 0) ? (double)nStars / (double)nHaze : 1.0;
    const double q    = std::clamp((double)dustAxisQ, 0.0, 1.0);
    const float  hl   = isStarfield ? 0.0f : localK * (float)std::pow(thin, 1.0 / 3.0 + (1.0 - q) / 6.0);
    GLint l = ulocCached(program, "uHazeLocal"); if (l >= 0) glUniform1f(l, hl);
    // The glow's light is moved out of the gaps and into the arms (cloudVert,
    // uHazeArms), by the cloud's Arm Light; 0 = the same everywhere.
    static const float armsK = []{ const char* e = std::getenv("HAZE_ARMS"); return e ? (float)std::atof(e) : 1.6f; }();
    l = ulocCached(program, "uHazeArms"); if (l >= 0) glUniform1f(l, isStarfield ? 0.0f : armsK * cineArmLight);
    // Glow on the near side of a cloud seen from just outside it (cloudVert,
    // uHazeNear): x = how far the cloud's centre is, y = how much. Only from
    // off a flat cloud's faces or past a round one's edge, and gone by two
    // reaches out, where the cloud is seen whole and looks as it did.
    static const float nearK = []{ const char* e = std::getenv("HAZE_NEAR"); return e ? std::clamp((float)std::atof(e), 0.0f, 1.0f) : 1.0f; }();
    float nearD = 0.0f, nearS = 0.0f;
    const double reach = (isGalaxy && galaxyDesc.radius > 0.0f) ? (double)galaxyDesc.radius : 3.0 * (double)rmsRadius();
    if (!isStarfield && nearK > 0.0f && reach > 0.0) {
      const double rx = (coordinates.x - gCamAnchor[0]) + cameraTranslate[0],
                   ry = (coordinates.y - gCamAnchor[1]) + cameraTranslate[1],
                   rz = (coordinates.z - gCamAnchor[2]) + cameraTranslate[2];
      const double dc = std::sqrt(rx*rx + ry*ry + rz*rz);
      double R[9] = {1,0,0, 0,1,0, 0,0,1};
      if (rotationDeg.x != 0.0f || rotationDeg.y != 0.0f || rotationDeg.z != 0.0f) EulerDegToMat3d(rotationDeg, R);
      const double a0 = dustAxis[0], a1 = dustAxis[1], a2 = dustAxis[2];
      const double h  = std::abs(rx * (R[0]*a0 + R[1]*a1 + R[2]*a2) + ry * (R[3]*a0 + R[4]*a1 + R[5]*a2) + rz * (R[6]*a0 + R[7]*a1 + R[8]*a2));
      const double qn = std::clamp((double)dustAxisQ, 0.03, 1.0);
      const double among = std::sqrt(std::max(dc*dc - h*h, 0.0) + (h / qn) * (h / qn)) / reach;
      double a = std::clamp((among - 0.8) / 0.6, 0.0, 1.0), b = std::clamp(dc / reach - 1.0, 0.0, 1.0);
      a = a * a * (3.0 - 2.0 * a); b = b * b * (3.0 - 2.0 * b);
      nearD = (float)dc; nearS = nearK * (float)(a * (1.0 - b));
    }
    l = ulocCached(program, "uHazeNear"); if (l >= 0) glUniform2f(l, nearD, nearS);
  }
  { GLint l = ulocCached(program, "uHold"); if (l >= 0) glUniform1f(l, holdF); }
  { GLint l = ulocCached(program, "uHazeFine"); if (l >= 0) glUniform2f(l, hazeFineCap, hazeFineMin);
    const float gasGain = (!isStarfield && nSoft > 0 && nSoft != nStars)
                        ? (float)(lightN > 0 ? lightN : nStars) / (float)nSoft : 1.0f;
    l = ulocCached(program, "uSoftGain");       if (l >= 0) glUniform2f(l, hazeGain, gasGain); }

  if (realisticShading) {
    const bool drawLight = (cloudDrawPhase != CloudDrawPhase::Dust);
    const bool drawDust  = (cloudDrawPhase != CloudDrawPhase::Light);
    // RT-like: pure-additive HDR glow, shader-controlled point size, no depth
    // writes. Two passes: a wide faint HAZE (continuous milk) then tiny crisp
    // CORES (individual stars).
    glEnable(GL_PROGRAM_POINT_SIZE);
    glEnable(GL_DEPTH_CLAMP);   // clamp instead of clip at the far plane
    glDepthFunc(GL_GEQUAL);     // reversed-Z: far stars sit at depth ~0 == cleared depth; GEQUAL lets them pass
    glEnable(GL_BLEND);
    glDepthMask(GL_FALSE);
    GLint passLoc = ulocCached(program, "uCloudPass");
    static const bool noFill = std::getenv("PERF_NOFILL") != nullptr;   // measure: vertex work only
    { static const int lfCull = []{ const char* e = std::getenv("LF_CULL"); return e ? std::atoi(e) : 1; }(); glUniform1i(ulocCached(program, "uLfCull"), lfCull); }
    if (noFill) { glEnable(GL_SCISSOR_TEST); glScissor(0, 0, 1, 1); }
    static const float frontEnv = []{ const char* e = std::getenv("STARS_FRONT"); return e ? (float)std::atof(e) : -1.0f; }();
    const float frontAmt = frontEnv >= 0.0f ? frontEnv : cineStarsFront;
    static const float knotEnv = []{ const char* e = std::getenv("KNOTS"); return e ? (float)std::atof(e) : -1.0f; }();
    const float knotAmt = knotEnv >= 0.0f ? knotEnv : cineKnots;
    const bool  frontSplit = frontAmt > 0.0f || knotAmt > 0.0f;   // knots are always drawn over the dust
    // Star Grain: the star points drawn again, each copy nudged a little way
    // from its star (cloudVert, uGrainCopy). Points only, so it costs a few
    // small sprites a star and none of the glow, dust or gas.
    static const float grainEnv = []{ const char* e = std::getenv("GRAIN"); return e ? (float)std::atof(e) : -1.0f; }();
    // Grain stands in for stars the cloud does not have. One that has them
    // needs that much less of it, and the points drawn stay about as many.
    int grainCopies = isStarfield ? 0
                    : std::clamp((int)std::lround((grainEnv >= 0.0f ? grainEnv : cineGrain) * 4.0f), 0, 8);
    if (nSoft < nStars && grainCopies > 0)
      grainCopies = std::max(1, (int)std::lround((float)grainCopies * (float)nSoft / (float)nStars));
    const GLint grainLoc = ulocCached(program, "uGrainCopy");
    auto drawGrain = [&]() {
      for (int k = 1; k <= grainCopies; ++k) { glUniform1i(grainLoc, k); glDrawArrays(GL_POINTS, 0, nStars); }
      if (grainCopies > 0) glUniform1i(grainLoc, 0);
    };
    { GLint kl = ulocCached(program, "uKnots"); if (kl >= 0) glUniform1f(kl, knotAmt); }
    { static const float mp = []{ const char* e = std::getenv("MIN_PT"); return e ? (float)std::atof(e) : 3.2f; }();
      GLint ml = ulocCached(program, "uMinPt"); if (ml >= 0) glUniform1f(ml, mp); }

    // The soft passes (glow, gas, dust) are where nearly all the pixels go,
    // and none of them holds detail a pixel wide. A cloud that takes up a
    // good part of the view draws them into a smaller target and lays the
    // result over the scene in one step; the star points stay at full size.
    // The target is three quarters of the VIEW's size, so under supersampling
    // it is a smaller share of the buffer, and a view already drawn small
    // (exploration) gets none. Scene depth is copied down, so a planet in
    // front still hides what is behind it.
    struct LowRes { GLuint fbo = 0, light = 0, dust = 0, depth = 0, prog = 0, vao = 0, upProg = 0, prog2 = 0; int W = 0, H = 0, AW = 0, AH = 0; GLint depthFmt = 0; };
    static LowRes lr;
    static const float lowEnv = []{ const char* e = std::getenv("CLOUD_LOWRES"); return e ? (float)std::atof(e) : -1.0f; }();
    // While the camera moves the soft layers are drawn smaller still (softM):
    // what they lose is detail a moving picture does not show, and they are
    // most of what a frame costs. Still, they are at full size again.
    const float softM = (gSkyMode == 1) ? 1.0f : std::clamp(gSoftScale, 0.25f, 1.0f);
    const float softML = (gSkyMode == 1) ? 1.0f : std::clamp(gSoftScaleL, 0.25f, 1.0f);   // glow and gas: their own share
    const float lowK = ((lowEnv >= 0.0f) ? lowEnv : std::clamp(0.75f / std::max(cinePixelScale, 1e-3f), 0.5f, 1.0f)) * softM;
    GLint prevFbo = 0, prevVp[4] = {0, 0, 0, 0};
    GLfloat prevClear[4] = {0, 0, 0, 0};
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prevFbo);
    glGetIntegerv(GL_VIEWPORT, prevVp);
    glGetFloatv(GL_COLOR_CLEAR_VALUE, prevClear);
    // Not with a black hole bending the picture: the bent sprites are sized
    // by the height they are drawn at and come out differently when small.
    // (A tile of the sky picture looks where the camera is not looking, so
    // how much of that view the cloud takes up says nothing: gSkyMode 1.)
    // (A view already drawn small, lowK 1, still goes this way: the glow is
    // drawn a third smaller and in the pyramid, and the dust picture is there
    // for the star points and the sky picture. CLOUD_LOWRES=1 = straight in.)
    static const bool lensLow = []{ const char* e = std::getenv("LENS_LOW"); return !e || std::atoi(e) != 0; }();
    bool low = !isStarfield && (lowEnv < 0.0f || lowEnv < 0.999f) && (cloudViewShare > 0.10f || gSkyMode == 1) && prevFbo != 0 && (gLfCount == 0 || lensLow) && !gCloudPointsOnly;
    GLint sceneDepthFmt = 0;
    if (low) {
      GLint type = GL_NONE, name = 0;
      glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &type);
      if (type != GL_NONE) glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &name);
      if (type == GL_TEXTURE)           glGetTextureLevelParameteriv((GLuint)name, 0, GL_TEXTURE_INTERNAL_FORMAT, &sceneDepthFmt);
      else if (type == GL_RENDERBUFFER) glGetNamedRenderbufferParameteriv((GLuint)name, GL_RENDERBUFFER_INTERNAL_FORMAT, &sceneDepthFmt);
      if (sceneDepthFmt == 0) low = false;
    }
    // The sky picture works on the small layers and nothing else: without
    // them a cloud is drawn as always, and a picture asked for is not made.
    const int  sky     = low ? gSkyMode : 0;
    const bool skyBake = gSkyMode == 1;
    // ── Soft layers in turns ──────────────────────────────────────────────
    // While the camera moves and the soft layers cost more than a frame has
    // (Renderer::NoteCameraMotion), each frame draws one turn's share of the
    // glow, gas and dust sprites (every n-th, cloudVert uTurn) and keeps the
    // picture; the other shares are the pictures kept from the last frames,
    // each turned to this frame's view. Added up (light) and multiplied
    // (dust) they are every sprite, some of them a frame or a few old. A
    // turn of the camera is made good exactly; moving shows as a short lag
    // in the soft layers alone. The first frame of a run draws them all once
    // and that picture stands in for the shares not drawn yet. One cloud at
    // a time (the first to ask); star points are never in turns.
    constexpr int kTurnMax = 6, kTurnFull = kTurnMax;
    // Slots past kTurnFull hold, for each share, the picture BEFORE its
    // latest (the fade, below): share k's is kTurnMax + 1 + k.
    constexpr int kTurnSlots = 2 * kTurnMax + 1, kLayMax = 2 * kTurnMax + 2;
    struct TurnHist {
      GLuint light[kTurnSlots] = {}, over[kTurnSlots] = {}, dust[kTurnSlots] = {};
      const void* owner = nullptr;
      long   frame = -10, start = -10, step = 0;
      int    n = 0, slot = 0, count = 0;
      bool   full = false, rest = false, fresh = false;
      long   born[kTurnSlots] = {};                                      // the frame each picture was drawn on
      bool   okL[kTurnSlots] = {}, okO[kTurnSlots] = {}, okD[kTurnSlots] = {};
      double rot[kTurnSlots][9] = {};
      double posA[kTurnSlots][3] = {}, posT[kTurnSlots][3] = {};   // where the camera was when each was drawn (anchor, translate)
      long   depthFrame = -10; double depthL = 0.0, depthD = 0.0;       // how far off the cloud's glow and its dust are, this frame
      const void* depthOwner = nullptr; double slipL = 0.0, slipD = 0.0;
      enum { GW = 32, GH = 18 };                                        // the same by part of the view: one over the distance, against the one above
      float  map[GW * GH * 2] = {}; bool mapDirty = false; GLuint mapTex = 0;
      float  mapB[(GW + 2) * (GH + 2) * 2] = {};                         // the same with a cell more all round, as it is sent
      // Dust in sheets (sheetSetup, below): the shares of a flat cloud are layers of it by height.
      const void* shOwner = nullptr; int shParts = 0; long shGen = 0;
      bool   shOn = false, shStale = false, plOn = false;
      double shCut[kTurnMax + 2] = {};                                   // the heights between one sheet and the next
      double shH[kTurnMax + 1] = {};                                     // each sheet's height now (the mean of its puffs); [kTurnFull] = of all of them
      double shSpread0 = 0.0;                                            // how thick a sheet was when the puffs were dealt
      std::vector<unsigned char> shOf;                                   // which share each particle is in (+128 = not in the dust layer: dealt at random)
      double plN[3] = {}, plO = 0.0, dFar = 0.0;                         // this frame, in the view: the plane's normal, its offset through the cloud's middle, the cloud's far side
      float  sL[kTurnSlots][2] = {}, sO[kTurnSlots][2] = {}, sD[kTurnSlots][2] = {};
      int    aL[kTurnSlots][2] = {}, aO[kTurnSlots][2] = {}, aD[kTurnSlots][2] = {};   // each texture's own size
      double tanV = 0.0, aspect = 0.0, lensKey = 0.0;
      GLuint prog = 0;
    };
    static TurnHist th;
    // Dust in sheets. A kept share is a flat picture, and to lay it into a
    // later frame's view every pixel of it has to be moved by how far off
    // the thing in that pixel is. That distance used to be worked out from
    // where the cloud's STARS are (a smoothed mean by part of the view, the
    // near ones counting for more), and the dust is not where the stars
    // are: looking along a disc at its far arms it came out a fifth to a
    // half too near, so every kept share of dust there was moved too far
    // each frame and put back when its turn came to be drawn again. That is
    // dust that jitters while the camera moves, and a galaxy that looks
    // different moving and still (each lane is as many copies as there are
    // turns, each a little out of place).
    // A flat cloud's dust lies in the cloud's plane, in a layer a few scale
    // heights thick. So the shares are dealt by HEIGHT in that layer and not
    // at random: each kept picture is then of one thin sheet, and what a
    // pixel of it shows is where the line of sight meets that sheet's plane.
    // That is known exactly, for every pixel, from any camera, with nothing
    // measured. What is left is a sheet's own thickness, a quarter or a
    // sixth of the layer's.
    // Stars outside the layer carry no dust in a flat cloud and are dealt at
    // random, so every share still has its part of the glow and gas. A round
    // cloud has no plane and keeps the distances below. TURN_SHEETS=0 = off.
    static const bool sheetsEnv = []{ const char* e = std::getenv("TURN_SHEETS"); return !e || std::atoi(e) != 0; }();
    static const bool sheetsIdx = []{ const char* e = std::getenv("TURN_INDEX"); return !e || std::atoi(e) != 0; }();
    auto sheetSetup = [&](int parts) {
      const size_t all = UVObjectMeshBuffer.size() / 3;
      const size_t nd  = std::min(all, (size_t)std::max(nSoft, 1));
      const bool flat = sheetsEnv && sheetsIdx && parts > 1 && parts <= kTurnMax && dustScaleH > 0.0f && dustAxisQ < 0.6f && nd >= 2000;
      if (!flat) { th.shOn = false; th.plOn = false; th.shOwner = nullptr; return; }
      if (th.shOn && th.shOwner == this && th.shParts == parts && th.shOf.size() == all && !th.shStale) return;
      const float a[3] = {dustAxis[0], dustAxis[1], dustAxis[2]};
      const float lim  = 1.9f * dustScaleH;                 // past this cloudVert gives a settled cloud no dust
      auto height = [&](size_t i) { const float* pp = &UVObjectMeshBuffer[i * 3]; return a[0] * pp[0] + a[1] * pp[1] + a[2] * pp[2]; };
      std::vector<float> hs; hs.reserve(nd);
      for (size_t i = 0; i < nd; ++i) { const float h = height(i); if (std::fabs(h) <= lim) hs.push_back(h); }
      if (hs.size() < (size_t)(64 * parts)) { th.shOn = false; th.plOn = false; th.shOwner = nullptr; return; }
      std::sort(hs.begin(), hs.end());
      th.shCut[0] = -lim; th.shCut[parts] = lim;
      for (int t = 1; t < parts; ++t) th.shCut[t] = hs[hs.size() * (size_t)t / (size_t)parts];
      th.shOf.assign(all, 0);
      for (size_t i = 0; i < all; ++i) {
        const float h = height(i);
        if (std::fabs(h) <= lim) { int k = 0; while (k < parts - 1 && (double)h >= th.shCut[k + 1]) ++k; th.shOf[i] = (unsigned char)k; }
        else { uint32_t x = (uint32_t)i * 2654435761u; x ^= x >> 15; x *= 2246822519u; x ^= x >> 13; th.shOf[i] = (unsigned char)(128u | (x % (uint32_t)parts)); }
      }
      th.shOn = true; th.shOwner = this; th.shParts = parts; th.shStale = false; th.shSpread0 = 0.0; ++th.shGen;
      th.depthFrame = -10;
    };
    // How far off this cloud's glow and its dust are, as one distance each
    // (what a kept share is shifted by, below), and how much of the cloud is
    // NOT at that distance: the part of a kept share that the shift gets
    // wrong, in view heights per frame of age per AU the camera moves. The
    // controller (Renderer::NoteCameraMotion) keeps fewer turns when that
    // grows past what can be seen.
    // The cloud's particles in view, from the camera: glow lobes are a set
    // size on screen, so each counts the same; a dust puff is as large as it
    // is near, so it counts by its area on screen. What moves a thing across
    // the view goes as one over its distance, so the distance to use is the
    // one whose inverse is the mean inverse.
    auto turnDepths = [&]() {
      if (th.depthFrame == gSoftTurnFrame && th.depthOwner == this) return;
      th.depthFrame = gSoftTurnFrame; th.depthOwner = this;
      const double* Rn = gViewRotD;
      const double tanV = std::tan((double)fovDeg * 3.14159265358979 / 360.0), aspect = (double)prevVp[2] / (double)std::max(prevVp[3], 1);
      const double o[3] = {(coordinates.x - gCamAnchor[0]) + cameraTranslate[0],
                           (coordinates.y - gCamAnchor[1]) + cameraTranslate[1],
                           (coordinates.z - gCamAnchor[2]) + cameraTranslate[2]};
      double R[9] = {1,0,0, 0,1,0, 0,0,1};
      if (rotationDeg.x != 0.0f || rotationDeg.y != 0.0f || rotationDeg.z != 0.0f) EulerDegToMat3d(rotationDeg, R);
      double A[9], ov[3];                         // the cloud's own axes to the view's, and the cloud's origin in the view
      for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) A[i * 3 + j] = Rn[i * 3] * R[j] + Rn[i * 3 + 1] * R[3 + j] + Rn[i * 3 + 2] * R[6 + j];
        ov[i] = Rn[i * 3] * o[0] + Rn[i * 3 + 1] * o[1] + Rn[i * 3 + 2] * o[2];
      }
      const double dC   = std::sqrt(o[0]*o[0] + o[1]*o[1] + o[2]*o[2]);
      const double near = std::max(0.1 * (double)cloudRmsRadius, 1e-12);
      const size_t np   = std::min(UVObjectMeshBuffer.size() / 3, (size_t)std::max(nSoft, 1));
      th.plOn = false;
      if (th.shOn && th.shOwner == this && th.shOf.size() == UVObjectMeshBuffer.size() / 3) {
        const double a[3] = {dustAxis[0], dustAxis[1], dustAxis[2]};
        for (int i = 0; i < 3; ++i) th.plN[i] = A[i * 3] * a[0] + A[i * 3 + 1] * a[1] + A[i * 3 + 2] * a[2];
        th.plO  = th.plN[0] * ov[0] + th.plN[1] * ov[1] + th.plN[2] * ov[2];
        th.dFar = dC + 3.0 * (double)cloudRmsRadius;
        // Each sheet's height is that of its puffs as they stand, so a
        // cloud that is being stepped takes its sheets with it. Its stars
        // also change height among themselves: once a sheet is over half as
        // thick again as it was dealt, they are dealt again when the next
        // run begins, and at three times it is no sheet and is not used.
        double sm[kTurnMax + 1] = {}, sq[kTurnMax + 1] = {}; long cn[kTurnMax + 1] = {};
        for (size_t i = 0; i < np; ++i) {
          const unsigned char k = th.shOf[i];
          if (k >= (unsigned char)th.shParts) continue;
          const float* pp = &UVObjectMeshBuffer[i * 3];
          const double h = a[0] * pp[0] + a[1] * pp[1] + a[2] * pp[2];
          sm[k] += h; sq[k] += h * h; ++cn[k];
        }
        double all = 0.0, var = 0.0; long tot = 0;
        for (int k = 0; k < th.shParts; ++k) {
          th.shH[k] = cn[k] > 0 ? sm[k] / (double)cn[k] : 0.5 * (th.shCut[k] + th.shCut[k + 1]);
          if (cn[k] > 0) { all += sm[k]; tot += cn[k]; var += sq[k] - sm[k] * sm[k] / (double)cn[k]; }
        }
        th.shH[kTurnFull] = tot > 0 ? all / (double)tot : 0.0;
        const double spread = tot > 0 ? std::sqrt(std::max(var, 0.0) / (double)tot) : 0.0;
        if (th.shSpread0 <= 0.0) th.shSpread0 = spread;
        if (spread > 1.5 * th.shSpread0) th.shStale = true;
        th.plOn = tot > 0 && spread <= 3.0 * th.shSpread0;
      }
      constexpr int kMax = 16384, GW = (int)TurnHist::GW, GH = (int)TurnHist::GH;
      const size_t step = std::max<size_t>(1, (np + kMax - 1) / kMax);
      static float inv[kMax + 4], wgt[kMax + 4], pu[kMax + 4], pv[kMax + 4];
      double zLo = 1e300, zHi = 0.0;
      double T[2][9] = {};                         // over all of them, glow then dust: sums of w, wU, wV, wUU, wUV, wVV, wz, wzU, wzV
      static unsigned short cell[kMax + 4];
      static double gL[GW * GH], gLi[GW * GH], gD[GW * GH], gDi[GW * GH], tmp[GW * GH];
      for (int i = 0; i < GW * GH; ++i) gL[i] = gLi[i] = gD[i] = gDi[i] = 0.0;
      int m = 0;
      double sInv = 0.0, sW = 0.0, sWInv = 0.0;
      const double kx = 0.5 / (tanV * aspect), ky = 0.5 / tanV;
      for (size_t i = 0; i < np && m < kMax; i += step) {
        const float* pp = &UVObjectMeshBuffer[i * 3];
        const double x = A[0] * pp[0] + A[1] * pp[1] + A[2] * pp[2] + ov[0];
        const double y = A[3] * pp[0] + A[4] * pp[1] + A[5] * pp[2] + ov[1];
        const double z = A[6] * pp[0] + A[7] * pp[1] + A[8] * pp[2] + ov[2];
        if (!(z < 0.0)) continue;
        const double u = x / -z * kx + 0.5, v = y / -z * ky + 0.5;
        if (u < -0.1 || u > 1.1 || v < -0.1 || v > 1.1) continue;
        const double dd = std::sqrt(x*x + y*y + z*z);
        const double dn = std::max(dd, 0.05 * near), da = std::max(dd, near);
        const double w  = near * near / (da * da);
        const int cx = std::clamp((int)(u * GW), 0, GW - 1), cy = std::clamp((int)(v * GH), 0, GH - 1), c = cy * GW + cx;
        { const double U = u * GW, V = v * GH, zi = 1.0 / dn;
          pu[m] = (float)U; pv[m] = (float)V; zLo = std::min(zLo, zi); zHi = std::max(zHi, zi);
          for (int q = 0; q < 2; ++q) {
            const double ww = q ? w : 1.0;
            T[q][0] += ww; T[q][1] += ww * U; T[q][2] += ww * V; T[q][3] += ww * U * U; T[q][4] += ww * U * V; T[q][5] += ww * V * V;
            T[q][6] += ww * zi; T[q][7] += ww * zi * U; T[q][8] += ww * zi * V;
          } }
        inv[m] = (float)(1.0 / dn); wgt[m] = (float)w; cell[m] = (unsigned short)c; ++m;
        sInv += 1.0 / dn; sW += w; sWInv += w / dn;
        gL[c] += 1.0; gLi[c] += 1.0 / dn; gD[c] += w; gDi[c] += w / dn;
      }
      const double fall = std::max(dC, 0.5 * (double)cloudRmsRadius);
      const bool   got  = m >= 8 && sInv > 0.0 && sWInv > 0.0;
      th.depthL = got ? (double)m / sInv : fall;
      th.depthD = got ? sW / sWInv : fall;
      // The same by part of the view: what is near in one corner and far in
      // another (the near and far sides of a disc, the lane across the middle
      // of the sky from inside one) moves at its own speed. Smoothed, so a
      // part with few stars in it leans on its neighbours, and a part with
      // none takes the one distance.
      auto blur = [&](double* g) {
        for (int pass = 0; pass < 2; ++pass) {
          for (int y = 0; y < GH; ++y) for (int x = 0; x < GW; ++x)
            tmp[y * GW + x] = 0.25 * g[y * GW + std::max(x - 1, 0)] + 0.5 * g[y * GW + x] + 0.25 * g[y * GW + std::min(x + 1, GW - 1)];
          for (int y = 0; y < GH; ++y) for (int x = 0; x < GW; ++x)
            g[y * GW + x] = 0.25 * tmp[std::max(y - 1, 0) * GW + x] + 0.5 * tmp[y * GW + x] + 0.25 * tmp[std::min(y + 1, GH - 1) * GW + x];
        }
      };
      blur(gL); blur(gLi); blur(gD); blur(gDi);
      static const bool mapOn = []{ const char* e = std::getenv("TURN_MAP"); return !e || std::atoi(e) != 0; }();
      const double floorL = 0.5 * (double)std::max(m, 1) / (double)(GW * GH), floorD = 0.5 * sW / (double)(GW * GH);
      // One over the distance, as a PLANE across the view and what each part
      // of the view is off it. Seen from anywhere, one over the distance to
      // the points of a flat sheet is a straight slope across the picture,
      // and a galaxy's disc is a flat sheet: so the slope is fitted to the
      // stars in view (least squares), and only what is left over is taken
      // by part of the view, again as a fit and not a mean.
      // It was the mean of each part of the view, smoothed over the parts
      // round it. Looking along a disc at its far arms, one over the distance
      // doubles within two or three of those parts, and for dust the near
      // parts counted for more (a puff counts by its size on screen): the far
      // arms were given a distance a third too near, so their kept shares of
      // dust were moved a third too far each frame and put back when drawn
      // again. Flying down toward the disc while looking along it, that was
      // dust jumping every few frames. TURN_FIT=0 = the means, as before.
      static const bool fitOn = []{ const char* e = std::getenv("TURN_FIT"); return !e || std::atoi(e) != 0; }();
      double Gp[2][3] = {{0, 0, 0}, {0, 0, 0}};     // glow, dust: the slope's value at U = V = 0, and its rise per cell each way
      static double corr[2][GW * GH];
      const bool fit = fitOn && got && mapOn;
      if (fit) {
        for (int q = 0; q < 2; ++q) {
          const double* t = T[q];
          const double mu = t[1] / t[0], mv = t[2] / t[0], mz = t[6] / t[0];
          const double cuu = t[3] / t[0] - mu * mu, cuv = t[4] / t[0] - mu * mv, cvv = t[5] / t[0] - mv * mv;
          const double czu = t[7] / t[0] - mz * mu, czv = t[8] / t[0] - mz * mv;
          const double ruu = cuu + 1e-3, rvv = cvv + 1e-3, det = ruu * rvv - cuv * cuv;      // (stars all at one spot: no slope)
          const double b = (czu * rvv - czv * cuv) / det, c = (czv * ruu - czu * cuv) / det;
          Gp[q][0] = mz - b * mu - c * mv; Gp[q][1] = b; Gp[q][2] = c;
        }
        // what each star is off the slope, fitted round each part of the view
        static double S[2][8][GW * GH];             // sums of wU, wV, wUU, wUV, wVV, wr, wrU, wrV (the sum of w is gL / gD)
        for (int q = 0; q < 2; ++q) for (int k = 0; k < 8; ++k) for (int i = 0; i < GW * GH; ++i) S[q][k][i] = 0.0;
        for (int i = 0; i < m; ++i) {
          const double U = pu[i], V = pv[i];
          const int c = cell[i];
          for (int q = 0; q < 2; ++q) {
            const double ww = q ? (double)wgt[i] : 1.0, r = (double)inv[i] - (Gp[q][0] + Gp[q][1] * U + Gp[q][2] * V);
            S[q][0][c] += ww * U; S[q][1][c] += ww * V; S[q][2][c] += ww * U * U; S[q][3][c] += ww * U * V; S[q][4][c] += ww * V * V;
            S[q][5][c] += ww * r; S[q][6][c] += ww * r * U; S[q][7][c] += ww * r * V;
          }
        }
        for (int q = 0; q < 2; ++q) for (int k = 0; k < 8; ++k) blur(S[q][k]);
        for (int q = 0; q < 2; ++q) {
          const double* g0 = q ? gD : gL;
          const double  fl = q ? floorD : floorL;
          for (int y = 0; y < GH; ++y) for (int x = 0; x < GW; ++x) {
            const int i = y * GW + x;
            const double s0 = g0[i];
            if (!(s0 > 1e-300)) { corr[q][i] = 0.0; continue; }
            const double uc = x + 0.5, vc = y + 0.5;
            // moments about this part's middle, so the fit's value there is its first term
            const double su = S[q][0][i] - uc * s0, sv = S[q][1][i] - vc * s0;
            const double suu = S[q][2][i] - 2.0 * uc * S[q][0][i] + uc * uc * s0 + 0.25 * s0;      // (+ a quarter cell: with the stars
            const double svv = S[q][4][i] - 2.0 * vc * S[q][1][i] + vc * vc * s0 + 0.25 * s0;      //  in a line, no slope across it)
            const double suv = S[q][3][i] - uc * S[q][1][i] - vc * S[q][0][i] + uc * vc * s0;
            const double sr = S[q][5][i], sru = S[q][6][i] - uc * sr, srv = S[q][7][i] - vc * sr;
            // [s0 su sv; su suu suv; sv suv svv] [a b c] = [sr sru srv]
            const double c00 = suu * svv - suv * suv, c01 = sv * suv - su * svv, c02 = su * suv - sv * suu;
            const double det = s0 * c00 + su * c01 + sv * c02;
            const double a = (std::fabs(det) > 1e-12 * s0 * suu * svv) ? (sr * c00 + sru * c01 + srv * c02) / det : sr / s0;
            corr[q][i] = a * s0 / (s0 + 0.05 * fl + 1e-300);          // (few stars in a part: the slope alone)
          }
        }
      }
      for (int y = -1; y <= GH; ++y) for (int x = -1; x <= GW; ++x) {
        const int xi = std::clamp(x, 0, GW - 1), yi = std::clamp(y, 0, GH - 1), i = yi * GW + xi;
        double iL, iD;
        if (fit) {
          // (the cell more all round: the slope carried on, so the picture's edge is read as its middle is)
          const double uc = x + 0.5, vc = y + 0.5;
          iL = std::clamp(Gp[0][0] + Gp[0][1] * uc + Gp[0][2] * vc + corr[0][i], 0.5 * zLo, 1.5 * zHi);
          iD = std::clamp(Gp[1][0] + Gp[1][1] * uc + Gp[1][2] * vc + corr[1][i], 0.5 * zLo, 1.5 * zHi);
        } else {
          // (with few stars in a part, lean on the one distance by as much)
          const double kL = (got && mapOn) ? gL[i] / (gL[i] + 0.05 * floorL + 1e-300) : 0.0, kD = (got && mapOn) ? gD[i] / (gD[i] + 0.05 * floorD + 1e-300) : 0.0;
          iL = kL > 0.0 ? kL * (gLi[i] / gL[i]) + (1.0 - kL) / th.depthL : 1.0 / th.depthL;
          iD = kD > 0.0 ? kD * (gDi[i] / gD[i]) + (1.0 - kD) / th.depthD : 1.0 / th.depthD;
        }
        const int j = (y + 1) * (GW + 2) + (x + 1);
        th.mapB[j * 2] = (float)(iL * th.depthL); th.mapB[j * 2 + 1] = (float)(iD * th.depthD);
        if (x == xi && y == yi) { th.map[i * 2] = th.mapB[j * 2]; th.map[i * 2 + 1] = th.mapB[j * 2 + 1]; }
      }
      th.mapDirty = true;
      double aL = 0.0, aD = 0.0;
      if (got) for (int i = 0; i < m; ++i) {
        aL += std::fabs((double)inv[i] - (double)th.map[cell[i] * 2] / th.depthL);
        aD += (double)wgt[i] * std::fabs((double)inv[i] - (double)th.map[cell[i] * 2 + 1] / th.depthD);
      }
      th.slipL = got ? aL / (double)m / (2.0 * tanV) : 0.0;
      th.slipD = got ? aD / sW / (2.0 * tanV) : 0.0;
      if (std::getenv("TURN_DBG") && (gSoftTurnFrame % 60) == 0 && th.plOn) {
        // the sheets against the truth: for every dust-layer particle in view, one over its distance as its sheet's plane gives it
        double eS = 0.0, eM = 0.0; long cnt = 0;
        for (size_t i = 0; i < np; ++i) {
          const unsigned char k = th.shOf[i];
          if (k >= (unsigned char)th.shParts) continue;
          const float* pp = &UVObjectMeshBuffer[i * 3];
          const double x = A[0] * pp[0] + A[1] * pp[1] + A[2] * pp[2] + ov[0], y = A[3] * pp[0] + A[4] * pp[1] + A[5] * pp[2] + ov[1], z = A[6] * pp[0] + A[7] * pp[1] + A[8] * pp[2] + ov[2];
          if (!(z < 0.0)) continue;
          const double u = x / -z * kx + 0.5, v = y / -z * ky + 0.5;
          if (u < 0.0 || u > 1.0 || v < 0.0 || v > 1.0) continue;
          const double dd = std::sqrt(x * x + y * y + z * z);
          const double gs = std::max((th.plN[0] * x + th.plN[1] * y + th.plN[2] * z) / dd / (th.plO + th.shH[k]), 1.0 / th.dFar);
          const int c = std::clamp((int)(v * GH), 0, GH - 1) * GW + std::clamp((int)(u * GW), 0, GW - 1);
          eS += std::fabs(gs * dd - 1.0); eM += std::fabs((double)th.map[c * 2 + 1] / th.depthD * dd - 1.0); ++cnt;
        }
        if (cnt > 0) std::fprintf(stderr, "[turn] frame %ld: %ld dust-layer particles in view, %d sheets at %.3g %.3g %.3g %.3g; distance off by (mean): sheets %.1f%%, by part of the view %.1f%%\n",
                                  (long)gSoftTurnFrame, cnt, th.shParts, th.shH[0], th.shH[1], th.shH[2], th.shH[3], 100.0 * eS / (double)cnt, 100.0 * eM / (double)cnt);
      }
      if (std::getenv("TURN_DBG") && (gSoftTurnFrame % 60) == 0) {
        float lo[2] = {1e30f, 1e30f}, hi[2] = {0.0f, 0.0f};
        for (int i = 0; i < GW * GH; ++i) for (int c = 0; c < 2; ++c) { lo[c] = std::min(lo[c], th.map[i * 2 + c]); hi[c] = std::max(hi[c], th.map[i * 2 + c]); }
        std::fprintf(stderr, "[turn] frame %ld glow at %.4g, dust at %.4g, centre %.4g, rms %.4g, in view %d, off per AU: glow %.3g dust %.3g, by part of the view: glow %.2f to %.2f, dust %.2f to %.2f of that\n", (long)gSoftTurnFrame, th.depthL, th.depthD, dC, (double)cloudRmsRadius, m, th.slipL, th.slipD, 1.0f / hi[0], 1.0f / lo[0], 1.0f / hi[1], 1.0f / lo[1]);
      }
    };
    static const bool turnMerge = []{ const char* e = std::getenv("LAYER_MERGE"); return !e || std::atoi(e) != 0; }();
    const bool turnOn = low && (gSkyMode == 0 || (gSkyMode == 2 && gSkySeed)) && gSoftTurns > 1 && turnMerge &&
                        (th.owner == this || th.frame < gSoftTurnFrame - 1);
    // A run whose number of turns changes does not begin again with every
    // sprite drawn at once (the longest frame of a flight, each time the
    // number stepped): what its turns add up to is put together as the new
    // run's first picture, and the new turns take over from it a share a
    // frame. TURN_REGROUP=0 = begin again.
    static const bool regroupEnv = []{ const char* e = std::getenv("TURN_REGROUP"); return !e || std::atoi(e) != 0; }();
    int turnRegroup = 0;
    if (turnOn && (th.frame != gSoftTurnFrame || th.owner != this)) {
      const double tanV = std::tan((double)fovDeg * 3.14159265358979 / 360.0), aspect = (double)prevVp[2] / (double)std::max(prevVp[3], 1);
      const int    nT = std::min(gSoftTurns, kTurnMax);
      const bool same = th.owner == this && th.frame == gSoftTurnFrame - 1 && !gSkySeed &&
                        th.tanV == tanV && th.aspect == aspect && th.lensKey == gLfAllKey && th.count == nSoft + nHaze && th.fresh == gSoftDustFresh;
      const bool cont = same && th.n == nT;
      if (regroupEnv && same && th.n != nT && th.n > 1 && th.step > 0) turnRegroup = nT;
      if (turnRegroup) { th.frame = gSoftTurnFrame; th.rest = false; }
      else {
      if (!cont) {
        th.start = gSoftTurnFrame; th.step = 0;
        sheetSetup(nT);
        for (int k = 0; k < kTurnSlots; ++k) th.okL[k] = th.okO[k] = th.okD[k] = false;
      }
      th.fresh = gSoftDustFresh;
      th.owner = this; th.n = nT; th.tanV = tanV; th.aspect = aspect; th.lensKey = gLfAllKey; th.count = nSoft + nHaze;
      th.frame = gSoftTurnFrame;
      // A frame of rest: no new share is drawn and the kept ones are laid
      // down as they are (the camera has not moved since every one of them
      // was drawn, so they are still the picture). The frame goes to
      // something else: a share of a sky tile.
      th.rest = cont && gSoftTurnRest && th.step > (long)nT;
      if (!th.rest) {
        th.full = (th.step == 0);
        th.slot = th.full ? kTurnFull : (int)((th.step - 1) % th.n);
        ++th.step;
        if (gSoftFade && !th.full) {
          // (the fade: see layTurn. The texture the new picture goes into is the one that held the picture before last.)
          const int sN = th.slot, sO = kTurnMax + 1 + sN;
          std::swap(th.light[sN], th.light[sO]); std::swap(th.over[sN], th.over[sO]); std::swap(th.dust[sN], th.dust[sO]);
          for (int i = 0; i < 2; ++i) {
            std::swap(th.aL[sN][i], th.aL[sO][i]); std::swap(th.aO[sN][i], th.aO[sO][i]); std::swap(th.aD[sN][i], th.aD[sO][i]);
            std::swap(th.sL[sN][i], th.sL[sO][i]); std::swap(th.sO[sN][i], th.sO[sO][i]); std::swap(th.sD[sN][i], th.sD[sO][i]);
          }
          th.okL[sO] = th.okL[sN]; th.okO[sO] = th.okO[sN]; th.okD[sO] = th.okD[sN];
          for (int i = 0; i < 9; ++i) th.rot[sO][i] = th.rot[sN][i];
          for (int i = 0; i < 3; ++i) { th.posA[sO][i] = th.posA[sN][i]; th.posT[sO][i] = th.posT[sN][i]; }
        }
        th.born[th.slot] = gSoftTurnFrame;
        th.okL[th.slot] = th.okO[th.slot] = th.okD[th.slot] = false;
        for (int i = 0; i < 9; ++i) th.rot[th.slot][i] = gViewRotD[i];
        for (int i = 0; i < 3; ++i) { th.posA[th.slot][i] = gCamAnchor[i]; th.posT[th.slot][i] = cameraTranslate[i]; }
        // A run begun from the sky picture's tiles: its first picture is the
        // view from where the tiles were made, which the camera has left (by
        // up to eight times the distance that drops the tiles). Marked as
        // drawn from HERE it stayed that far out of place under the shares
        // drawn after it, until the last of them replaced it.
        if (th.full && gSkySeed) for (int i = 0; i < 3; ++i) { th.posA[th.slot][i] = gSkySeedCam[i]; th.posT[th.slot][i] = 0.0; }
      }
      }
    }
    bool turnRest = turnOn && th.rest && th.frame == gSoftTurnFrame && th.owner == this;
    GLuint tLight = 0, tDust = 0;          // the pictures being drawn into: the shared ones, or this turn's
    int    tW = 0, tH = 0, tAW = 0, tAH = 0;
    int    turnLightBegun = 0;
    bool   inLow = false, turnJoined = false;
    // Dust is never in turns: every puff is drawn every frame, so it is where
    // it should be however the camera moves. A kept share of it could only be
    // moved as one flat picture, and dust is near and far at the same spot of
    // the view: big near puffs and small far ones could not both be put right,
    // and whichever was not jittered. Glow and gas, which are smooth, are
    // still spread over the turns. (gSoftDustFresh; the controller knows the
    // dust's part of the cost does not shrink with more turns.)
    bool   lowIsDust = false;
    static const float lowEnvL = []{ const char* e = std::getenv("CLOUD_LOWRES_L"); return e ? (float)std::atof(e) : -1.0f; }();
    // The glow and the gas are the softest of them and go a third smaller still.
    const float lowKL = (lowEnvL >= 0.0f) ? lowEnvL : lowK / softM * softML * 0.67f;
    int lw = 1, lh = 1, lowDepthW = 0, lowDepthH = 0;
    float lowKNow = 1.0f;
    // ── The glow pyramid ──────────────────────────────────────────────────
    // A glow lobe is a smooth bump with nothing fine in it, and what it costs
    // is the pixels it covers: a lobe a hundred pixels wide costs a hundred
    // times one ten wide and shows no more. So beside the small light picture
    // sit copies of it at a half, a quarter, an eighth... of its size, and each
    // lobe is drawn in the copy where it is a few pixels across (cloudVert,
    // uPyr). The copies are then added back up, each doubled in size onto the
    // next, so every lobe costs about the same few dozen pixels whatever its
    // size on screen. All of it lives in one texture (the light picture at its
    // origin, the copies beside it), so it is still one draw.
    // What a lobe stands behind cannot be tested in a copy that small. A lobe
    // in a copy is tested once, where it stands (cloudVert), and goes to one
    // of two sets: behind what is drawn there (added only where nothing is
    // drawn in front), or in front of it (added everywhere).
    static const float pyrS = []{ const char* e = std::getenv("GLOW_PYR"); return e ? (float)std::atof(e) : 4.0f; }();   // lobe width in its copy, pixels; 0 = off
    struct PyrRect { float x, y, w, h; };
    PyrRect pyrB[8], pyrF[8];
    int   pyrLevels = 0, pyrAW = 0, pyrAH = 0;
    const int pyrPad = 2;   // a lobe is cut to its own copy (cloudFrag, vPyrClip); this only keeps the doubling from reading a neighbour
    auto pyrLayout = [&](int w, int h) {
      pyrLevels = 0; pyrAW = w; pyrAH = h;
      if (pyrS <= 0.0f) return;
      int x = w + pyrPad;
      for (int k = 1; k <= 8; ++k) {
        const int wk = (w + (1 << k) - 1) >> k, hk = (h + (1 << k) - 1) >> k;
        pyrB[k-1] = { (float)(x + pyrPad), (float)pyrPad, (float)wk, (float)hk };
        pyrF[k-1] = { (float)(x + pyrPad), (float)(pyrPad + hk + 2 * pyrPad), (float)wk, (float)hk };
        x += wk + 2 * pyrPad;
        pyrAH = std::max(pyrAH, 2 * (hk + 2 * pyrPad));
        pyrLevels = k;
        if ((float)std::max(wk, hk) <= 2.0f * pyrS) break;
      }
      pyrAW = x + pyrPad;
    };
    // Start drawing into the small target: `dustTarget` picks which of its two
    // pictures (the dust's is kept for the star points to read afterwards).
    const bool timeSoft = gSoftTimeOn && gSkyMode != 1;
    auto lowBegin = [&](bool dustTarget) {
      lowIsDust = dustTarget; sSoftMarkDust = dustTarget && gSoftDustFresh;
      if (timeSoft) softTimeMark(true);
      PassProbe pp("low: begin");
      lowKNow = dustTarget ? lowK : lowKL;
      lw = std::max(1, (int)std::lround((float)prevVp[2] * lowKNow));
      lh = std::max(1, (int)std::lround((float)prevVp[3] * lowKNow));
      if (!dustTarget) pyrLayout(lw, lh);
      if (!lr.fbo) {
        glGenFramebuffers(1, &lr.fbo);
        glGenTextures(1, &lr.light); glGenTextures(1, &lr.dust); glGenTextures(1, &lr.depth);
        glGenVertexArrays(1, &lr.vao);
        const char* vsrc = "#version 460 core\nout vec2 vUV;\nvoid main(){ vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2); vUV = p; gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0); }\n";
        const char* fsrc = "#version 460 core\nin vec2 vUV;\nout vec4 FragColor;\nuniform sampler2D uTex;\nuniform vec2 uScale;\nuniform vec2 uMax;\nuniform float uGain;\nvoid main(){ FragColor = vec4(texture(uTex, min(vUV * uScale, uMax)).rgb * uGain, 1.0); }\n";
        const GLuint vs = glCreateShader(GL_VERTEX_SHADER), fs = glCreateShader(GL_FRAGMENT_SHADER);
        glShaderSource(vs, 1, &vsrc, nullptr); glCompileShader(vs);
        glShaderSource(fs, 1, &fsrc, nullptr); glCompileShader(fs);
        lr.prog = glCreateProgram(); glAttachShader(lr.prog, vs); glAttachShader(lr.prog, fs); glLinkProgram(lr.prog);
        glDeleteShader(vs); glDeleteShader(fs);
      }
      const int needAW = dustTarget ? lw : pyrAW, needAH = dustTarget ? lh : pyrAH;
      if (lw > lr.W || lh > lr.H || needAW > lr.AW || needAH > lr.AH || lr.depthFmt != sceneDepthFmt) {
        lr.W = std::max(lr.W, lw); lr.H = std::max(lr.H, lh); lr.depthFmt = sceneDepthFmt;
        lr.AW = std::max({lr.AW, lr.W, needAW}); lr.AH = std::max({lr.AH, lr.H, needAH});
        for (GLuint t : {lr.light, lr.dust}) {
          const bool atlas = (t == lr.light);
          glBindTexture(GL_TEXTURE_2D, t);
          glTexImage2D(GL_TEXTURE_2D, 0, atlas ? kLightFmt : GL_RGBA16F, atlas ? lr.AW : lr.W, atlas ? lr.AH : lr.H, 0, GL_RGBA, GL_FLOAT, nullptr);
          glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
          glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
          glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
          glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        }
        glBindTexture(GL_TEXTURE_2D, lr.depth);
        glTexImage2D(GL_TEXTURE_2D, 0, sceneDepthFmt, lr.AW, lr.AH, 0, GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glBindTexture(GL_TEXTURE_2D, 0);
        lowDepthW = lowDepthH = 0;
      }
      tLight = lr.light; tDust = lr.dust; tW = lr.W; tH = lr.H; tAW = lr.AW; tAH = lr.AH;
      if (turnRest) {
        tW = th.aD[th.slot][0]; tH = th.aD[th.slot][1]; tDust = th.dust[th.slot];
        inLow = true;
        return;
      }
      if (turnOn) {
        // Each of this turn's pictures has a texture of its own, as large as
        // the layer and a quarter over (a moving camera's layers are smaller
        // than the shared ones, which are sized for a still camera). One that
        // has become too small is made again alone, and it is the one about
        // to be drawn: the other turns' pictures stay as they are.
        const int kind = dustTarget ? 2 : (drawLight && turnLightBegun == 0) ? 0 : 1;
        GLuint& tt = (kind == 0) ? th.light[th.slot] : (kind == 1) ? th.over[th.slot] : th.dust[th.slot];
        int*    al = (kind == 0) ? th.aL[th.slot]    : (kind == 1) ? th.aO[th.slot]   : th.aD[th.slot];
        const int nw = dustTarget ? lw : needAW, nh = dustTarget ? lh : needAH;
        if (!tt || nw > al[0] || nh > al[1]) {
          // Made once at the size the layer has at full share (the shared
          // pictures' size) while that is not much memory: growing a turn's
          // texture as the share crept up cost a missed frame each time.
          // TURN_TEX_FULL=0 = as large as needed and a quarter over.
          static const bool fullEnv = []{ const char* e = std::getenv("TURN_TEX_FULL"); return !e || std::atoi(e) != 0; }();
          const int fw = dustTarget ? lr.W : lr.AW, fh = dustTarget ? lr.H : lr.AH;
          const bool fullOk = fullEnv && fw >= nw && fh >= nh && (long)lr.W * lr.H <= 1400L * 800L;
          if (fullOk) { al[0] = std::max(al[0], fw); al[1] = std::max(al[1], fh); }
          al[0] = std::max({al[0], nw + nw / 4, 4}); al[1] = std::max({al[1], nh + nh / 4, 4});
          if (!tt) glGenTextures(1, &tt);
          glBindTexture(GL_TEXTURE_2D, tt);
          glTexImage2D(GL_TEXTURE_2D, 0, dustTarget ? GL_RGBA16F : kLightFmt, al[0], al[1], 0, GL_RGBA, GL_FLOAT, nullptr);
          glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
          glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
          glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
          glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
          glBindTexture(GL_TEXTURE_2D, 0);
        }
        tW = th.aD[th.slot][0]; tH = th.aD[th.slot][1];
        if (!dustTarget) { tAW = al[0]; tAH = al[1]; }
        tDust = th.dust[th.slot];
        if (dustTarget) { th.okD[th.slot] = true; th.sD[th.slot][0] = (float)lw; th.sD[th.slot][1] = (float)lh; }
        else if (drawLight && turnLightBegun++ == 0) { tLight = th.light[th.slot]; th.okL[th.slot] = true; th.sL[th.slot][0] = (float)lw; th.sL[th.slot][1] = (float)lh; }
        else { tLight = th.over[th.slot]; th.okO[th.slot] = true; th.sO[th.slot][0] = (float)lw; th.sO[th.slot][1] = (float)lh; }
      }
      // A sky tile made over several frames adds up in pictures of its own:
      // the shared ones are drawn over by the frames in between. Each share
      // is drawn onto what is there, so they add up (and round) as one draw.
      const bool accBake = skyBake && gSkyParts > 1;
      if (accBake) {
        struct SkyAcc { GLuint tex[3] = {}; int W = 0, H = 0, AW = 0, AH = 0; };
        static SkyAcc sa;
        if (!sa.tex[0] || sa.W != lr.W || sa.H != lr.H || sa.AW != lr.AW || sa.AH != lr.AH) {
          sa.W = lr.W; sa.H = lr.H; sa.AW = lr.AW; sa.AH = lr.AH;
          for (int j = 0; j < 3; ++j) {
            if (!sa.tex[j]) glGenTextures(1, &sa.tex[j]);
            glBindTexture(GL_TEXTURE_2D, sa.tex[j]);
            glTexImage2D(GL_TEXTURE_2D, 0, j == 1 ? GL_RGBA16F : kLightFmt, j == 1 ? sa.W : sa.AW, j == 1 ? sa.H : sa.AH, 0, GL_RGBA, GL_FLOAT, nullptr);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
          }
          glBindTexture(GL_TEXTURE_2D, 0);
          if (gSkyPart > 0) gSkyBakeBroken = true;      // what the earlier shares drew is gone: the tile is begun again
        }
        tDust = sa.tex[1]; tLight = sa.tex[drawLight ? 0 : 2];
      }
      inLow = true;
      glBindFramebuffer(GL_DRAW_FRAMEBUFFER, lr.fbo);
      glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, dustTarget ? tDust : tLight, 0);
      glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, lr.depth, 0);
      if (lowDepthW != lw || lowDepthH != lh) {
        {
          // Nothing stands in front of a picture of the sky, nor of the
          // glow's smaller copies: those are tested where they are added up.
          GLboolean dm = GL_FALSE; glGetBooleanv(GL_DEPTH_WRITEMASK, &dm);
          glDepthMask(GL_TRUE); glClearDepth(0.0); glClear(GL_DEPTH_BUFFER_BIT); glDepthMask(dm);
        }
        if (sky != 1) {
        glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)prevFbo);
        glBlitFramebuffer(prevVp[0], prevVp[1], prevVp[0] + prevVp[2], prevVp[1] + prevVp[3], 0, 0, lw, lh, GL_DEPTH_BUFFER_BIT, GL_NEAREST);
        } else if (gLfCount > 0) {
          // ...but a black hole does: its shadow (the black sphere drawn at
          // 2.598 rs) hides the sprites behind it in a tile as it does in the
          // view, or the tile would hold light and dust the view never shows
          // there. Drawn as the sphere it is (a disc over its outline, each
          // pixel at the depth of the sphere's near side): a hole inside a
          // galaxy has stars and dust inside that sphere too.
          static GLuint dprog = 0;
          if (!dprog) {
            const char* vsrc = "#version 460 core\nuniform mat4 uP; uniform vec3 uC; uniform vec3 uE1; uniform vec3 uE2;\n"
                               "void main(){ vec3 p = uC; if (gl_VertexID > 0) { float a = 6.2831853 * float(gl_VertexID - 1) / 48.0; p += cos(a) * uE1 + sin(a) * uE2; }\n"
                               "  gl_Position = uP * vec4(p, 1.0); }\n";
            const char* fsrc = "#version 460 core\nuniform vec3 uS; uniform float uRad; uniform vec2 uTanV; uniform vec2 uVpV; uniform vec2 uNF;\n"
                               "void main(){ vec3 d = normalize(vec3((gl_FragCoord.xy / uVpV * 2.0 - 1.0) * uTanV, -1.0));\n"
                               "  float b = dot(uS, d), q = b * b - (dot(uS, uS) - uRad * uRad);\n"
                               "  if (q < 0.0) discard;\n"
                               "  float dist = max((b - sqrt(q)) * -d.z, uNF.x);\n"
                               "  gl_FragDepth = clamp(uNF.x * (uNF.y - dist) / ((uNF.y - uNF.x) * dist), 0.0, 1.0); }\n";
            const GLuint vs = glCreateShader(GL_VERTEX_SHADER), fs = glCreateShader(GL_FRAGMENT_SHADER);
            glShaderSource(vs, 1, &vsrc, nullptr); glCompileShader(vs);
            glShaderSource(fs, 1, &fsrc, nullptr); glCompileShader(fs);
            dprog = glCreateProgram(); glAttachShader(dprog, vs); glAttachShader(dprog, fs); glLinkProgram(dprog);
            glDeleteShader(vs); glDeleteShader(fs);
          }
          float proj[16];
          perspective(fovDeg * 3.14159265f / 180.0f, (fbHeight > 0) ? (float)fbWidth / (float)fbHeight : 1.0f, sZNear, sZFar, proj);
          GLboolean dm = GL_FALSE, cm[4] = {GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE};
          glGetBooleanv(GL_DEPTH_WRITEMASK, &dm); glGetBooleanv(GL_COLOR_WRITEMASK, cm);
          GLint df = GL_GEQUAL; glGetIntegerv(GL_DEPTH_FUNC, &df);
          const GLboolean hadDepth = glIsEnabled(GL_DEPTH_TEST), hadBlend = glIsEnabled(GL_BLEND), hadCull = glIsEnabled(GL_CULL_FACE);
          glDisable(GL_CULL_FACE);
          glViewport(0, 0, lw, lh);
          glUseProgram(dprog);
          glUniformMatrix4fv(glGetUniformLocation(dprog, "uP"), 1, GL_FALSE, proj);
          glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
          glEnable(GL_DEPTH_TEST); glDepthFunc(GL_ALWAYS); glDepthMask(GL_TRUE); glDisable(GL_BLEND);
          glBindVertexArray(lr.vao);
          for (int k = 0; k < gLfCount && k < 4; ++k) {
            // (0.96 of the shadow's radius: by trial, the size at which a tile holds the
            // light inside the outline that the view shows with the drawn sphere there)
            const double D = (double)gLfHoleDist[k], Rm = 0.96 * 2.598 * (double)gLfHoleRs[k];
            if (!(D > Rm * 1.0001)) continue;
            const double v[3] = {(double)gLfHoleDirV[k*3], (double)gLfHoleDirV[k*3+1], (double)gLfHoleDirV[k*3+2]};
            const double cd = D - Rm * Rm / D, rho = 1.06 * Rm * std::sqrt(1.0 - (Rm / D) * (Rm / D));
            { const float tV = std::tan(fovDeg * 3.14159265f / 360.0f), tH = tV * ((fbHeight > 0) ? (float)fbWidth / (float)fbHeight : 1.0f);
              glUniform3f(glGetUniformLocation(dprog, "uS"), (float)(v[0]*D), (float)(v[1]*D), (float)(v[2]*D));
              glUniform1f(glGetUniformLocation(dprog, "uRad"), (float)Rm);
              glUniform2f(glGetUniformLocation(dprog, "uTanV"), tH, tV);
              glUniform2f(glGetUniformLocation(dprog, "uVpV"), (float)lw, (float)lh);
              glUniform2f(glGetUniformLocation(dprog, "uNF"), sZNear, sZFar); }
            const double ax[3] = {std::fabs(v[1]) < 0.9 ? 0.0 : 1.0, std::fabs(v[1]) < 0.9 ? 1.0 : 0.0, 0.0};
            double e1[3] = {v[1]*ax[2] - v[2]*ax[1], v[2]*ax[0] - v[0]*ax[2], v[0]*ax[1] - v[1]*ax[0]};
            const double l1 = std::sqrt(e1[0]*e1[0] + e1[1]*e1[1] + e1[2]*e1[2]);
            for (double& x : e1) x *= rho / l1;
            const double e2[3] = {v[1]*e1[2] - v[2]*e1[1], v[2]*e1[0] - v[0]*e1[2], v[0]*e1[1] - v[1]*e1[0]};
            glUniform3f(glGetUniformLocation(dprog, "uC"), (float)(v[0]*cd), (float)(v[1]*cd), (float)(v[2]*cd));
            glUniform3f(glGetUniformLocation(dprog, "uE1"), (float)e1[0], (float)e1[1], (float)e1[2]);
            glUniform3f(glGetUniformLocation(dprog, "uE2"), (float)e2[0], (float)e2[1], (float)e2[2]);
            glDrawArrays(GL_TRIANGLE_FAN, 0, 50);
          }
          glBindVertexArray(vao);
          glUseProgram(program);
          glColorMask(cm[0], cm[1], cm[2], cm[3]);
          glDepthFunc((GLenum)df); glDepthMask(dm);
          if (!hadDepth) glDisable(GL_DEPTH_TEST);
          if (hadBlend) glEnable(GL_BLEND);
          if (hadCull) glEnable(GL_CULL_FACE);
        }
        lowDepthW = lw; lowDepthH = lh;
      }
      glViewport(0, 0, lw, lh);
      const float cv = dustTarget ? 1.0f : 0.0f;
      glClearColor(cv, cv, cv, 1.0f);
      // The part in use only, and by writing it (ClearColorInParts): the
      // light picture's smaller copies are added up by reading the texture
      // that is being drawn into, and after a whole-texture clear the driver
      // unpacked all of it before each of those reads, eleven times a frame.
      // Two pixels past the picture, for the lookups that blend at its edge.
      if (accBake && gSkyPart > 0) {
        // the picture so far stays; only the glow's smaller copies start empty
        if (!dustTarget && pyrLevels > 0) {
          glEnable(GL_SCISSOR_TEST);
          for (int k = 0; k < pyrLevels; ++k) for (const PyrRect* r : {&pyrB[k], &pyrF[k]}) {
            glScissor((GLint)r->x - pyrPad, (GLint)r->y - pyrPad, (GLsizei)r->w + 2 * pyrPad, (GLsizei)r->h + 2 * pyrPad);
            glClear(GL_COLOR_BUFFER_BIT);
          }
          glDisable(GL_SCISSOR_TEST);
        }
      } else {
      const bool plain = dustTarget
          ? ClearColorInParts(2, std::min(lw + 2, tW), std::min(lh + 2, tH))
          : (pyrLevels > 0 && ClearColorInParts(1, needAW, needAH));
      if (!plain) glClear(GL_COLOR_BUFFER_BIT);
      }
      glClearColor(prevClear[0], prevClear[1], prevClear[2], prevClear[3]);
      glUniform1f(ulocCached(program, "uCinePixelScale"), 1.0f);
      glUniform1f(ulocCached(program, "uViewportH"), (float)lh);
      { // this picture's size against the size it has for a still camera
        const float def0 = std::clamp(0.75f / std::max(cinePixelScale, 1e-3f), 0.5f, 1.0f);
        glUniform1f(ulocCached(program, "uCoreFloor"), std::min(lowKNow / (dustTarget ? def0 : def0 * 0.67f), 1.0f)); }
      glUniform2f(ulocCached(program, "uSoftAA"), (dustTarget && !skyBake) ? gSoftPuffMin : 0.0f, (dustTarget && !skyBake) ? gSoftEdgeMin : 0.0f);
      glUniform1f(ulocCached(program, "uFwScale"), lowKNow / (dustTarget ? softM : softML));   // keep the detail the full-size picture would have (but none finer than a pixel of a picture made smaller for a moving camera)
    };
    // Soft layers in turns: lay this turn's picture and the kept ones over
    // the scene together, each looked up where this view's pixel lay in its
    // own view. Just past a kept picture's edge (the side the camera is
    // turning toward) its edge is drawn out; further than that, the others
    // stand in for it.
    auto layTurn = [&](int kindL, bool withDust, bool toScene, GLuint into = 0, int iw = 0, int ih = 0) {
      PassProbe pp(!toScene ? "turns: dust of all shares" : withDust ? "lay dust + light over scene" : "lay light over scene");
      if (!th.prog) {
        const char* vsrc = "#version 460 core\nout vec2 vUV;\nvoid main(){ vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2); vUV = p; gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0); }\n";
        const char* fsrc = "#version 460 core\nin vec2 vUV;\nlayout(location = 0, index = 0) out vec4 oLight;\nlayout(location = 0, index = 1) out vec4 oDust;\n"
                           "uniform sampler2D uL[14];\nuniform sampler2D uD[14];\nuniform int uCount;\nuniform int uHasL;\nuniform int uHasD;\n"
                           "uniform mat3 uM[14];\nuniform vec4 uLs[14];\nuniform vec4 uDs[14];\nuniform vec2 uW[14];\nuniform vec2 uTan;\nuniform int uDustOnly;\nuniform vec3 uTL[14];\nuniform vec3 uTD[14];\nuniform sampler2D uNear;\nuniform int uDustAll;\nuniform int uShift0;\n"
                           "uniform int uSolo;\nuniform vec4 uPl[14];\nuniform sampler2D uDF;\nuniform vec4 uDFs;\n"
                           "void main(){\n"
                           "  vec3 dir = normalize(vec3((vUV * 2.0 - 1.0) * uTan, -1.0));\n"
                           "  vec3 L = vec3(0.0), D = vec3(1.0); float sh = 0.0;\n"
                           "  vec2 nr = texture(uNear, (vUV * vec2(32.0, 18.0) + 1.0) / vec2(34.0, 20.0)).rg;\n"
                           "  if (uHasD != 0 && uDustAll != 0) D = texture(uDF, min(vUV * uDFs.xy, uDFs.zw)).rgb;\n"
                           "  for (int k = 0; k < uCount; ++k) {\n"
                           "    vec2 uv = vUV, ud = vUV;\n"
                           "    if (k > 0 || uShift0 != 0) {\n"
                           "      vec3 m = uM[k] * dir;\n"
                           "      vec3 q = m + uTL[k] * nr.r;\n"
                           "      if (q.z > -1e-4) continue;\n"
                           "      uv = (q.xy / -q.z) / uTan * 0.5 + 0.5;\n"
                           "      if (uv.x < -0.06 || uv.y < -0.06 || uv.x > 1.06 || uv.y > 1.06) continue;\n"
                           "      uv = clamp(uv, 0.0, 1.0);\n"
                           "      float gd = (uPl[k].w > 0.0) ? max(dot(uPl[k].xyz, dir), uPl[k].w) : nr.g;\n"
                           "      vec3 qd = m + uTD[k] * gd;\n"
                           "      ud = (qd.z > -1e-4) ? uv : clamp((qd.xy / -qd.z) / uTan * 0.5 + 0.5, 0.0, 1.0);\n"
                           "    }\n"
                           "    sh += uW[k].y;\n"
                           "    if (uHasL != 0) L += uW[k].x * texture(uL[k], min(uv * uLs[k].xy, uLs[k].zw)).rgb;\n"
                           "    if (uHasD != 0 && uDustAll == 0) { vec3 t = texture(uD[k], min(ud * uDs[k].xy, uDs[k].zw)).rgb; D *= (uDustAll != 0 || uW[k].x > 0.999) ? t : pow(max(t, vec3(1e-30)), vec3(uW[k].x)); }\n"
                           "    if (k < uSolo) break;\n"
                           "  }\n"
                           "  float f = 1.0 / max(sh, 1e-3);\n"
                           "  if (abs(f - 1.0) > 1e-3) { L *= f; if (uDustAll == 0) D = pow(max(D, vec3(1e-30)), vec3(f)); }\n"
                           "  oLight = vec4(uDustOnly != 0 ? D : L, 1.0); oDust = vec4(D, 1.0); }\n";
        const GLuint vs = glCreateShader(GL_VERTEX_SHADER), fs = glCreateShader(GL_FRAGMENT_SHADER);
        glShaderSource(vs, 1, &vsrc, nullptr); glCompileShader(vs);
        glShaderSource(fs, 1, &fsrc, nullptr); glCompileShader(fs);
        th.prog = glCreateProgram(); glAttachShader(th.prog, vs); glAttachShader(th.prog, fs); glLinkProgram(th.prog);
        glDeleteShader(vs); glDeleteShader(fs);
        GLint ok = 0; glGetProgramiv(th.prog, GL_LINK_STATUS, &ok);
        if (!ok) { char log[1024] = {0}; glGetProgramInfoLog(th.prog, 1023, nullptr, log); std::fprintf(stderr, "[soft turns] ERROR: the lay shader did not link: %s\n", log); }
      }
      inLow = false;
      if (toScene) {
        glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prevFbo);
        glViewport(prevVp[0], prevVp[1], prevVp[2], prevVp[3]);
      } else {
        // The dust of every share as one picture (the shared dust picture):
        // what the star points over the dust, and the bulge's glow, read.
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, lr.fbo);
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, into ? into : lr.dust, 0);
        glViewport(0, 0, into ? iw : lw, into ? ih : lh);
        glDisable(GL_BLEND);
      }
      const GLboolean hadDepth = glIsEnabled(GL_DEPTH_TEST);
      glDisable(GL_DEPTH_TEST);
      glUseProgram(th.prog);
      glUniform1i(glGetUniformLocation(th.prog, "uDustOnly"), (toScene || (into && !withDust)) ? 0 : 1);
      auto usable = [&](int k) { return (kindL != 1 || th.okL[k]) && (kindL != 2 || th.okO[k]) && (!withDust || th.okD[k]); };
      int   order[kLayMax], cnt = 0, have = 0;
      float wgt[kLayMax * 2];
      const float part = 1.0f / (float)th.n;
      // A run's first picture holds every sprite. Until each share of the
      // run has been drawn it is shown ALONE, moved to this frame's view like
      // any kept picture, and the shares only where it does not reach (a
      // strip turned into view). It used to be mixed with the shares drawn so
      // far (one share and three quarters of it, two and a half...), which
      // counts those shares' sprites twice over: right in sum, but their glow
      // lobes stood 2.3 times as bright as their neighbours and their dust
      // puffs as deep, for as many frames as there are turns, and then every
      // sprite was equal again. That was the flicker on moving off after a
      // stop, and at each change in the number of turns.
      // The fade. A share drawn again used to replace its last picture at
      // once: where that picture, by then as many frames old as there are
      // turns, had been laid a little out of place, the share jumped back to
      // where it belongs, every share in its turn. That is glow and dust
      // that tremble while the camera moves. Now a new picture comes in
      // over as many frames as there are turns while the one before it goes
      // out, so a share glides from where it was laid to where it belongs.
      // For a run's first turns the picture going out is the run's first
      // picture, which holds every share. Light is mixed as it is, dust by
      // its depth. Each share's pictures count for one share between them,
      // so no sprite is counted twice. TURN_FADE=0 / Fade Turns = off.
      // (Until every share of a run has been drawn once its first picture
      // is shown alone, as before. Then the shares come in TOGETHER, by one
      // weight, while it goes out: it holds every share and cannot be
      // divided among them, and mixed with some shares more than others it
      // made their sprites stand out, which is the grain this was to end.)
      const bool fade = gSoftFade && !th.full && gSoftTurnFrame >= th.start + (long)th.n;
      bool solo = false;
      if (fade) {
        const float g = usable(kTurnFull) ? std::clamp((float)(gSoftTurnFrame - th.start - (long)th.n + 1) / (float)th.n, 0.0f, 1.0f) : 1.0f;
        float left = 0.0f;
        for (int j = 0; j < th.n; ++j) {
          const int k = (th.slot + th.n - j) % th.n;           // this frame's share first: it is laid as it is
          if (j > 0 && !usable(k)) { left += 1.0f; continue; }
          const int   ko = kTurnMax + 1 + k;
          const bool  two = usable(ko);
          const float w = two ? std::clamp((float)(gSoftTurnFrame - th.born[k] + 1) / (float)th.n, 0.0f, 1.0f) : 1.0f;
          order[cnt] = k; wgt[cnt * 2] = g * w; wgt[cnt * 2 + 1] = g * w * part; ++cnt;
          if (two && w < 0.999f) { order[cnt] = ko; wgt[cnt * 2] = g * (1.0f - w); wgt[cnt * 2 + 1] = g * (1.0f - w) * part; ++cnt; }
        }
        const float wF = (1.0f - g) + g * left * part;
        if (wF > 1e-3f && usable(kTurnFull)) { order[cnt] = kTurnFull; wgt[cnt * 2] = wF; wgt[cnt * 2 + 1] = wF; ++cnt; }
      } else {
      if (!th.full && usable(kTurnFull)) {
        have = 1;
        for (int k = 0; k < th.n; ++k) if (k != th.slot && usable(k)) ++have;
        if (have < th.n) { order[cnt] = kTurnFull; wgt[cnt * 2] = 1.0f; wgt[cnt * 2 + 1] = 1.0f; ++cnt; solo = true; }
      }
      order[cnt] = th.slot; wgt[cnt * 2] = 1.0f; wgt[cnt * 2 + 1] = th.full ? 1.0f : part; ++cnt;
      if (!th.full) {
        have = 1;
        for (int k = 0; k < th.n; ++k)
          if (k != th.slot && usable(k)) { order[cnt] = k; wgt[cnt * 2] = 1.0f; wgt[cnt * 2 + 1] = part; ++cnt; ++have; }
        if (!solo && have < th.n && usable(kTurnFull)) {      // (dust drawn whole every frame: the old mix)
          const float rest = (float)(th.n - have) * part;
          order[cnt] = kTurnFull; wgt[cnt * 2] = rest; wgt[cnt * 2 + 1] = rest; ++cnt;
        }
      }
      }
      // (a first picture taken from the sky picture's tiles was made where
      // the camera stood still, not where it is now: it is moved as well)
      const bool shiftFirst = into || solo || (th.full && gSkySeed);
      float M[kLayMax * 9], Ls[kLayMax * 4], Ds[kLayMax * 4];
      float TL[kLayMax * 3] = {}, TD[kLayMax * 3] = {};
      float PL[kLayMax * 4] = {};            // dust: each share's sheet as a plane (0 = none: the distances by part of the view)
      GLint uL[kLayMax], uD[kLayMax];
      for (int c = 0; c < kLayMax; ++c) { uL[c] = 20; uD[c] = 36; }
      const double* Rn = gViewRotD;
      // A kept share was drawn from where the camera was then. Turning it to
      // this frame's view is exact; where the camera has since MOVED it is
      // shifted as if all of the cloud's glow sat at one distance and all of
      // its dust at another (below). One distance cannot be right for near
      // and far at once: what is nearer than it still trails a little, what
      // is further leads. Without the shift every share stood still for as
      // many frames as there are turns and then jumped, and dust slid against
      // the star points. TURN_SHIFT=0 = turned only, as before;
      // TURN_DEPTH_L / TURN_DEPTH_D scale the two distances.
      static const bool  shiftOn = []{ const char* e = std::getenv("TURN_SHIFT"); return !e || std::atoi(e) != 0; }();
      static const float depthKL = []{ const char* e = std::getenv("TURN_DEPTH_L"); return e ? (float)std::atof(e) : 1.0f; }();
      static const float depthKD = []{ const char* e = std::getenv("TURN_DEPTH_D"); return e ? (float)std::atof(e) : 1.0f; }();
      if (shiftOn) turnDepths();
      for (int c = 0; c < cnt; ++c) {
        const int k = order[c];
        const double* Rk = th.rot[k];
        for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j)
          M[c * 9 + i * 3 + j] = (float)(Rk[i * 3] * Rn[j * 3] + Rk[i * 3 + 1] * Rn[j * 3 + 1] + Rk[i * 3 + 2] * Rn[j * 3 + 2]);
        if (shiftOn && (c > 0 || shiftFirst) && th.depthL > 0.0 && th.depthD > 0.0) {
          // camera now minus camera then (each part differenced first), in that share's view axes
          double dlt[3];
          for (int i = 0; i < 3; ++i) dlt[i] = (gCamAnchor[i] - th.posA[k][i]) - (cameraTranslate[i] - th.posT[k][i]);
          for (int i = 0; i < 3; ++i) {
            const double v = Rk[i * 3] * dlt[0] + Rk[i * 3 + 1] * dlt[1] + Rk[i * 3 + 2] * dlt[2];
            TL[c * 3 + i] = (float)(v / (th.depthL * (double)depthKL));
            TD[c * 3 + i] = (float)(v / (th.depthD * (double)depthKD));
          }
          // Dust: this share's sheet, as a plane in this frame's view. One
          // over the distance along a line of sight is (normal . line) over
          // the plane's offset; where the line misses the plane, or meets it
          // past the cloud, the cloud's far side.
          if (th.plOn && th.depthOwner == this) {
            const int    ks = (k > kTurnMax) ? k - kTurnMax - 1 : k;                  // (the picture before a share's last is of the same sheet)
            const double hk = (ks < th.shParts) ? th.shH[ks] : th.shH[kTurnFull];
            const double ck = th.plO + hk, sc = th.depthD * (double)depthKD;
            if (std::fabs(ck) > 0.1 * (double)dustScaleH && th.dFar > 0.0) {
              for (int i = 0; i < 3; ++i) PL[c * 4 + i] = (float)(th.plN[i] * sc / ck);
              PL[c * 4 + 3] = (float)(sc / th.dFar);
            }
          }
        }
        const float* sl = (kindL == 2) ? th.sO[k] : th.sL[k];
        const int* al = (kindL == 2) ? th.aO[k] : th.aL[k];
        const float aw = (float)std::max(al[0], 1), ah = (float)std::max(al[1], 1);
        const float dw = (float)std::max(th.aD[k][0], 1), dh = (float)std::max(th.aD[k][1], 1);
        Ls[c * 4] = sl[0] / aw; Ls[c * 4 + 1] = sl[1] / ah; Ls[c * 4 + 2] = (sl[0] - 0.5f) / aw; Ls[c * 4 + 3] = (sl[1] - 0.5f) / ah;
        Ds[c * 4] = th.sD[k][0] / dw; Ds[c * 4 + 1] = th.sD[k][1] / dh; Ds[c * 4 + 2] = (th.sD[k][0] - 0.5f) / dw; Ds[c * 4 + 3] = (th.sD[k][1] - 0.5f) / dh;
        uL[c] = 20 + c; uD[c] = 36 + c;
        if (kindL != 0) { glActiveTexture(GL_TEXTURE20 + c); glBindTexture(GL_TEXTURE_2D, kindL == 2 ? th.over[k] : th.light[k]); }
        if (withDust)   { glActiveTexture(GL_TEXTURE0 + 36 + c); glBindTexture(GL_TEXTURE_2D, th.dust[k]); }
      }
      glActiveTexture(GL_TEXTURE0);
      glUniform1iv(glGetUniformLocation(th.prog, "uL"), kLayMax, uL);
      glUniform1iv(glGetUniformLocation(th.prog, "uD"), kLayMax, uD);
      glUniform1i(glGetUniformLocation(th.prog, "uCount"), cnt);
      glUniform1i(glGetUniformLocation(th.prog, "uHasL"), kindL != 0 ? 1 : 0);
      glUniform1i(glGetUniformLocation(th.prog, "uHasD"), withDust ? 1 : 0);
      glUniformMatrix3fv(glGetUniformLocation(th.prog, "uM"), cnt, GL_TRUE, M);
      {
        if (!th.mapTex) {
          glGenTextures(1, &th.mapTex);
          glActiveTexture(GL_TEXTURE0 + 34); glBindTexture(GL_TEXTURE_2D, th.mapTex);
          for (int i = 0; i < (TurnHist::GW + 2) * (TurnHist::GH + 2) * 2; ++i) if (th.mapB[i] == 0.0f) th.mapB[i] = 1.0f;
          glTexImage2D(GL_TEXTURE_2D, 0, GL_RG32F, TurnHist::GW + 2, TurnHist::GH + 2, 0, GL_RG, GL_FLOAT, th.mapB);
          glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
          glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
          th.mapDirty = false;
        }
        glActiveTexture(GL_TEXTURE0 + 34); glBindTexture(GL_TEXTURE_2D, th.mapTex);
        if (th.mapDirty) { glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, TurnHist::GW + 2, TurnHist::GH + 2, GL_RG, GL_FLOAT, th.mapB); th.mapDirty = false; }
        glUniform1i(glGetUniformLocation(th.prog, "uNear"), 34);
        glActiveTexture(GL_TEXTURE0);
      }
      // (dust: this frame's picture is all of it. Putting a run together
      // again, the newest picture is the last frame's, and is moved to this
      // frame's view as the older ones are.)
      glUniform1i(glGetUniformLocation(th.prog, "uDustAll"), gSoftDustFresh ? 1 : 0);
      if (gSoftDustFresh && withDust) {            // dust drawn whole every frame: this frame's own picture, as it is
        const float dw = (float)std::max(th.aD[th.slot][0], 1), dh = (float)std::max(th.aD[th.slot][1], 1);
        glActiveTexture(GL_TEXTURE0 + 35); glBindTexture(GL_TEXTURE_2D, th.dust[th.slot]); glActiveTexture(GL_TEXTURE0);
        glUniform1i(glGetUniformLocation(th.prog, "uDF"), 35);
        glUniform4f(glGetUniformLocation(th.prog, "uDFs"), th.sD[th.slot][0] / dw, th.sD[th.slot][1] / dh, (th.sD[th.slot][0] - 0.5f) / dw, (th.sD[th.slot][1] - 0.5f) / dh);
      }
      glUniform1i(glGetUniformLocation(th.prog, "uShift0"), shiftFirst ? 1 : 0);
      glUniform1i(glGetUniformLocation(th.prog, "uSolo"), solo ? 1 : 0);
      glUniform3fv(glGetUniformLocation(th.prog, "uTL"), cnt, TL);
      glUniform3fv(glGetUniformLocation(th.prog, "uTD"), cnt, TD);
      glUniform4fv(glGetUniformLocation(th.prog, "uPl"), cnt, PL);
      glUniform4fv(glGetUniformLocation(th.prog, "uLs"), cnt, Ls);
      glUniform4fv(glGetUniformLocation(th.prog, "uDs"), cnt, Ds);
      glUniform2fv(glGetUniformLocation(th.prog, "uW"), cnt, wgt);
      glUniform2f(glGetUniformLocation(th.prog, "uTan"), (float)(th.tanV * th.aspect), (float)th.tanV);
      glBlendFunc(GL_ONE, GL_SRC1_COLOR);
      glBindVertexArray(lr.vao);
      glDrawArrays(GL_TRIANGLES, 0, 3);
      glBindVertexArray(vao);
      glUseProgram(program);
      if (hadDepth) glEnable(GL_DEPTH_TEST);
      if (!toScene) { glEnable(GL_BLEND); if (!into) turnJoined = true; return; }
      glUniform1f(ulocCached(program, "uCinePixelScale"), cinePixelScale);
      glUniform1f(ulocCached(program, "uViewportH"), (float)fbHeight);
      glUniform1f(ulocCached(program, "uFwScale"), 1.0f); glUniform1f(ulocCached(program, "uCoreFloor"), 1.0f); glUniform2f(ulocCached(program, "uSoftAA"), 0.0f, 0.0f);
    };
    if (turnRegroup > 0) {
      static GLuint tmp[3] = {};
      static int    tmpA[3][2] = {};
      const int s0 = th.slot;
      bool got[3] = {false, false, false};
      int  gw[3] = {}, gh[3] = {};
      for (int kind = 0; kind < 3 && lr.fbo; ++kind) {
        const bool   okk = (kind == 0) ? th.okL[s0] : (kind == 1) ? th.okO[s0] : th.okD[s0];
        const float* sz  = (kind == 0) ? th.sL[s0]  : (kind == 1) ? th.sO[s0]  : th.sD[s0];
        const int w = (int)sz[0], h = (int)sz[1];
        if (!okk || w < 1 || h < 1) continue;
        if (!tmp[kind] || w > tmpA[kind][0] || h > tmpA[kind][1]) {
          if ((long)lr.W * lr.H <= 1400L * 800L) {           // (at full size from the first, as the turns' own are)
            tmpA[kind][0] = std::max(tmpA[kind][0], kind == 2 ? lr.W : lr.AW); tmpA[kind][1] = std::max(tmpA[kind][1], kind == 2 ? lr.H : lr.AH);
          }
          tmpA[kind][0] = std::max(tmpA[kind][0], w + w / 4); tmpA[kind][1] = std::max(tmpA[kind][1], h + h / 4);
          if (!tmp[kind]) glGenTextures(1, &tmp[kind]);
          glBindTexture(GL_TEXTURE_2D, tmp[kind]);
          glTexImage2D(GL_TEXTURE_2D, 0, kind == 2 ? GL_RGBA16F : kLightFmt, tmpA[kind][0], tmpA[kind][1], 0, GL_RGBA, GL_FLOAT, nullptr);
          glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
          glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
          glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
          glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
          glBindTexture(GL_TEXTURE_2D, 0);
        }
        layTurn(kind == 0 ? 1 : kind == 1 ? 2 : 0, kind == 2, false, tmp[kind], w, h);
        got[kind] = true; gw[kind] = w; gh[kind] = h;
      }
      glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prevFbo);
      glViewport(prevVp[0], prevVp[1], prevVp[2], prevVp[3]);
      for (int k = 0; k < kTurnSlots; ++k) th.okL[k] = th.okO[k] = th.okD[k] = false;
      for (int kind = 0; kind < 3; ++kind) {
        if (!got[kind]) continue;
        GLuint& tt = (kind == 0) ? th.light[kTurnFull] : (kind == 1) ? th.over[kTurnFull] : th.dust[kTurnFull];
        int*    al = (kind == 0) ? th.aL[kTurnFull]    : (kind == 1) ? th.aO[kTurnFull]   : th.aD[kTurnFull];
        float*  sz = (kind == 0) ? th.sL[kTurnFull]    : (kind == 1) ? th.sO[kTurnFull]   : th.sD[kTurnFull];
        std::swap(tt, tmp[kind]); std::swap(al[0], tmpA[kind][0]); std::swap(al[1], tmpA[kind][1]);
        sz[0] = (float)gw[kind]; sz[1] = (float)gh[kind];
        ((kind == 0) ? th.okL : (kind == 1) ? th.okO : th.okD)[kTurnFull] = true;
      }
      // This frame shows that picture and draws no share of the new run (the
      // first comes next frame): putting it together and a larger share of
      // the sprites in one frame was a frame too long.
      th.n = turnRegroup; th.start = gSoftTurnFrame; th.full = true; th.slot = kTurnFull; th.step = 1;
      sheetSetup(th.n);
      th.rest = true; turnRest = true;
      for (int i = 0; i < 9; ++i) th.rot[kTurnFull][i] = gViewRotD[i];
      for (int i = 0; i < 3; ++i) { th.posA[kTurnFull][i] = gCamAnchor[i]; th.posT[kTurnFull][i] = cameraTranslate[i]; }
    }
    // Back to the scene, and lay the small picture over it: added for light,
    // multiplied for dust.
    // The layer just begun, from the sky picture in place of its sprites.
    auto skyFill = [&](int layer) {
      if (gSkyFill) gSkyFill(layer, lw, lh);
      glUseProgram(program);
      glBindVertexArray(vao);
      glEnable(GL_BLEND);
    };
    auto lowEnd = [&](bool dustTarget, int layer) {
      const SoftTimeScope softTimed(timeSoft);
      if (turnOn && layer <= 1) { if (dustTarget) layTurn(0, true, false); layTurn(dustTarget ? 0 : 1, dustTarget, true); return; }
      PassProbe pp(dustTarget ? "lay dust over scene" : "lay light over scene");
      if (sky == 1) {
        glBindFramebuffer(GL_READ_FRAMEBUFFER, lr.fbo);
        if (gSkyStore) gSkyStore(layer, lw, lh);
        inLow = false;
        glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prevFbo);
        glViewport(prevVp[0], prevVp[1], prevVp[2], prevVp[3]);
        glUniform1f(ulocCached(program, "uCinePixelScale"), cinePixelScale);
        glUniform1f(ulocCached(program, "uViewportH"), (float)fbHeight);
        glUniform1f(ulocCached(program, "uFwScale"), 1.0f); glUniform1f(ulocCached(program, "uCoreFloor"), 1.0f); glUniform2f(ulocCached(program, "uSoftAA"), 0.0f, 0.0f);
        return;
      }
      inLow = false;
      glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prevFbo);
      glViewport(prevVp[0], prevVp[1], prevVp[2], prevVp[3]);
      const GLboolean hadDepth = glIsEnabled(GL_DEPTH_TEST);
      glDisable(GL_DEPTH_TEST);
      glUseProgram(lr.prog);
      glActiveTexture(GL_TEXTURE10);
      glBindTexture(GL_TEXTURE_2D, dustTarget ? tDust : tLight);
      glActiveTexture(GL_TEXTURE0);
      glUniform1i(glGetUniformLocation(lr.prog, "uTex"), 10);
      const float texW = (float)(dustTarget ? lr.W : lr.AW), texH = (float)(dustTarget ? lr.H : lr.AH);
      glUniform2f(glGetUniformLocation(lr.prog, "uScale"), (float)lw / texW, (float)lh / texH);
      glUniform2f(glGetUniformLocation(lr.prog, "uMax"), ((float)lw - 0.5f) / texW, ((float)lh - 0.5f) / texH);
      // The bulge's glow over the dust used to be added to the scene a sprite
      // at a time, and the scene's 16-bit floats dropped the faint part of
      // each over a middle already bright. Added up apart first, none is
      // dropped, so it is laid on a little weaker to come out as it did.
      static const float bulgeGain = []{ const char* e = std::getenv("BULGE_PYR_GAIN"); return e ? (float)std::atof(e) : 1.0f; }();
      glUniform1f(glGetUniformLocation(lr.prog, "uGain"), layer == 3 ? bulgeGain : 1.0f);
      if (dustTarget) glBlendFunc(GL_ZERO, GL_SRC_COLOR); else glBlendFunc(GL_ONE, GL_ONE);
      glBindVertexArray(lr.vao);
      glDrawArrays(GL_TRIANGLES, 0, 3);
      glBindVertexArray(vao);
      glUseProgram(program);
      if (hadDepth) glEnable(GL_DEPTH_TEST);
      glUniform1f(ulocCached(program, "uCinePixelScale"), cinePixelScale);
      glUniform1f(ulocCached(program, "uViewportH"), (float)fbHeight);
      glUniform1f(ulocCached(program, "uFwScale"), 1.0f); glUniform1f(ulocCached(program, "uCoreFloor"), 1.0f); glUniform2f(ulocCached(program, "uSoftAA"), 0.0f, 0.0f);
    };

    // The dust picture and the light drawn over it, laid on the scene in one
    // step: scene = scene x dust + light (two outputs, blended as one).
    auto lowEndBoth = [&](int dlw, int dlh) {
      const SoftTimeScope softTimed(timeSoft);
      inLow = false;
      if (turnOn) { layTurn(2, true, true); return; }
      PassProbe pp("lay dust + light over scene");
      if (!lr.prog2) {
        const char* vsrc = "#version 460 core\nout vec2 vUV;\nvoid main(){ vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2); vUV = p; gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0); }\n";
        const char* fsrc = "#version 460 core\nin vec2 vUV;\nlayout(location = 0, index = 0) out vec4 oLight;\nlayout(location = 0, index = 1) out vec4 oDust;\n"
                           "uniform sampler2D uTex;\nuniform sampler2D uTexD;\nuniform vec2 uScale;\nuniform vec2 uMax;\nuniform vec2 uScaleD;\nuniform vec2 uMaxD;\n"
                           "void main(){ oLight = vec4(texture(uTex, min(vUV * uScale, uMax)).rgb, 1.0); oDust = vec4(texture(uTexD, min(vUV * uScaleD, uMaxD)).rgb, 1.0); }\n";
        const GLuint vs = glCreateShader(GL_VERTEX_SHADER), fs = glCreateShader(GL_FRAGMENT_SHADER);
        glShaderSource(vs, 1, &vsrc, nullptr); glCompileShader(vs);
        glShaderSource(fs, 1, &fsrc, nullptr); glCompileShader(fs);
        lr.prog2 = glCreateProgram(); glAttachShader(lr.prog2, vs); glAttachShader(lr.prog2, fs); glLinkProgram(lr.prog2);
        glDeleteShader(vs); glDeleteShader(fs);
        GLint ok = 0; glGetProgramiv(lr.prog2, GL_LINK_STATUS, &ok);
        if (!ok) std::fprintf(stderr, "[cloud layers] ERROR: the two-layer shader did not link\n");
      }
      glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prevFbo);
      glViewport(prevVp[0], prevVp[1], prevVp[2], prevVp[3]);
      const GLboolean hadDepth = glIsEnabled(GL_DEPTH_TEST);
      glDisable(GL_DEPTH_TEST);
      glUseProgram(lr.prog2);
      glActiveTexture(GL_TEXTURE10);
      glBindTexture(GL_TEXTURE_2D, tLight);
      glActiveTexture(GL_TEXTURE11);
      glBindTexture(GL_TEXTURE_2D, tDust);
      glActiveTexture(GL_TEXTURE0);
      glUniform1i(glGetUniformLocation(lr.prog2, "uTex"), 10);
      glUniform1i(glGetUniformLocation(lr.prog2, "uTexD"), 11);
      glUniform2f(glGetUniformLocation(lr.prog2, "uScale"), (float)lw / (float)lr.AW, (float)lh / (float)lr.AH);
      glUniform2f(glGetUniformLocation(lr.prog2, "uMax"), ((float)lw - 0.5f) / (float)lr.AW, ((float)lh - 0.5f) / (float)lr.AH);
      glUniform2f(glGetUniformLocation(lr.prog2, "uScaleD"), (float)dlw / (float)lr.W, (float)dlh / (float)lr.H);
      glUniform2f(glGetUniformLocation(lr.prog2, "uMaxD"), ((float)dlw - 0.5f) / (float)lr.W, ((float)dlh - 0.5f) / (float)lr.H);
      glBlendFunc(GL_ONE, GL_SRC1_COLOR);
      glBindVertexArray(lr.vao);
      glDrawArrays(GL_TRIANGLES, 0, 3);
      glBindVertexArray(vao);
      glUseProgram(program);
      if (hadDepth) glEnable(GL_DEPTH_TEST);
      glUniform1f(ulocCached(program, "uCinePixelScale"), cinePixelScale);
      glUniform1f(ulocCached(program, "uViewportH"), (float)fbHeight);
      glUniform1f(ulocCached(program, "uFwScale"), 1.0f); glUniform1f(ulocCached(program, "uCoreFloor"), 1.0f); glUniform2f(ulocCached(program, "uSoftAA"), 0.0f, 0.0f);
    };

    // The points of a soft pass. With a lens up, long bent images are left
    // out of the point draw and drawn after it as strips along their arcs
    // (cloudVert, uArcStage): the same pixels come out, without the nine in
    // ten of each sprite's square that used to be asked and thrown away.
    // ARC_STRIPS=0 = every sprite a point, as before.
    static const bool arcEnv = []{ const char* e = std::getenv("ARC_STRIPS"); return !e || std::atoi(e) != 0; }();
    const GLint arcStageLoc = ulocCached(program, "uArcStage");
    const bool  arcOn = arcEnv && gLfCount > 0 && sArcStride > 0 && arcStageLoc >= 0 && !isStarfield;
    const GLint turnLoc   = ulocCached(program, "uTurn");
    // One share of the sprites is drawn through a list of just those, so the
    // others cost nothing: left to the vertex shader to throw out one by one
    // (uTurn, every parts-th), the five in six not drawn at six turns still
    // cost a millisecond a frame by a black hole. The lists deal the sprites
    // out at random, the same way every time: particles are not in a random
    // order (the black hole scene's cloud repeats every five), and with every
    // fifth in one share, one frame in five was 4 ms longer than the rest.
    // TURN_INDEX=0 = every vertex goes through the shader, every parts-th.
    static const bool turnIdxEnv = []{ const char* e = std::getenv("TURN_INDEX"); return !e || std::atoi(e) != 0; }();
    struct ShareList { GLuint buf = 0; int parts = 0, n = 0; long used = 0; const void* owner = nullptr; long gen = 0; int off[kTurnMax + 1] = {}, cnt[kTurnMax + 1] = {}; };
    static ShareList shareLists[16];
    static long shareClock = 0;
    int sharePartsNow = 1, sharePartNow = 0;
    bool shareSheets = false;                   // this draw is a share of a cloud dealt in sheets
    auto drawSoftVerts = [&](GLsizei n) {
      if (sharePartsNow <= 1 || !turnIdxEnv || n <= 0) { glDrawArrays(GL_POINTS, 0, n); return; }
      ShareList* sl = nullptr;
      const void* own = shareSheets ? (const void*)this : nullptr;
      const long  gen = shareSheets ? th.shGen : 0;
      for (ShareList& c : shareLists) if (c.buf && c.parts == sharePartsNow && c.n == (int)n && c.owner == own && c.gen == gen) { sl = &c; break; }
      if (!sl && own) {
        // a cloud dealt in sheets: each share is the particles of its sheet, in the order they are stored in
        sl = &shareLists[0];
        for (ShareList& c : shareLists) if (c.used < sl->used) sl = &c;
        if (!sl->buf) glGenBuffers(1, &sl->buf);
        std::vector<GLuint> idx; idx.reserve((size_t)n);
        for (int t = 0; t < sharePartsNow; ++t) {
          sl->off[t] = (int)idx.size();
          for (int i = 0; i < (int)n; ++i) {
            const int k = ((size_t)i < th.shOf.size()) ? (int)(th.shOf[(size_t)i] & 127u) : i % sharePartsNow;
            if (k == t) idx.push_back((GLuint)i);
          }
          sl->cnt[t] = (int)idx.size() - sl->off[t];
        }
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, sl->buf);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(idx.size() * sizeof(GLuint)), idx.data(), GL_STATIC_DRAW);
        sl->parts = sharePartsNow; sl->n = (int)n; sl->owner = own; sl->gen = gen;
      }
      if (sl && own) {
        sl->used = ++shareClock;
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, sl->buf);
        if (sl->cnt[sharePartNow] > 0) glDrawElements(GL_POINTS, sl->cnt[sharePartNow], GL_UNSIGNED_INT, (const void*)((long)sl->off[sharePartNow] * (long)sizeof(GLuint)));
        return;
      }
      if (!sl) {
        sl = &shareLists[0];
        for (ShareList& c : shareLists) if (c.used < sl->used) sl = &c;
        if (!sl->buf) glGenBuffers(1, &sl->buf);
        sl->owner = nullptr; sl->gen = 0;
        std::vector<GLuint> perm((size_t)n), idx; idx.reserve((size_t)n);
        for (int i = 0; i < (int)n; ++i) perm[(size_t)i] = (GLuint)i;
        uint32_t rs = 0x9E3779B9u;
        for (int i = (int)n - 1; i > 0; --i) {
          rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5;
          std::swap(perm[(size_t)i], perm[(size_t)(rs % (uint32_t)(i + 1))]);
        }
        for (int t = 0; t < sharePartsNow; ++t) {
          const size_t at = idx.size();
          for (int i = t; i < (int)n; i += sharePartsNow) idx.push_back(perm[(size_t)i]);
          std::sort(idx.begin() + (std::ptrdiff_t)at, idx.end());      // in the order they are stored in
        }
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, sl->buf);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(idx.size() * sizeof(GLuint)), idx.data(), GL_STATIC_DRAW);
        sl->parts = sharePartsNow; sl->n = (int)n;
      }
      sl->used = ++shareClock;
      // share t holds the indices t, t + parts, ...: (n - t + parts - 1) / parts of them
      long first = 0;
      for (int t = 0; t < sharePartNow; ++t) first += ((long)n - t + sharePartsNow - 1) / sharePartsNow;
      const GLsizei cnt = (GLsizei)(((long)n - sharePartNow + sharePartsNow - 1) / sharePartsNow);
      glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, sl->buf);
      if (cnt > 0) glDrawElements(GL_POINTS, cnt, GL_UNSIGNED_INT, (const void*)(first * (long)sizeof(GLuint)));
    };
    auto softPointsAll = [&](GLsizei n) {
      if (!arcOn || n <= 0) { drawSoftVerts(n); return; }
      if (!sArcBuf) glGenBuffers(1, &sArcBuf);
      glBindBuffer(GL_SHADER_STORAGE_BUFFER, sArcBuf);
      if (sArcBufCap < (size_t)n) {
        sArcBufCap = (size_t)n + (size_t)n / 4;
        glBufferData(GL_SHADER_STORAGE_BUFFER, (GLsizeiptr)(16 + sArcBufCap * (size_t)sArcStride * sizeof(float)), nullptr, GL_DYNAMIC_COPY);
      }
      const GLuint cmd[4] = {2 * (16 + 1), 0, 0, 0};       // vertices of one strip (ARC_RAYS in cloudVert), strips: counted by the shader
      glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(cmd), cmd);
      glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 10, sArcBuf);
      glUniform1i(ulocCached(program, "uArcCap"), (GLint)sArcBufCap);
      static const float arcMin = []{ const char* e = std::getenv("ARC_MIN"); return e ? (float)std::atof(e) : 600.0f; }();
      glUniform1f(ulocCached(program, "uArcMinPx"), arcMin);
      glUniform1i(arcStageLoc, 1);
      drawSoftVerts(n);
      glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_COMMAND_BARRIER_BIT);
      GLint vp[4]; glGetIntegerv(GL_VIEWPORT, vp);
      glUniform2f(ulocCached(program, "uArcVp"), (float)vp[2], (float)vp[3]);
      glUniform1i(arcStageLoc, 2);
      glBindBuffer(GL_DRAW_INDIRECT_BUFFER, sArcBuf);
      for (int i = 0; i < 8; ++i) glEnable(GL_CLIP_DISTANCE0 + i);
      glDrawArraysIndirect(GL_TRIANGLE_STRIP, nullptr);
      for (int i = 0; i < 8; ++i) glDisable(GL_CLIP_DISTANCE0 + i);
      glBindBuffer(GL_DRAW_INDIRECT_BUFFER, 0);
      glUniform1i(arcStageLoc, 0);
    };
    auto softPoints = [&](GLsizei n) {
      if (turnRest && inLow) return;
      const bool part = turnOn && inLow && !th.full && turnLoc >= 0 && !(gSoftDustFresh && lowIsDust);
      const bool tile = skyBake && inLow && gSkyParts > 1 && turnLoc >= 0;     // a sky tile made over several frames
      if (part)      { if (!turnIdxEnv) glUniform2i(turnLoc, th.n, th.slot); sharePartsNow = th.n; sharePartNow = th.slot;
                       shareSheets = turnIdxEnv && th.shOn && th.shOwner == this && th.shParts == th.n && th.slot < th.n; }
      else if (tile) { if (!turnIdxEnv) glUniform2i(turnLoc, gSkyParts, gSkyPart); sharePartsNow = gSkyParts; sharePartNow = gSkyPart; }
      softPointsAll(n);
      sharePartsNow = 1; sharePartNow = 0; shareSheets = false;
      if (part || tile) glUniform2i(turnLoc, 1, 0);
    };

    // Draw glow lobes into the pyramid (call between lowBegin(false) and
    // lowEnd), then add the copies back up into the light picture.
    auto pyrDraw = [&](const std::function<void()>& draws) {
      if (turnRest && inLow) return;
      const bool on = low && pyrLevels > 0;
      if (!on) { draws(); return; }
      glViewport(0, 0, lr.AW, lr.AH);
      float rects[64];
      for (int k = 0; k < pyrLevels; ++k) {
        const PyrRect& b = pyrB[k]; const PyrRect& f = pyrF[k];
        float* r = rects + k * 8;
        r[0] = b.x; r[1] = b.y; r[2] = b.w; r[3] = b.h; r[4] = f.x; r[5] = f.y; r[6] = f.w; r[7] = f.h;
      }
      glUniform4fv(ulocCached(program, "uPyrRect"), pyrLevels * 2, rects);
      glUniform4f(ulocCached(program, "uPyrBase"), (float)lw, (float)lh, (float)lr.AW, (float)lr.AH);
      glActiveTexture(GL_TEXTURE12);
      glBindTexture(GL_TEXTURE_2D, lr.depth);
      glActiveTexture(GL_TEXTURE0);
      glUniform1i(ulocCached(program, "uPyrDepth"), 12);
      // While the camera moves and the soft layers are drawn smaller, a lobe
      // may also be fewer pixels wide in its copy of the picture (down to
      // three in place of four): making the picture smaller does not by
      // itself make the glow cheaper, each lobe is a set number of pixels.
      static const float pyrMove = []{ const char* e = std::getenv("GLOW_PYR_MOVE"); return e ? (float)std::atof(e) : 0.72f; }();
      glUniform2f(ulocCached(program, "uPyr"), pyrS * std::max(pyrMove, 0.5f + 0.5f * softML), (float)pyrLevels);
      draws();
      glUniform2f(ulocCached(program, "uPyr"), 0.0f, 0.0f);
      // Add them up: each copy doubled onto the next larger, the last onto
      // the light picture itself.
      if (!lr.upProg) {
        const char* vsrc = "#version 460 core\nvoid main(){ vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2); gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0); }\n";
        const char* fsrc = "#version 460 core\nout vec4 FragColor;\nuniform sampler2D uTex;\nuniform sampler2D uDepth;\nuniform vec4 uSrcB;\nuniform vec4 uSrcF;\nuniform vec2 uDst;\nuniform vec2 uAtlas;\nuniform int uMask;\n"
                           "vec3 up(vec4 src){ vec2 p = clamp((gl_FragCoord.xy - uDst) * 0.5, vec2(0.5), src.zw - 0.5); return texture(uTex, (src.xy + p) / uAtlas).rgb; }\n"
                           "void main(){ vec3 b = up(uSrcB);\n"
                           "  if (uMask != 0) { if (texelFetch(uDepth, ivec2(gl_FragCoord.xy), 0).r > 0.0) b = vec3(0.0); b += up(uSrcF); }\n"
                           "  FragColor = vec4(b, 1.0); }\n";
        const GLuint vs = glCreateShader(GL_VERTEX_SHADER), fs = glCreateShader(GL_FRAGMENT_SHADER);
        glShaderSource(vs, 1, &vsrc, nullptr); glCompileShader(vs);
        glShaderSource(fs, 1, &fsrc, nullptr); glCompileShader(fs);
        lr.upProg = glCreateProgram(); glAttachShader(lr.upProg, vs); glAttachShader(lr.upProg, fs); glLinkProgram(lr.upProg);
        glDeleteShader(vs); glDeleteShader(fs);
        GLint ok = 0; glGetProgramiv(lr.upProg, GL_LINK_STATUS, &ok);
        if (!ok) std::fprintf(stderr, "[glow pyramid] ERROR: add-up shader did not link\n");
      }
      PassProbe ppUp("pyramid: add up");
      const GLboolean hadDepth = glIsEnabled(GL_DEPTH_TEST);
      glDisable(GL_DEPTH_TEST);
      glEnable(GL_SCISSOR_TEST);
      glUseProgram(lr.upProg);
      glActiveTexture(GL_TEXTURE10);
      glBindTexture(GL_TEXTURE_2D, tLight);
      glActiveTexture(GL_TEXTURE0);
      glUniform1i(glGetUniformLocation(lr.upProg, "uTex"), 10);
      glUniform1i(glGetUniformLocation(lr.upProg, "uDepth"), 12);
      glUniform2f(glGetUniformLocation(lr.upProg, "uAtlas"), (float)tAW, (float)tAH);
      const GLint lB = glGetUniformLocation(lr.upProg, "uSrcB"), lF = glGetUniformLocation(lr.upProg, "uSrcF"),
                  lD = glGetUniformLocation(lr.upProg, "uDst"),  lM = glGetUniformLocation(lr.upProg, "uMask");
      glBindVertexArray(lr.vao);
      glBlendFunc(GL_ONE, GL_ONE);
      auto step = [&](const PyrRect& src, const PyrRect& srcF, float dx, float dy, float dw, float dh, int mask) {
        glViewport((GLint)dx, (GLint)dy, (GLsizei)dw, (GLsizei)dh);
        glScissor((GLint)dx, (GLint)dy, (GLsizei)dw, (GLsizei)dh);
        glUniform4f(lB, src.x, src.y, src.w, src.h);
        glUniform4f(lF, srcF.x, srcF.y, srcF.w, srcF.h);
        glUniform2f(lD, dx, dy);
        glUniform1i(lM, mask);
        glTextureBarrier();
        glDrawArrays(GL_TRIANGLES, 0, 3);
      };
      for (int k = pyrLevels - 1; k >= 1; --k) {
        step(pyrB[k], pyrB[k], pyrB[k-1].x, pyrB[k-1].y, pyrB[k-1].w, pyrB[k-1].h, 0);
        step(pyrF[k], pyrF[k], pyrF[k-1].x, pyrF[k-1].y, pyrF[k-1].w, pyrF[k-1].h, 0);
      }
      step(pyrB[0], pyrF[0], 0.0f, 0.0f, (float)lw, (float)lh, 1);
      glDisable(GL_SCISSOR_TEST);
      glBindVertexArray(vao);
      glUseProgram(program);
      if (hadDepth) glEnable(GL_DEPTH_TEST);
      glViewport(0, 0, lw, lh);
    };
    // The light picture is the corner of a larger texture: what is drawn
    // into it whole (gas, a sky picture) is kept to its own corner.
    auto lightClip = [&](bool on) {
      if (!low || pyrLevels <= 0 || noFill) return;
      if (on) { glEnable(GL_SCISSOR_TEST); glScissor(0, 0, lw, lh); } else glDisable(GL_SCISSOR_TEST);
    };

    // 0. Where this cloud's dust lies on screen, for the star points drawn
    //    over it to read.
    //    A star cannot tell from its own place that a neighbour's dust covers
    //    it, and a point many times over white still shows through dust that
    //    passes a tenth of it. So the dust is drawn first, small and as plain
    //    density, and each star point dims by what it finds at its own spot
    //    (cloudVert, uDustMap): one lookup a star, nothing per pixel. Flat
    //    clouds only; a round one has no lanes for stars to hide in.
    static const float hideEnv = []{ const char* e = std::getenv("DUST_HIDE"); return e ? (float)std::atof(e) : 1.6f; }();
    // Only the points drawn OVER the dust need it (step 5): the ones under it
    // are darkened by the dust itself. So it is made in the dust phase.
    const bool dustMap = drawDust && frontSplit && !isStarfield && hideEnv > 0.0f && dustAxisQ < 0.85f;
    glUniform1i(ulocCached(program, "uDustMapOn"), 0);
    if (dustMap && !low && !skyBake) {
      static GLuint mapFbo = 0, mapTex = 0;
      static int    mapW = 0, mapH = 0;
      const int mw = std::max(1, fbWidth / 2), mh = std::max(1, fbHeight / 2);
      if (mw > mapW || mh > mapH || !mapFbo) {
        mapW = std::max(mapW, mw); mapH = std::max(mapH, mh);
        if (!mapFbo) glGenFramebuffers(1, &mapFbo);
        if (!mapTex) glGenTextures(1, &mapTex);
        glBindTexture(GL_TEXTURE_2D, mapTex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_R16F, mapW, mapH, 0, GL_RED, GL_FLOAT, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glBindTexture(GL_TEXTURE_2D, 0);
      }
      glBindFramebuffer(GL_FRAMEBUFFER, mapFbo);
      glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, mapTex, 0);
      glViewport(0, 0, mw, mh);
      glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
      glClear(GL_COLOR_BUFFER_BIT);
      glBlendFunc(GL_ONE, GL_ONE);
      glUniform1f(ulocCached(program, "uCinePixelScale"), 1.0f);
      glUniform1f(ulocCached(program, "uViewportH"), (float)mh);
      glUniform1i(ulocCached(program, "uDensityOnly"), 1);
      if (passLoc >= 0) glUniform1i(passLoc, 3);
      softPoints(nSoft);
      static const float joinEnv = []{ const char* e = std::getenv("LANE_JOIN"); return e ? (float)std::atof(e) : -1.0f; }();
      const float join = joinEnv >= 0.0f ? joinEnv : cineLaneJoin;
      if (join > 0.0f) {
        const GLint cl = ulocCached(program, "uDustCopy");
        glUniform1f(ulocCached(program, "uLaneJoin"), join);
        for (int k = 1; k <= 4; ++k) { glUniform1i(cl, k); softPoints(nSoft); }
        glUniform1i(cl, 0);
      }
      glUniform1i(ulocCached(program, "uDensityOnly"), 0);
      glUniform1f(ulocCached(program, "uCinePixelScale"), cinePixelScale);
      glUniform1f(ulocCached(program, "uViewportH"), (float)fbHeight);
      glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prevFbo);
      glViewport(prevVp[0], prevVp[1], prevVp[2], prevVp[3]);
      glClearColor(prevClear[0], prevClear[1], prevClear[2], prevClear[3]);
      glActiveTexture(GL_TEXTURE9);
      glBindTexture(GL_TEXTURE_2D, mapTex);
      glActiveTexture(GL_TEXTURE0);
      glUniform1i(ulocCached(program, "uDustMap"), 9);
      glUniform2f(ulocCached(program, "uDustMapScale"), (float)mw / (float)mapW, (float)mh / (float)mapH);
      glUniform1f(ulocCached(program, "uDustHide"), hideEnv);
      glUniform1i(ulocCached(program, "uDustMapOn"), 1);
    }

    // 1. Haze — the diffuse "gas" glow (density-driven from the star field).
    //    A star catalogue runs the SAME passes as a procedural cloud: the haze
    //    is where the dense, milky look comes from, and skipping it made the
    //    catalogue render as isolated dots unlike every other project.
    if (drawLight) {
      glBlendFunc(GL_ONE, GL_ONE);
      if (passLoc >= 0) glUniform1i(passLoc, 0);
      if (low) lowBegin(false);
      lightClip(true);
      if (sky == 2) skyFill(0);
      else if ((skyBake && !low) || gCloudPointsOnly) {}
      else {
      if (isStarfield) drawStarfieldChunks(viewRot, fovDeg, fbWidth, fbHeight, cameraTranslate);
      else {
        PassProbe pp("glow");
        lightClip(false);
        // A card's glow over several frames: the sprites are one run (all of
        // them, then each Join copy) and a frame draws its stretch of the
        // run, so the sum is made of the same additions in the same order.
        const bool cardPart   = gCardGlowParts > 1 && !low;
        const int  glowCopies = (glowJoinNow() > 0.0f) ? 4 : 1;
        auto glowPoints = [&](int copy) {
          if (!cardPart) { softPoints(nHaze); return; }
          const long run = (long)nHaze * glowCopies, at = (long)copy * nHaze;
          const long a = std::max(run * gCardGlowPart / gCardGlowParts, at) - at;
          const long b = std::min(run * (gCardGlowPart + 1) / gCardGlowParts, at + nHaze) - at;
          if (b > a) glDrawArrays(GL_POINTS, (GLint)a, (GLsizei)(b - a));
        };
        pyrDraw([&]{
        glowPoints(0);
        // Join Glow: each puff of glow in the disc three times more, at three
        // distances along the way the cloud turns, ahead of its star or behind,
        // so separate blobs run together (cloudVert, uDustCopy in pass 0).
        if (glowCopies > 1) {
          const GLint cl = ulocCached(program, "uDustCopy");
          for (int k = 1; k <= 3; ++k) { glUniform1i(cl, k); glowPoints(k); }
          glUniform1i(cl, 0);
        }
        });
        lightClip(true);
      }

      // 2. Glowing gas — emission nebulosity near hot young stars (additive).
      if (cineGasStrength > 0.0f && !gCardGlowOnly) {
        if (passLoc >= 0) glUniform1i(passLoc, 4);
        if (isStarfield) drawStarfieldChunks(viewRot, fovDeg, fbWidth, fbHeight, cameraTranslate);
        else           { PassProbe pp("gas"); softPoints(nSoft); }
      }
      }
      lightClip(false);
      if (low) lowEnd(false, 0);

      // 3. Star cores — the resolved (bright) individual stars only. With
      //    Stars in Front, the ones on the camera's side of the dust wait and
      //    are drawn after it (5), so every star is still drawn exactly once.
      if (!skyBake && !gCardGlowOnly && !gCloudSoftOnly) {
      glBlendFunc(GL_ONE, GL_ONE);
      if (passLoc >= 0) glUniform1i(passLoc, 1);
      glUniform1f(ulocCached(program, "uFrontAmt"), frontAmt);
      glUniform1i(ulocCached(program, "uFrontSel"), frontSplit ? 1 : 0);
      if (isStarfield) drawStarfieldChunks(viewRot, fovDeg, fbWidth, fbHeight, cameraTranslate);
      else           { PassProbe pp("points behind dust"); glDrawArrays(GL_POINTS, 0, nStars); drawGrain(); }
      glUniform1i(ulocCached(program, "uFrontSel"), 0);
      if (!hostedStars.empty()) drawHostedStars();
      }
    }

    // 4. Dust — drawn LAST (multiplicative) so it genuinely COVERS the stars and
    //    glow behind it, like a real dark cloud. Many small, density-placed sprites
    //    compound in the lanes into dark reddened clouds; thin dust just warms the
    //    light so bright stars still show through the gaps. In the two-phase
    //    scene draw this runs in a separate call, after EVERY cloud's light.
    if (drawDust) {
      if (low) lowBegin(true);
      glBlendFunc(GL_ZERO, GL_SRC_COLOR);
      if (passLoc >= 0) glUniform1i(passLoc, 3);
      if (sky == 2) skyFill(1);
      else if ((skyBake && !low) || gCloudPointsOnly) {}
      else if (isStarfield) drawStarfieldChunks(viewRot, fovDeg, fbWidth, fbHeight, cameraTranslate);
      else {
        PassProbe pp("dust");
        softPoints(nSoft);
        // Join Lanes: each dust sprite again, fainter, one and two steps ahead
        // of its star along the way the cloud turns and one and two behind, so
        // patches that sat apart along a lane meet (cloudVert, uDustCopy).
        static const float joinEnv = []{ const char* e = std::getenv("LANE_JOIN"); return e ? (float)std::atof(e) : -1.0f; }();
        const float join = joinEnv >= 0.0f ? joinEnv : cineLaneJoin;
        if (join > 0.0f) {
          const GLint cl = ulocCached(program, "uDustCopy"), jl = ulocCached(program, "uLaneJoin");
          glUniform1f(jl, join);
          for (int k = 1; k <= 4; ++k) { glUniform1i(cl, k); softPoints(nSoft); }
          glUniform1i(cl, 0);
        }
      }

      // What is laid over the dust (the gas beside the lanes, the bulge's
      // glow) is drawn into one small picture and goes onto the scene together
      // with the dust, in one step. LAYER_MERGE=0 = each on its own, as before.
      static const bool mergeEnv = []{ const char* e = std::getenv("LAYER_MERGE"); return !e || std::atoi(e) != 0; }();
      const bool gasOver  = cineGasStrength > 0.0f && !isStarfield && (low || !skyBake) && !gCloudDustOnly && !gCloudPointsOnly;
      const bool bulgeOn  = cineCoreGlow > 0.0f && !isStarfield && !skyBake && !gCloudDustOnly && !gCloudPointsOnly;
      static const bool bulgePyr = []{ const char* e = std::getenv("BULGE_PYR"); return !e || std::atoi(e) != 0; }();
      bool viaPyr = bulgeOn && low && bulgePyr && pyrS > 0.0f;
      // what the scene holds where each lobe lands (cloudFrag, uSceneRound)
      static const int roundEnv = []{ const char* e = std::getenv("BULGE_ROUND"); return e ? std::atoi(e) : 2; }();
      if (viaPyr) {
        GLint ct = GL_NONE, cn = 0, tw = 0, th = 0;
        glGetNamedFramebufferAttachmentParameteriv((GLuint)prevFbo, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &ct);
        if (ct == GL_TEXTURE) {
          glGetNamedFramebufferAttachmentParameteriv((GLuint)prevFbo, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &cn);
          glGetTextureLevelParameteriv((GLuint)cn, 0, GL_TEXTURE_WIDTH, &tw);
          glGetTextureLevelParameteriv((GLuint)cn, 0, GL_TEXTURE_HEIGHT, &th);
        }
        if (cn == 0 || tw <= 0 || th <= 0) viaPyr = false;
        else {
          glActiveTexture(GL_TEXTURE13);
          glBindTexture(GL_TEXTURE_2D, (GLuint)cn);
          glActiveTexture(GL_TEXTURE0);
          glUniform1i(ulocCached(program, "uSceneTex"), 13);
          glUniform4f(ulocCached(program, "uSceneRect"), (float)prevVp[0] / (float)tw, (float)prevVp[1] / (float)th,
                      (float)prevVp[2] / (float)tw, (float)prevVp[3] / (float)th);
        }
      }
      const bool merged = low && sky != 1 && mergeEnv && (gasOver || viaPyr);
      const int  dlw = lw, dlh = lh;      // the dust picture's size
      auto bindDustMap = [&]() {
        // The star points drawn over the dust read how much of it lies at
        // their own spot from the dust's picture (cloudVert, uDustMap).
        if (!dustMap) return;
        glActiveTexture(GL_TEXTURE9);
        glBindTexture(GL_TEXTURE_2D, turnJoined ? lr.dust : tDust);
        glActiveTexture(GL_TEXTURE0);
        glUniform1i(ulocCached(program, "uDustMap"), 9);
        glUniform2f(ulocCached(program, "uDustMapScale"), (float)dlw / (float)(turnJoined ? lr.W : tW), (float)dlh / (float)(turnJoined ? lr.H : tH));
        glUniform1f(ulocCached(program, "uDustHide"), hideEnv);
        glUniform1i(ulocCached(program, "uDustMapOn"), 2);
      };
      auto drawGasOver = [&]() {
        lightClip(true);
        glBlendFunc(GL_ONE, GL_ONE);
        if (sky == 2) skyFill(2);
        else {
          if (passLoc >= 0) glUniform1i(passLoc, 4);
          glUniform1i(ulocCached(program, "uGasSel"), 2);
          { PassProbe pp("gas over dust"); softPoints(nSoft); }
          glUniform1i(ulocCached(program, "uGasSel"), 0);
        }
        lightClip(false);
      };
      auto drawBulge = [&](bool pyr) {
        glBlendFunc(GL_ONE, GL_ONE);
        if (passLoc >= 0) glUniform1i(passLoc, 0);
        glUniform1i(ulocCached(program, "uBulgeSel"), 1);
        { PassProbe pp("bulge glow over dust");
          if (pyr) pyrDraw([&]{ softPoints(nHaze); });
          else     softPoints(nHaze); }
        glUniform1i(ulocCached(program, "uBulgeSel"), 0);
      };
      if (merged) {
        if (turnOn) layTurn(0, true, false);
        lowBegin(false);
        if (gasOver) drawGasOver();
        if (viaPyr) {
          // the lobes are rounded to what the scene will hold once the dust is on it
          glActiveTexture(GL_TEXTURE14);
          glBindTexture(GL_TEXTURE_2D, turnJoined ? lr.dust : tDust);
          glActiveTexture(GL_TEXTURE0);
          glUniform1i(ulocCached(program, "uSceneDust"), 14);
          glUniform3f(ulocCached(program, "uSceneDustScale"), (float)dlw / (float)(turnJoined ? lr.W : tW), (float)dlh / (float)(turnJoined ? lr.H : tH), 1.0f);
          glUniform2f(ulocCached(program, "uPyrView"), (float)lw, (float)lh);
          glUniform1i(ulocCached(program, "uSceneRound"), roundEnv);
          drawBulge(true);
          glUniform1i(ulocCached(program, "uSceneRound"), 0);
          glUniform3f(ulocCached(program, "uSceneDustScale"), 0.0f, 0.0f, 0.0f);
        }
        lowEndBoth(dlw, dlh);
        bindDustMap();
        if (bulgeOn && !viaPyr) drawBulge(false);
      } else {
        if (low) { lowEnd(true, 1); bindDustMap(); }
        // The gas seeded along arm edges, over the dust lane it sits beside.
        if (gasOver) {
          if (low) lowBegin(false);
          drawGasOver();
          if (low) lowEnd(false, 2);
        }
        // The bulge's glow on the camera's side of the dust, over it (cloudVert,
        // Core Glow). The draw holds only the few wide sprites of the bulge.
        // Added to the scene a sprite at a time, the scene's 16-bit floats
        // dropped part of every sprite over a middle already bright; drawn
        // small and added up apart, each lobe is rounded the same way
        // (cloudFrag, uSceneRound) so the middle comes out as bright as it did.
        if (bulgeOn) {
          if (viaPyr) { lowBegin(false); glUniform2f(ulocCached(program, "uPyrView"), (float)lw, (float)lh); glUniform1i(ulocCached(program, "uSceneRound"), roundEnv); }
          drawBulge(viaPyr);
          if (viaPyr) { glUniform1i(ulocCached(program, "uSceneRound"), 0); lowEnd(false, 3); }
        }
      }

      // 5. The stars on the camera's side of the dust, over it.
      if (frontSplit && !skyBake && !gCloudDustOnly && !gCloudSoftOnly) {
        glBlendFunc(GL_ONE, GL_ONE);
        if (passLoc >= 0) glUniform1i(passLoc, 1);
        glUniform1f(ulocCached(program, "uFrontAmt"), frontAmt);
        glUniform1i(ulocCached(program, "uFrontSel"), 2);
        if (isStarfield) drawStarfieldChunks(viewRot, fovDeg, fbWidth, fbHeight, cameraTranslate);
        else           { PassProbe pp("points over dust"); glDrawArrays(GL_POINTS, 0, nStars); drawGrain(); }
        glUniform1i(ulocCached(program, "uFrontSel"), 0);
      }
    }

    if (noFill) glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);
    glDisable(GL_PROGRAM_POINT_SIZE);
    glDisable(GL_DEPTH_CLAMP);
    glDepthFunc(GL_GREATER);   // reversed-Z default
    hasBeenRendered = true;
    return;
  }

  if (cloudDrawPhase == CloudDrawPhase::Dust) { hasBeenRendered = true; return; }   // nav path has no dust phase
  glEnable(GL_DEPTH_CLAMP);   // same far-plane fix for the nav point cloud
  glDepthFunc(GL_GEQUAL);    // reversed-Z
  if (curRenderMode == 1) {
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE); // additive blending for nebula glow
    glPointSize(8);
  } else {
    glPointSize(2);
  }

  if (isStarfield) drawStarfieldChunks(viewRot, fovDeg, fbWidth, fbHeight, cameraTranslate);
  else             glDrawArrays(GL_POINTS, 0, nStars);

  // Dark matter: gray dots, debug view only. A separate draw of the tail with
  // uDMDraw on so the shader ignores the star hash/colour and paints them gray.
  if (!isStarfield && nDM > 0) {
    if (dmDrawLoc >= 0) glUniform1i(dmDrawLoc, 1);
    if (curRenderMode == 1) glPointSize(2);
    glDrawArrays(GL_POINTS, nStarsAll, nDM);
    if (dmDrawLoc >= 0) glUniform1i(dmDrawLoc, 0);
  }

  if (curRenderMode == 1) {
    glDisable(GL_BLEND);
  }
  glDisable(GL_DEPTH_CLAMP);
  glDepthFunc(GL_GREATER);   // reversed-Z default
  hasBeenRendered=true;
}

//this is really bad. Needs to be refactored. Also must write a compute shader for this 
void RenderedObject::UpdateCloudPhysics
(const std::vector<PhysicsObjectStructure>& bigBodies, float simSpeed)
{
  float G = (float)units::kG;
  float dt = (float)(units::kDtYears) * simSpeed;

  for(int i = 0; i < (int)cloudParticles.size(); i++)
  {
    auto& first = cloudParticles[i];
    for(auto& other : bigBodies)
    {
      // Difference in DOUBLE: both positions can be ~1e15 AU where a float
      // world position resolves to ~1e8 AU. The difference itself is small.
      vec3 r{ (float)(other.position.x - (coordinates.x + (double)first.position.x)),
              (float)(other.position.y - (coordinates.y + (double)first.position.y)),
              (float)(other.position.z - (coordinates.z + (double)first.position.z)) };
      float d2 = r.x*r.x + r.y*r.y + r.z*r.z;
      if (d2 == 0) continue;
      vec3 dir = normalize(r);
      float accel = G * other.mass / d2;
      first.velocity += dir * accel * dt;
    }
    // Halo: identical to the shader's term (see haloVFlat in the header).
    if (haloVFlat > 0.0f) {
      const float rr = std::sqrt(first.position.x*first.position.x + first.position.y*first.position.y + first.position.z*first.position.z);
      if (rr > 1e-9f) {
        const float vc = HaloVCirc(haloVFlat, haloRCore, rr);
        first.velocity += first.position * (-(vc * vc) / (rr * rr) * dt);
      }
    }
    first.position += first.velocity * dt;

    UVObjectMeshBuffer[i*3]   = first.position.x;
    UVObjectMeshBuffer[i*3+1] = first.position.y;
    UVObjectMeshBuffer[i*3+2] = first.position.z;
  }
  cloudGpuDirty = true;
}

std::vector<ParticleSnapshot> RenderedObject::getParticleSnapshots() const {
  std::vector<ParticleSnapshot> snaps;
  snaps.reserve(cloudParticles.size());
  for (const auto& p : cloudParticles)
    snaps.push_back(ParticleSnapshot{p.position, p.velocity});
  return snaps;
}

void RenderedObject::setParticleSnapshots(const std::vector<ParticleSnapshot>& snapshots) {
  int count = std::min((int)snapshots.size(), (int)cloudParticles.size());
  for (int i = 0; i < count; i++) {
    cloudParticles[i].position = snapshots[i].position;
    cloudParticles[i].velocity = snapshots[i].velocity;
    UVObjectMeshBuffer[i*3]   = snapshots[i].position.x;
    UVObjectMeshBuffer[i*3+1] = snapshots[i].position.y;
    UVObjectMeshBuffer[i*3+2] = snapshots[i].position.z;
  }
  cloudGpuDirty = true;
}

void RenderedObject::LoadCloudPrepared(std::vector<CloudParticle>&& particles, std::vector<float>&& positions) {
  cloudParticles = std::move(particles);
  UVObjectMeshBuffer = std::move(positions);
  bufferSize = (int)cloudParticles.size();
  cloudGpuDirty = true;
  hashDirty = true;
  meshType = MeshType::cloud;
  hasBeenRendered = false;
}

void RenderedObject::LoadCloudFromFormation(const std::vector<CloudParticle>& particles) {
  cloudParticles = particles;
  UVObjectMeshBuffer.clear();
  UVObjectMeshBuffer.reserve(particles.size() * 3);
  for (const auto& p : particles) {
    UVObjectMeshBuffer.emplace_back(p.position.x);
    UVObjectMeshBuffer.emplace_back(p.position.y);
    UVObjectMeshBuffer.emplace_back(p.position.z);
  }
  bufferSize = (int)cloudParticles.size();
  cloudGpuDirty = true;
  hashDirty = true;          // a new particle SET: new identities
  meshType = MeshType::cloud;
  hasBeenRendered = false;
}
