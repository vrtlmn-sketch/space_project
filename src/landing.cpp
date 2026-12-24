#include "landing.h"
#include <coroutine>
#include "landTrees.h"
#include "renderedObject.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <string>

// ─── A landing site ──────────────────────────────────────────────────────────
// The ground is a stack of height maps centred on the landing point, each four
// times finer than the one above (0.25 m a texel at the bottom). The coarsest
// is the planet's own height function, the one its globe is baked from; every
// finer level is its parent upsampled plus the detail it can carry, then
// eroded. The same maps then say what the ground is made of and where rocks
// lie. Nothing here touches the space renderer: Render() draws the ground into
// its own buffer and lays it over whatever sky is already in the target.
LandFast gLandFast;

namespace {

constexpr int   kTexN      = 1024;
constexpr float kSpacing0  = 0.25f;
constexpr int   kMaxLevels = 8;         // the widest, a kilometre a texel on a large world, is the ground as seen from space
constexpr int   kGridN     = 256;       // cells across one ring of the ground mesh
constexpr float kRing0     = 0.125f;    // metres per cell in the innermost ring
constexpr int   kHoleHalf  = 62;        // cells left out of a ring's middle (the finer ring covers 64)
constexpr int   kRockLods  = 3;
constexpr int   kRockVars  = 6;
constexpr int   kDroplets  = 200000;
constexpr int   kShadowRes = 4096;
constexpr int   kKeptSites = 2;
constexpr int   kFolMargin = 34;        // following ground: texels at a window's rim that are made but not yet finished
constexpr int   kFolShade  = 96;        // and further in, texels whose shadow is not made yet: a shadow needs ground toward the sun
constexpr int   kFolReach  = 72;        // texels toward the sun a following level looks itself, the same for every texel
constexpr int   kFolStride = 8;         // a window moves in steps of this many texels

std::string ReadWithIncludes(const std::string& path, int depth = 0) {
  std::string out;
  if (depth > 4) return out;
  std::ifstream f(path);
  if (!f) { std::cerr << "[land] missing shader " << path << "\n"; return out; }
  const std::string dir = path.substr(0, path.find_last_of('/') + 1);
  std::string line;
  while (std::getline(f, line)) {
    const size_t h = line.find("#include");
    if (h != std::string::npos) {
      const size_t q1 = line.find('"', h);
      const size_t q2 = (q1 == std::string::npos) ? std::string::npos : line.find('"', q1 + 1);
      if (q2 != std::string::npos) {
        out += ReadWithIncludes(dir + line.substr(q1 + 1, q2 - q1 - 1), depth + 1);
        continue;
      }
    }
    out += line + "\n";
  }
  return out;
}

GLuint CompileStage(GLenum type, const std::string& src, const char* what) {
  GLuint s = glCreateShader(type);
  const char* c = src.c_str();
  glShaderSource(s, 1, &c, nullptr);
  glCompileShader(s);
  GLint ok = 0; glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
  if (!ok) {
    char buf[4096]; glGetShaderInfoLog(s, sizeof buf, nullptr, buf);
    std::cerr << "[land] " << what << ": " << buf << "\n";
    glDeleteShader(s);
    return 0;
  }
  return s;
}
GLuint LinkProgram(std::initializer_list<GLuint> stages, const char* what) {
  for (GLuint s : stages) if (!s) return 0;
  GLuint p = glCreateProgram();
  for (GLuint s : stages) glAttachShader(p, s);
  glLinkProgram(p);
  for (GLuint s : stages) glDeleteShader(s);
  GLint ok = 0; glGetProgramiv(p, GL_LINK_STATUS, &ok);
  if (!ok) {
    char buf[4096]; glGetProgramInfoLog(p, sizeof buf, nullptr, buf);
    std::cerr << "[land] link " << what << ": " << buf << "\n";
    glDeleteProgram(p);
    return 0;
  }
  return p;
}
const char* kTriVS =
  "#version 460 core\n"
  "out vec2 vUV;\n"
  "void main() {\n"
  "  vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);\n"
  "  vUV = p;\n"
  "  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);\n"
  "}\n";
// The same, able to draw into every layer of a 3D texture at once (one
// instance a layer), where the driver lets a vertex shader choose the layer.
bool LayerVsOk() {
  static int ok = -1;
  if (ok < 0) {
    ok = 0;
    GLint n = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &n);
    for (GLint i = 0; i < n; ++i) {
      const char* e = (const char*)glGetStringi(GL_EXTENSIONS, (GLuint)i);
      if (e && std::strcmp(e, "GL_ARB_shader_viewport_layer_array") == 0) { ok = 1; break; }
    }
  }
  return ok == 1;
}
const char* kTriLayerVS =
  "#version 460 core\n"
  "#extension GL_ARB_shader_viewport_layer_array : require\n"
  "out vec2 vUV;\n"
  "uniform int uLayered;\n"
  "void main() {\n"
  "  vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);\n"
  "  vUV = p;\n"
  "  gl_Layer = uLayered != 0 ? gl_InstanceID : 0;\n"
  "  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);\n"
  "}\n";

struct U {
  GLuint p;
  GLint loc(const char* n) const { return glGetUniformLocation(p, n); }
  void i(const char* n, int v) const { glUniform1i(loc(n), v); }
  void f(const char* n, float v) const { glUniform1f(loc(n), v); }
  void f2(const char* n, float a, float b) const { glUniform2f(loc(n), a, b); }
  void f3(const char* n, float a, float b, float c) const { glUniform3f(loc(n), a, b, c); }
  void v3(const char* n, const vec3& v) const { glUniform3f(loc(n), v.x, v.y, v.z); }
  void f4(const char* n, float a, float b, float c, float d) const { glUniform4f(loc(n), a, b, c, d); }
  void m3(const char* n, const float* m) const { glUniformMatrix3fv(loc(n), 1, GL_TRUE, m); }
  void m4(const char* n, const float* m) const { glUniformMatrix4fv(loc(n), 1, GL_FALSE, m); }
};

// A vector that leaves new elements as they are, where resize() would zero
// them: the CPU copy of a site is 64 MB, zeroed in one step it was a 40 ms
// stop, and most of it (levels not built from high up) is never written.
template <class T> struct NoInitAlloc : std::allocator<T> {
  NoInitAlloc() = default;
  template <class U> NoInitAlloc(const NoInitAlloc<U>&) noexcept {}
  template <class U> struct rebind { using other = NoInitAlloc<U>; };
  template <class U> void construct(U* p) noexcept { ::new (static_cast<void*>(p)) U; }
  template <class U, class... A> void construct(U* p, A&&... a) { ::new (static_cast<void*>(p)) U(std::forward<A>(a)...); }
  friend bool operator==(const NoInitAlloc&, const NoInitAlloc&) { return true; }
};
using CpuH = std::vector<float, NoInitAlloc<float>>;
using CpuA = std::vector<unsigned char, NoInitAlloc<unsigned char>>;

// Textures the ground makes are kept for the next site when it lets them go,
// up to kPoolBytes: on this driver a new texture is cleared by the GPU as it is
// made, and a site's worth (several hundred MB) was 200 ms of that every build.
struct PoolKey { bool arr; GLenum internal; int n, layers; bool operator==(const PoolKey&) const = default; };
std::map<GLuint, PoolKey> gTexKey;                    // every texture made here, by what it is
std::vector<std::pair<PoolKey, GLuint>> gTexPool;     // let go, waiting to be taken again
size_t gPoolBytes = 0;
constexpr size_t kPoolBytes = 450u << 20;
size_t PoolSize(const PoolKey& k) {
  size_t b = 4;
  switch (k.internal) {
    case GL_RGBA16F: case GL_RG32F: b = 8; break;
    case GL_R16F: case GL_RG8: b = 2; break;
    default: b = 4; break;
  }
  const size_t one = (size_t)k.n * k.n * b * (size_t)k.layers;
  return k.arr ? one * 4 / 3 : one;
}
GLuint PoolTake(const PoolKey& k) {
  for (size_t i = 0; i < gTexPool.size(); ++i)
    if (gTexPool[i].first == k) {
      const GLuint t = gTexPool[i].second;
      gTexPool.erase(gTexPool.begin() + (long)i);
      gPoolBytes -= PoolSize(k);
      return t;
    }
  return 0;
}
// Let a texture go: into the pool if it was made here and there is room, else freed.
void PoolGive(GLuint& t) {
  if (!t) return;
  auto it = gTexKey.find(t);
  if (it != gTexKey.end()) {
    const size_t sz = PoolSize(it->second);
    while (!gTexPool.empty() && gPoolBytes + sz > kPoolBytes) {     // the oldest go first
      GLuint o = gTexPool.front().second;
      gPoolBytes -= PoolSize(gTexPool.front().first);
      gTexKey.erase(o);
      glDeleteTextures(1, &o);
      gTexPool.erase(gTexPool.begin());
    }
    if (sz <= kPoolBytes) { gTexPool.push_back({ it->second, t }); gPoolBytes += sz; t = 0; return; }
    gTexKey.erase(it);
  }
  glDeleteTextures(1, &t);
  t = 0;
}
void PoolFree() {
  for (auto& e : gTexPool) { gTexKey.erase(e.second); glDeleteTextures(1, &e.second); }
  gTexPool.clear(); gPoolBytes = 0;
}
GLuint MakeTex2D(GLenum internal, int n, GLenum filter) {
  const PoolKey k{ false, internal, n, 1 };
  GLuint t = PoolTake(k);
  if (t) glBindTexture(GL_TEXTURE_2D, t);
  else {
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexStorage2D(GL_TEXTURE_2D, 1, internal, n, n);
    gTexKey[t] = k;
  }
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, (GLint)filter);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, (GLint)filter);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  return t;
}
GLuint MakeArray(GLenum internal, int n, int layers) {
  const PoolKey k{ true, internal, n, layers };
  GLuint t = PoolTake(k);
  if (t) glBindTexture(GL_TEXTURE_2D_ARRAY, t);
  else {
    int mips = 1; for (int s = n; s > 1; s /= 2) ++mips;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D_ARRAY, t);
    glTexStorage3D(GL_TEXTURE_2D_ARRAY, mips, internal, n, n, layers);
    gTexKey[t] = k;
  }
  glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
  glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  return t;
}

// ── small deterministic noise for the rock scatter ──
float Hash2(float x, float y, float salt) {
  float h = std::sin(x * 127.1f + y * 311.7f + salt * 74.7f) * 43758.5453f;
  return h - std::floor(h);
}
float VNoise(float x, float y, float salt) {
  const float ix = std::floor(x), iy = std::floor(y);
  float fx = x - ix, fy = y - iy;
  fx = fx * fx * (3.0f - 2.0f * fx); fy = fy * fy * (3.0f - 2.0f * fy);
  const float a = Hash2(ix, iy, salt), b = Hash2(ix + 1, iy, salt);
  const float c = Hash2(ix, iy + 1, salt), d = Hash2(ix + 1, iy + 1, salt);
  return (a + (b - a) * fx) + ((c + (d - c) * fx) - (a + (b - a) * fx)) * fy;
}

struct RockInst { float pos[4]; float quat[4]; float scale[4]; };
struct TreeInst { float pos[4]; float par[4]; };

constexpr int   kTreeVars   = 4;
constexpr int   kTreeKinds  = kTreeSpecies * kTreeVars;
constexpr int   kForestN    = 512;
constexpr float kForestM    = 8192.0f;      // the forest map repeats every this many metres
constexpr float kTreeReach  = 900.0f;
constexpr float kTreeLodRef = 48.0f;
// A tree is its real mesh out to the end of the fade and its photograph from the start of it.
constexpr float kTreeFade0 = 46.0f, kTreeFade1 = 60.0f, kBushFade0 = 16.0f, kBushFade1 = 24.0f;
constexpr float kBushReach = 260.0f;
// Past the placed trees, trees made on the GPU (landFarTreeVert): the two dissolve
// into each other between these distances, and each ring out is twice as far.
constexpr float kFarTree0 = 760.0f, kFarTree1 = 870.0f, kFarGrow = 0.5f;
constexpr int   kFarRings = 6;
constexpr int   kImpBands = 8;                 // far trees are drawn nearest first, in this many bands of distance
constexpr float kImpBandEdge[kImpBands] = { 0.0f, 75.0f, 105.0f, 150.0f, 215.0f, 310.0f, 440.0f, 630.0f };
constexpr float kScatterStep = 12.0f;       // trees are re-sorted when the camera has moved this far
constexpr int   kImpTile = 160, kImpCols = 8, kImpRows = 2, kImpSide = 12;   // photographs: 12 from the side, 4 from above
const float kLeafCol[kTreeSpecies][3] = { {0.042f, 0.078f, 0.048f}, {0.105f, 0.180f, 0.050f}, {0.065f, 0.130f, 0.035f}, {0.085f, 0.160f, 0.045f}, {0.080f, 0.150f, 0.045f} };
const float kBarkCol[kTreeSpecies][3] = { {0.100f, 0.075f, 0.055f}, {0.200f, 0.165f, 0.125f}, {0.120f, 0.095f, 0.070f}, {0.220f, 0.180f, 0.130f}, {0.110f, 0.085f, 0.060f} };
const float kLeafAspect[kTreeSpecies] = { 0.42f, 1.0f, 0.62f, 0.16f, 1.0f };
const int   kLeafKind[kTreeSpecies]   = { 0, 1, 2, 3, 1 };
constexpr int kBush = 4;

int TreeSpeciesFor(float warmth) { return warmth < 0.30f ? 0 : warmth < 0.58f ? 1 : warmth < 0.82f ? 2 : 3; }

// Value noise that repeats every `period` cells.
float PNoise(float x, float y, int period, float salt) {
  const float fx0 = std::floor(x), fy0 = std::floor(y);
  float fx = x - fx0, fy = y - fy0;
  fx = fx * fx * (3.0f - 2.0f * fx); fy = fy * fy * (3.0f - 2.0f * fy);
  auto w = [period](float v) { int i = (int)v % period; if (i < 0) i += period; return (float)i; };
  const float a = Hash2(w(fx0), w(fy0), salt), b = Hash2(w(fx0 + 1), w(fy0), salt);
  const float c = Hash2(w(fx0), w(fy0 + 1), salt), d = Hash2(w(fx0 + 1), w(fy0 + 1), salt);
  return (a + (b - a) * fx) + ((c + (d - c) * fx) - (a + (b - a) * fx)) * fy;
}

// ── rock meshes: a ball cut by random planes into facets, then roughened ──
struct MeshData { std::vector<float> v; std::vector<unsigned> idx; };

void Icosphere(int sub, std::vector<std::array<float, 3>>& P, std::vector<unsigned>& I) {
  const float t = (1.0f + std::sqrt(5.0f)) * 0.5f;
  P = { {-1,t,0},{1,t,0},{-1,-t,0},{1,-t,0},{0,-1,t},{0,1,t},{0,-1,-t},{0,1,-t},{t,0,-1},{t,0,1},{-t,0,-1},{-t,0,1} };
  I = { 0,11,5, 0,5,1, 0,1,7, 0,7,10, 0,10,11, 1,5,9, 5,11,4, 11,10,2, 10,7,6, 7,1,8,
        3,9,4, 3,4,2, 3,2,6, 3,6,8, 3,8,9, 4,9,5, 2,4,11, 6,2,10, 8,6,7, 9,8,1 };
  auto norm = [](std::array<float, 3>& p) {
    const float l = std::sqrt(p[0]*p[0] + p[1]*p[1] + p[2]*p[2]);
    p[0] /= l; p[1] /= l; p[2] /= l;
  };
  for (auto& p : P) norm(p);
  for (int s = 0; s < sub; ++s) {
    std::map<std::pair<unsigned, unsigned>, unsigned> mid;
    std::vector<unsigned> J;
    auto m = [&](unsigned a, unsigned b) {
      const auto key = std::make_pair(std::min(a, b), std::max(a, b));
      auto it = mid.find(key);
      if (it != mid.end()) return it->second;
      std::array<float, 3> p{ (P[a][0]+P[b][0])*0.5f, (P[a][1]+P[b][1])*0.5f, (P[a][2]+P[b][2])*0.5f };
      norm(p);
      P.push_back(p);
      return mid[key] = (unsigned)P.size() - 1;
    };
    for (size_t k = 0; k < I.size(); k += 3) {
      const unsigned a = I[k], b = I[k+1], c = I[k+2];
      const unsigned ab = m(a, b), bc = m(b, c), ca = m(c, a);
      J.insert(J.end(), { a,ab,ca, b,bc,ab, c,ca,bc, ab,bc,ca });
    }
    I.swap(J);
  }
}

MeshData MakeRock(int sub, unsigned seed) {
  std::vector<std::array<float, 3>> P; std::vector<unsigned> I;
  Icosphere(sub, P, I);
  unsigned st = seed * 2654435761u + 12345u;
  auto rnd = [&]() { st = st * 1664525u + 1013904223u; return (float)((st >> 8) & 0xFFFFFF) / 16777216.0f; };
  // Cuts: every vertex beyond a plane is pushed back onto it. A handful of
  // them leaves flat faces meeting at edges, which is what broken rock is.
  const int cuts = 7 + (int)(rnd() * 7.0f);
  for (int c = 0; c < cuts; ++c) {
    float n[3] = { rnd() * 2 - 1, rnd() * 2 - 1, rnd() * 2 - 1 };
    const float l = std::sqrt(n[0]*n[0] + n[1]*n[1] + n[2]*n[2]) + 1e-6f;
    n[0] /= l; n[1] /= l; n[2] /= l;
    const float d = 0.42f + 0.45f * rnd();
    for (auto& p : P) {
      const float over = p[0]*n[0] + p[1]*n[1] + p[2]*n[2] - d;
      if (over > 0.0f) { p[0] -= n[0]*over; p[1] -= n[1]*over; p[2] -= n[2]*over; }
    }
  }
  // Lumps, so the faces are not perfectly flat.
  const float salt = rnd() * 50.0f;
  for (auto& p : P) {
    const float k = 1.0f + 0.10f * (VNoise(p[0]*2.3f + p[2]*1.1f, p[1]*2.3f - p[2]*0.7f, salt) - 0.5f)
                         + 0.05f * (VNoise(p[0]*6.1f + p[2]*3.0f, p[1]*6.1f + p[2]*2.0f, salt + 3) - 0.5f);
    p[0] *= k; p[1] *= k; p[2] *= k;
  }
  // Fit the unit box, so an instance's scale is its half size.
  float mn[3] = {1e9f,1e9f,1e9f}, mx[3] = {-1e9f,-1e9f,-1e9f};
  for (auto& p : P) for (int a = 0; a < 3; ++a) { mn[a] = std::min(mn[a], p[a]); mx[a] = std::max(mx[a], p[a]); }
  for (auto& p : P) for (int a = 0; a < 3; ++a) p[a] = (p[a] - 0.5f * (mn[a] + mx[a])) / (0.5f * (mx[a] - mn[a]));
  std::vector<std::array<float, 3>> N(P.size(), {0, 0, 0});
  for (size_t k = 0; k < I.size(); k += 3) {
    const auto& a = P[I[k]]; const auto& b = P[I[k+1]]; const auto& c = P[I[k+2]];
    const float u[3] = { b[0]-a[0], b[1]-a[1], b[2]-a[2] }, w[3] = { c[0]-a[0], c[1]-a[1], c[2]-a[2] };
    const float fn[3] = { u[1]*w[2]-u[2]*w[1], u[2]*w[0]-u[0]*w[2], u[0]*w[1]-u[1]*w[0] };
    for (int q = 0; q < 3; ++q) for (int a2 = 0; a2 < 3; ++a2) N[I[k+q]][a2] += fn[a2];
  }
  MeshData m;
  m.idx = I;
  m.v.reserve(P.size() * 6);
  for (size_t k = 0; k < P.size(); ++k) {
    const float l = std::sqrt(N[k][0]*N[k][0] + N[k][1]*N[k][1] + N[k][2]*N[k][2]) + 1e-9f;
    m.v.insert(m.v.end(), { P[k][0], P[k][1], P[k][2], N[k][0]/l, N[k][1]/l, N[k][2]/l });
  }
  return m;
}

// ── the air, mirrored from landCompositeFrag.glsl for what the CPU needs:
// how much sunlight reaches the ground and how bright the sky is overall ──
struct Air {
  double R, thick, falloff;
  double dens(double alt) const {
    const double a = std::clamp(alt / thick, 0.0, 1.0);
    return std::exp(-a * falloff) * (1.0 - a);
  }
  double altAt(double a0, double mu, double t) const {
    const double r0 = R + a0;
    return a0 + t * (2.0 * r0 * mu + t) / (std::sqrt(r0 * r0 + 2.0 * r0 * t * mu + t * t) + r0);
  }
  double exitDist(double a0, double mu) const {
    const double r0 = R + a0, b = r0 * mu, c = (thick - a0) * (2.0 * R + thick + a0);
    return -b + std::sqrt(std::max(b * b + c, 0.0));
  }
  bool hitsPlanet(double a0, double mu) const {
    if (mu >= 0.0) return false;
    const double r0 = R + a0, b = r0 * mu;
    return b * b - a0 * (2.0 * R + a0) > 0.0;
  }
  double sunDepth(double a0, double mu) const {
    const double len = exitDist(a0, mu);
    double od = 0.0;
    for (int i = 0; i < 8; ++i) od += dens(altAt(a0, mu, len * (i + 0.5) / 8.0));
    return od * len / 8.0 / thick;
  }
};

}  // namespace

struct LandingSite::Impl {
  // The build runs a little at a time: it pauses between passes and is picked up again next frame.
  struct BuildTask {
    struct promise_type {
      BuildTask get_return_object() { return BuildTask{ std::coroutine_handle<promise_type>::from_promise(*this) }; }
      std::suspend_always initial_suspend() noexcept { return {}; }
      std::suspend_always final_suspend() noexcept { return {}; }
      std::suspend_always yield_value(int) noexcept { return {}; }
      void return_void() {}
      void unhandled_exception() { std::terminate(); }
    };
    std::coroutine_handle<promise_type> h;
  };
  std::coroutine_handle<BuildTask::promise_type> co{};
  BuildTask buildCo(LandInputs in);
  uint64_t key{0};
  struct Kept { uint64_t key{0}; GLuint arrH{0}, arrA{0}, arrN{0}, arrS{0}; CpuH cpuH; CpuA cpuA; int levels{0}; int lMin{0}; float hMin{0}, hMax{0};
                GLuint rawH[kMaxLevels]{}, rawA[kMaxLevels]{}; };   // a following site keeps each level as it was before the finish: the next strip grows from it
  // Ground that follows the camera. Each level's texture holds the window
  // round its own centre, wrapped: when the centre moves only the strip that
  // came in is made, and nothing already there is touched.
  struct FolPend { int l{0}; int c[2]{0, 0}; std::vector<std::array<int, 4>> r; std::vector<GLuint> pboH, pboA; GLsync fence{nullptr}; };
  struct Fol {
    bool   on{false};
    GLuint rawH[kMaxLevels]{}, rawA[kMaxLevels]{};
    GLuint view[4][kMaxLevels]{};               // each layer of the four arrays as a texture of its own, for its mips
    GLuint tmpS{0}, mtnTex{0}, hgtTex{0};
    int    c[kMaxLevels][2]{}, cpuC[kMaxLevels][2]{}, mipC[kMaxLevels][2]{};   // window centres, texels: drawn with, known to the CPU copy, mips made at
    bool   valid[kMaxLevels]{};
    bool   atLook[kMaxLevels]{};                // its window is round the place looked at, not under the camera
    float  w[kMaxLevels]{};                     // how far a level made again has faded in
    int    job{-1}, jobPhase{0}, jobRow{0}, jobC[2]{0, 0};   // the level being made whole again, a few rows a frame
    std::deque<FolPend> pend;                   // strips on their way to the CPU copy
  } fol;
  GLuint progAux{0}, fboAux{0};                 // the generator a second time: the build keeps its own between frames
  bool   auxTried{false};
  float  bakedSunSize{0.01f};
  bool   aux();
  void   folClear();
  void   genUniforms(const U& g, const LandInputs& in, int L);
  double lvHalf(int l) const { return (fol.on ? 0.5 * kTexN - kFolMargin : 0.5 * kTexN) * (double)levelSpacing(l); }
  double lvDist(int l, double x, double z) const {
    const double s = (double)levelSpacing(l);
    return std::max(std::fabs(x - fol.cpuC[l][0] * s), std::fabs(z - fol.cpuC[l][1] * s));
  }
  std::vector<Kept> kept;           // the last few sites left, still in memory
  // The site being built. The one that stands (the members below) is drawn
  // until this one is whole and Swap puts it in its place.
  Kept       bld;
  LandInputs bldIn;
  bool       bldDone{false}, bldAuto{false}, bldKept{false};
  // the build's read-backs, a level's heights and materials each, filled by the GPU while it goes on
  GLuint     rbBuf[kMaxLevels][2]{};
  GLsync     rbFence[kMaxLevels]{};
  void       rbClear() {
    for (int l = 0; l < kMaxLevels; ++l) {
      if (rbFence[l]) { glDeleteSync(rbFence[l]); rbFence[l] = nullptr; }
      for (GLuint& q : rbBuf[l]) if (q) { glDeleteBuffers(1, &q); q = 0; }
    }
  }
  double     gJ[4]{1, 0, 0, 1}, gOf[2]{0, 0};   // the standing site's metres -> its region's frame
  int unitsDone{0}, unitsTotal{1};
  bool used{false};            // landed on, not only built ahead
  GLuint progGen{0}, progErode{0}, progTerrain{0}, progRock{0}, progComp{0}, progGrass{0}, progTree{0};
  GLuint fbo{0}, vaoTri{0};
  GLuint texH[2]{0, 0}, texA[2]{0, 0}, parentH{0}, parentA{0}, texDelta{0}, texFlow{0};
  GLuint texS[2]{0, 0}, parentS{0}, mtnTex{0};
  GLuint hgtTex{0};                          // a build's measured heights
  GLuint refH{0}, refA{0}, parentRA{0}, parentRH{0};      // a worked build: each level as the quick ground has it, which the worked one is held near
  GLuint hH[3]{0, 0, 0}, hA[3]{0, 0, 0}, hS[2]{0, 0};   // valleys are cut at half size
  GLuint arrH{0}, arrA{0}, arrN{0}, arrS{0};
  bool    sClear{false};             // arrS holds no shadow yet (the build cleared it)
  GLuint drops{0};
  int    levels{0};
  CpuH                       cpuH;     // levels * N * N
  CpuA                       cpuA;     // levels * N * N * 4

  GLuint gridVao{0}, gridVbo{0}, iboFull{0}, iboRing{0};
  GLsizei nFull{0}, nRing{0};
  // the ground mesh in 8 x 8 blocks, so that only the blocks in view are drawn
  GLsizei blkFirst[2][64]{}, blkCount[2][64]{};
  float   hMin{0}, hMax{0};         // lowest and highest ground on the site

  struct RockMesh { GLuint vao{0}, vbo{0}, ibo{0}; GLsizei count{0}; };
  RockMesh rock[kRockLods][kRockVars];
  RockMesh rockLo[kRockLods][kRockVars][kRockLods];   // the same rocks with fewer faces, for when they are small on screen
  std::vector<RockInst> vis;                           // the rocks in view this frame, grouped by mesh
  GLuint   instVbo{0};
  std::vector<RockInst> inst;
  int      first[kRockLods][kRockVars]{};
  int      count[kRockLods][kRockVars]{};
  struct ShadowKeep { double c[3]{}; float ox{0}, oy{0}; float sun[3]{}; int frame{0}; bool valid{false}; bool empty{false}; double wall{0}; } keep[3];   // a shadow map stays until the eye or the sun has moved
  int      shadowFrame{0};
  double   rockX{1e30}, rockZ{1e30};
  bool     hidesSpace{false};      // the frame just drawn left nothing of space to see

  struct TreeGpu { GLuint vao{0}, vbo{0}, ibo{0}; int nTrunk{0}, nMain{0}, nStem{0}, cards{0}; float height{1}, crownY{0}, crownR{1}, boundY{0}, boundR{1}; };
  TreeGpu  tree[kTreeKinds];
  bool     treesBuilt{false};
  GLuint   treeInstVbo{0}, forestTex{0}, impVao{0}, impCol{0}, impNrm{0}, progImp{0}, progFar{0};
  std::vector<unsigned char> forest;       // kForestN squared: how wooded, 0..255
  bool     forestOn{false};
  int      tfirst[2][kTreeKinds]{};          // 0 = real meshes, 1 = photographs
  int      tcount[2][kTreeKinds]{};
  std::vector<TreeInst> tinst;               // the whole scatter, as it lies at the start of treeInstVbo
  std::vector<TreeInst> tvis;                // a frame's pick of the real meshes, written after it
  int      tmesh{0};                         // how many real meshes there are in all
  int      tband[kTreeKinds][kImpBands + 1]{};   // photographs lie nearest first: where each band of distance starts
  double   treeX{1e30}, treeZ{1e30};

  GLuint shadowFbo{0}, shadowTex[3]{0, 0, 0};   // toward the sun: near, far. Straight down: what the rocks hide of the sky
  vec3   bakedSun{0, 0, 0};
  bool   sunBaked{false};

  GLuint landFbo{0}, landCol{0}, landDist{0}, landDepth{0};
  GLuint weatherFbo{0}, weatherTex{0};
  GLuint noise3{0};                 // the stored cloud noise, a block that repeats
  GLuint progNoise{0};
  bool   noiseTried{false};
  int    noiseSlice{0};             // how many of its slices are filled
  float  noiseMean[4]{0.5f, 0.5f, 0.5f, 0.5f};
  GLuint grassCmd{0};               // which blocks of grass to draw this frame
  double weatherC[2]{0, 0}, weatherHalf{-1};
  int    weatherGlobe{-1}, weatherAge{0};   // which kind the map holds (1 = the globe's own clouds), frames since it was drawn
  double weatherPhase{0};
  double weatherB[3][3]{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};   // the frame the map was drawn in: east, out, south, in the planet's own space
  double weatherShear{0};
  double deckAngle{0}, deckTrue{0}, deckVel{0};   // how far the clouds' own shapes have turned with the deck
  bool   deckInit{false};
  float  weatherLook[6]{0, 0, 0, 0, 0, 0};
  GLuint lutFbo{0}, lutTex{0};      // air between a point and the sun, by height and sun height
  double lutKey[3]{-1, -1, -1};
  GLuint spaceFbo{0}, spaceTex{0};  // what is behind the ground view, at half size, for the water to mirror
  GLuint frontTex{0};               // cloud in front of the ground, from the same half-size pass
  GLuint airFbo{0}, airIns{0}, airTr{0};   // the air over the ground, by place in the view and distance (64 x 36 x 32)
  GLuint skyFbo{0}, skyTex{0};      // the sky and clouds at half size: they are soft, and cost per pixel
  // The sky a part at a time (gLandFast.sky): one texel in four is worked out
  // each frame, into a picture a quarter the size, and the other three are the
  // last frame's, looked up by direction (landSkyKeepFrag).
  GLuint skyOk{0}, skyOld{0}, frontOld{0}, okOld{0};
  GLuint skyQFbo{0}, skyQ{0}, frontQ{0};
  GLuint domeFbo{0}, domeTex{0};    // the sky by direction, for water to mirror (gLandFast.water)
  int    domeRow{0};
  bool   domeValid{false};
  GLuint progKeep{0};
  bool   keepTried{false};
  struct SkyKeep {
    bool   valid{false}, hasSky{false}, so{false};
    int    phase{0};
    float  vinv[9]{}, tanX{1}, tanY{1}, dim{1};
    double pos[3]{}, deck{0};
    vec3   sun{0, 1, 0};
  } skyKeep;
  int    landW{0}, landH{0};

  bool programs();
  void meshes();
  void target(int w, int h, int gw, int gh);
  void noiseFill(int slices);
  int  landGW{0}, landGH{0};        // the ground's own buffer may be smaller than the view
  float levelSpacing(int l) const { return kSpacing0 * (float)(1 << (2 * l)); }
  float sampleH(int l, double x, double z) const;
  void  sampleA(int l, double x, double z, float out[4]) const;
  int   levelAt(double x, double z) const;
  void  scatterRocks(const LandInputs& in, double cx, double cz, const LandingSite& site);
  void  bakeShadow(const LandInputs& in, const vec3& sun, float sunSize, int lFrom = -1, int lTo = 0, bool mips = true, int y0 = 0, int y1 = 1 << 30);
  int   sunStep{-1};                // a bake a quarter of a level a frame: the next level to do, widest first; under 0 = none under way
  int   sunRow{0};                  // the first row of that level not done yet
  void  treeMeshes();
  void  bakeImpostors();
  void  buildForest(const LandInputs& in);
  bool  startBuild(const LandInputs& inp, uint64_t key, bool autoSwap);
  std::vector<float> forestRaw;     // the forest pattern before it is cut at a site's own share
  float forestSalt{-1.0f};
  float forestAt(double x, double z) const;
  void  scatterTrees(const LandInputs& in, double cx, double cz, const LandingSite& site);
};

bool LandingSite::Impl::programs() {
  PerfCpu perfJob("job: land: programs");
  if (progGen && progErode && progTerrain && progRock && progComp) return true;
  const std::string d = "src/shaders/";
  progGen = LinkProgram({ CompileStage(GL_VERTEX_SHADER, kTriVS, "tri"),
                          CompileStage(GL_FRAGMENT_SHADER, ReadWithIncludes(d + "landGenFrag.glsl"), "landGenFrag") }, "gen");
  progErode = LinkProgram({ CompileStage(GL_COMPUTE_SHADER, ReadWithIncludes(d + "landErode.glsl"), "landErode") }, "erode");
  progTerrain = LinkProgram({ CompileStage(GL_VERTEX_SHADER, ReadWithIncludes(d + "landTerrainVert.glsl"), "landTerrainVert"),
                              CompileStage(GL_FRAGMENT_SHADER, ReadWithIncludes(d + "landTerrainFrag.glsl"), "landTerrainFrag") }, "terrain");
  progRock = LinkProgram({ CompileStage(GL_VERTEX_SHADER, ReadWithIncludes(d + "landRockVert.glsl"), "landRockVert"),
                           CompileStage(GL_FRAGMENT_SHADER, ReadWithIncludes(d + "landRockFrag.glsl"), "landRockFrag") }, "rock");
  progComp = LinkProgram({ CompileStage(GL_VERTEX_SHADER, LayerVsOk() ? kTriLayerVS : kTriVS, "tri"),
                           CompileStage(GL_FRAGMENT_SHADER, ReadWithIncludes(d + "landCompositeFrag.glsl"), "landCompositeFrag") }, "composite");
  // Grass is an extra: a site without it is still a site.
  progGrass = LinkProgram({ CompileStage(GL_VERTEX_SHADER, ReadWithIncludes(d + "landGrassVert.glsl"), "landGrassVert"),
                            CompileStage(GL_FRAGMENT_SHADER, ReadWithIncludes(d + "landGrassFrag.glsl"), "landGrassFrag") }, "grass");
  progTree = LinkProgram({ CompileStage(GL_VERTEX_SHADER, ReadWithIncludes(d + "landTreeVert.glsl"), "landTreeVert"),
                           CompileStage(GL_FRAGMENT_SHADER, ReadWithIncludes(d + "landTreeFrag.glsl"), "landTreeFrag") }, "tree");
  progImp = LinkProgram({ CompileStage(GL_VERTEX_SHADER, ReadWithIncludes(d + "landImpostorVert.glsl"), "landImpostorVert"),
                          CompileStage(GL_FRAGMENT_SHADER, ReadWithIncludes(d + "landImpostorFrag.glsl"), "landImpostorFrag") }, "impostor");
  progFar = LinkProgram({ CompileStage(GL_VERTEX_SHADER, ReadWithIncludes(d + "landFarTreeVert.glsl"), "landFarTreeVert"),
                          CompileStage(GL_FRAGMENT_SHADER, ReadWithIncludes(d + "landImpostorFrag.glsl"), "landImpostorFrag") }, "far trees");
  return progGen && progErode && progTerrain && progRock && progComp;
}

void LandingSite::Impl::treeMeshes() {
  PerfCpu perfJob("job: land: tree meshes");
  if (treesBuilt) return;
  treesBuilt = true;
  glGenBuffers(1, &treeInstVbo);
  glBindBuffer(GL_ARRAY_BUFFER, treeInstVbo);
  glBufferData(GL_ARRAY_BUFFER, sizeof(TreeInst), nullptr, GL_DYNAMIC_DRAW);
  for (int k = 0; k < kTreeKinds; ++k) {
    const TreeMesh t = BuildTree(k / kTreeVars, (uint32_t)(k * 7919 + 17));
    TreeGpu& g = tree[k];
    g.nTrunk = t.nTrunk; g.nMain = t.nMain; g.nStem = t.nStem; g.cards = t.cards;
    g.height = t.height; g.crownY = t.crownY; g.crownR = t.crownR; g.boundY = t.boundY; g.boundR = t.boundR;
    glGenVertexArrays(1, &g.vao);
    glBindVertexArray(g.vao);
    glGenBuffers(1, &g.vbo);
    glBindBuffer(GL_ARRAY_BUFFER, g.vbo);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(t.v.size() * sizeof(float)), t.v.data(), GL_STATIC_DRAW);
    const GLsizei st = kTreeVerts * sizeof(float);
    glEnableVertexAttribArray(0); glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, st, nullptr);
    glEnableVertexAttribArray(1); glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, st, (void*)(3 * sizeof(float)));
    glEnableVertexAttribArray(2); glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, st, (void*)(6 * sizeof(float)));
    glEnableVertexAttribArray(3); glVertexAttribPointer(3, 3, GL_FLOAT, GL_FALSE, st, (void*)(10 * sizeof(float)));
    glBindBuffer(GL_ARRAY_BUFFER, treeInstVbo);
    glEnableVertexAttribArray(4); glVertexAttribPointer(4, 4, GL_FLOAT, GL_FALSE, sizeof(TreeInst), nullptr);
    glEnableVertexAttribArray(5); glVertexAttribPointer(5, 4, GL_FLOAT, GL_FALSE, sizeof(TreeInst), (void*)(4 * sizeof(float)));
    glVertexAttribDivisor(4, 1); glVertexAttribDivisor(5, 1);
    glGenBuffers(1, &g.ibo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g.ibo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(t.idx.size() * sizeof(unsigned)), t.idx.data(), GL_STATIC_DRAW);
  }
  glGenVertexArrays(1, &impVao);
  glBindVertexArray(impVao);
  glBindBuffer(GL_ARRAY_BUFFER, treeInstVbo);
  glEnableVertexAttribArray(4); glVertexAttribPointer(4, 4, GL_FLOAT, GL_FALSE, sizeof(TreeInst), nullptr);
  glEnableVertexAttribArray(5); glVertexAttribPointer(5, 4, GL_FLOAT, GL_FALSE, sizeof(TreeInst), (void*)(4 * sizeof(float)));
  glVertexAttribDivisor(4, 1); glVertexAttribDivisor(5, 1);
  glBindVertexArray(0);
  bakeImpostors();
}

// Photograph every tree once: from twelve directions round it and four from
// above, into one sheet a tree. Colour in one texture; in the other, which
// way each bit faces and how much of the sky the rest of the tree leaves it.
void LandingSite::Impl::bakeImpostors() {
  PerfCpu perfJob("job: land: tree pictures");
  GLint prevFbo = 0, prevProg = 0, prevVao = 0, vp[4], prevDepthFunc = GL_GREATER;
  glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
  glGetIntegerv(GL_CURRENT_PROGRAM, &prevProg);
  glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVao);
  glGetIntegerv(GL_VIEWPORT, vp);
  glGetIntegerv(GL_DEPTH_FUNC, &prevDepthFunc);
  const GLboolean wasBlend = glIsEnabled(GL_BLEND), wasDepth = glIsEnabled(GL_DEPTH_TEST),
                  wasCull = glIsEnabled(GL_CULL_FACE), wasScissor = glIsEnabled(GL_SCISSOR_TEST);
  GLboolean wasDepthMask = GL_TRUE; glGetBooleanv(GL_DEPTH_WRITEMASK, &wasDepthMask);

  const int W = kImpTile * kImpCols, H = kImpTile * kImpRows;
  for (GLuint* t : { &impCol, &impNrm }) {
    glGenTextures(1, t);
    glBindTexture(GL_TEXTURE_2D_ARRAY, *t);
    glTexStorage3D(GL_TEXTURE_2D_ARRAY, 5, GL_RGBA8, W, H, kTreeKinds);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  }
  GLuint bfbo = 0, rbo = 0;
  glGenFramebuffers(1, &bfbo);
  glBindFramebuffer(GL_FRAMEBUFFER, bfbo);
  glGenRenderbuffers(1, &rbo);
  glBindRenderbuffer(GL_RENDERBUFFER, rbo);
  glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT32F, W, H);
  glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, rbo);
  const GLenum two[2] = { GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1 };

  const TreeInst one{ {0, 0, 0, 0}, {1, 0, 0.5f, 1} };
  glBindBuffer(GL_ARRAY_BUFFER, treeInstVbo);
  glBufferData(GL_ARRAY_BUFFER, sizeof(TreeInst), &one, GL_DYNAMIC_DRAW);

  glDisable(GL_BLEND); glDisable(GL_CULL_FACE); glDisable(GL_SCISSOR_TEST);
  glEnable(GL_DEPTH_TEST); glDepthMask(GL_TRUE); glDepthFunc(GL_LESS);
  const U u{progTree};
  glUseProgram(progTree);
  u.i("uBake", 1); u.i("uDepthOnly", 0);
  u.f3("uLod", kTreeLodRef, 1.0f, 1.0f);
  for (int k = 0; k < kTreeKinds; ++k) {
    const TreeGpu& T = tree[k];
    const int sp = k / kTreeVars;
    glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, impCol, 0, k);
    glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, impNrm, 0, k);
    glDrawBuffers(2, two);
    glViewport(0, 0, W, H);
    // empty texels hold the leaf colour, so the edge of a crown does not darken as it shrinks
    const float c0[4] = { kLeafCol[sp][0], kLeafCol[sp][1], kLeafCol[sp][2], 0.0f }, c1[4] = { 0.5f, 1.0f, 0.5f, 1.0f };
    glClearBufferfv(GL_COLOR, 0, c0);
    glClearBufferfv(GL_COLOR, 1, c1);
    glClearDepth(1.0);
    glClear(GL_DEPTH_BUFFER_BIT);
    u.f4("uTree", T.height, T.crownY, T.crownR, kLeafAspect[sp]);
    u.i("uLeafKind", kLeafKind[sp]);
    u.f3("uLod", kTreeLodRef, 1.0f, sp == 0 ? 1.4f : 1.15f);
    u.f3("uLeafCol", kLeafCol[sp][0], kLeafCol[sp][1], kLeafCol[sp][2]);
    u.f3("uBarkCol", kBarkCol[sp][0], kBarkCol[sp][1], kBarkCol[sp][2]);
    glBindVertexArray(T.vao);
    for (int t = 0; t < kImpCols * kImpRows; ++t) {
      const bool top = t >= kImpSide;
      const float az = 6.2831853f * (top ? (float)(t - kImpSide) / 4.0f : (float)t / (float)kImpSide);
      const float el = top ? 0.96f : 0.14f;
      const float f[3] = { std::cos(el) * std::cos(az), std::sin(el), std::cos(el) * std::sin(az) };
      float r[3] = { f[2], 0.0f, -f[0] };
      const float rl = std::sqrt(r[0] * r[0] + r[2] * r[2]); r[0] /= rl; r[2] /= rl;
      const float up[3] = { f[1] * r[2] - f[2] * r[1], f[2] * r[0] - f[0] * r[2], f[0] * r[1] - f[1] * r[0] };
      const float R = T.boundR, cy = T.boundY;
      float M[16] = { r[0] / R, up[0] / R, -f[0] / (2 * R), 0,
                      r[1] / R, up[1] / R, -f[1] / (2 * R), 0,
                      r[2] / R, up[2] / R, -f[2] / (2 * R), 0,
                      -cy * r[1] / R, -cy * up[1] / R, 0.5f + cy * f[1] / (2 * R), 1 };
      glViewport((t % kImpCols) * kImpTile, (t / kImpCols) * kImpTile, kImpTile, kImpTile);
      u.m4("uBakeMat", M);
      u.f3("uBakeDir", f[0], f[1], f[2]);
      glDrawElementsInstancedBaseInstance(GL_TRIANGLES, T.nStem, GL_UNSIGNED_INT, nullptr, 1, 0);
      glDrawElementsInstancedBaseInstance(GL_TRIANGLES, T.cards * 6, GL_UNSIGNED_INT, (void*)((size_t)T.nStem * sizeof(unsigned)), 1, 0);
    }
  }
  u.i("uBake", 0);
  glClearDepth(0.0);
  for (GLuint t : { impCol, impNrm }) { glBindTexture(GL_TEXTURE_2D_ARRAY, t); glGenerateMipmap(GL_TEXTURE_2D_ARRAY); }
  glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prevFbo);
  glDeleteFramebuffers(1, &bfbo);
  glDeleteRenderbuffers(1, &rbo);
  glViewport(vp[0], vp[1], vp[2], vp[3]);
  glUseProgram((GLuint)prevProg);
  glBindVertexArray((GLuint)prevVao);
  glDepthFunc((GLenum)prevDepthFunc);
  glDepthMask(wasDepthMask);
  if (wasBlend) glEnable(GL_BLEND);
  if (!wasDepth) glDisable(GL_DEPTH_TEST);
  if (wasCull) glEnable(GL_CULL_FACE);
  if (wasScissor) glEnable(GL_SCISSOR_TEST);
}

// Where the woods are: provinces a kilometre across broken into stands and
// clearings, with a glade round the landing point so that you arrive looking
// at a forest and not at a trunk.
void LandingSite::Impl::buildForest(const LandInputs& in) {
  PerfCpu perfJob("job: land: forest map");
  forestOn = in.forest > 0.01f && progTree != 0 && progImp != 0;
  treeX = treeZ = 1e30;
  {
    const dvec3 so{ -in.north.x, -in.north.y, -in.north.z };
    auto dot3 = [](const dvec3& a, const dvec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; };
    gJ[0] = dot3(in.east, in.aEast);  gJ[1] = dot3(so, in.aEast);
    gJ[2] = dot3(in.east, in.aSouth); gJ[3] = dot3(so, in.aSouth);
    gOf[0] = in.gO[0]; gOf[1] = in.gO[1];
  }
  for (auto& b : tcount) for (int& c : b) c = 0;
  if (!forestOn) { forest.clear(); return; }
  treeMeshes();
  forest.resize((size_t)kForestN * kForestN);
  const float salt = (float)(in.recipe.seed % 977U) + 300.0f + std::floor(in.siteSeed[0] * 13.0f);
  const float thr = 0.74f - 0.52f * in.forest;
  // The pattern belongs to the region: worked out once, and only cut at this
  // site's own share of forest each time a site takes over.
  if (forestSalt != salt || forestRaw.size() != forest.size()) {
    forestRaw.resize(forest.size());
    forestSalt = salt;
    for (int j = 0; j < kForestN; ++j)
      for (int i = 0; i < kForestN; ++i) {
        const float u = ((float)i + 0.5f) / kForestN, v = ((float)j + 0.5f) / kForestN;
        forestRaw[(size_t)j * kForestN + i] = 0.55f * PNoise(u * 8.0f, v * 8.0f, 8, salt) + 0.30f * PNoise(u * 32.0f, v * 32.0f, 32, salt + 3.0f)
                                            + 0.15f * PNoise(u * 128.0f, v * 128.0f, 128, salt + 7.0f);
      }
  }
  // A place landed on has a glade round it; ground only flown over has none.
  const float gcx = (float)(gOf[0] - std::floor(gOf[0] / kForestM) * kForestM), gcz = (float)(gOf[1] - std::floor(gOf[1] / kForestM) * kForestM);
  for (int j = 0; j < kForestN; ++j)
    for (int i = 0; i < kForestN; ++i) {
      const float u = ((float)i + 0.5f) / kForestN, v = ((float)j + 0.5f) / kForestN;
      float d = std::clamp((forestRaw[(size_t)j * kForestN + i] - thr) / 0.10f, 0.0f, 1.0f); d = d * d * (3.0f - 2.0f * d);
      float g = 1.0f;
      if (in.glade) {
        float wx = u * (float)kForestM - gcx, wz = v * (float)kForestM - gcz;
        wx -= (float)kForestM * std::round(wx / (float)kForestM); wz -= (float)kForestM * std::round(wz / (float)kForestM);
        g = std::clamp((std::sqrt(wx * wx + wz * wz) - 30.0f) / 80.0f, 0.0f, 1.0f); g = g * g * (3.0f - 2.0f * g);
      }
      forest[(size_t)j * kForestN + i] = (unsigned char)(255.0f * d * (0.07f + 0.93f * g) + 0.5f);
    }
  if (!forestTex) glGenTextures(1, &forestTex);
  glBindTexture(GL_TEXTURE_2D, forestTex);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, kForestN, kForestN, 0, GL_RED, GL_UNSIGNED_BYTE, forest.data());
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
}

float LandingSite::Impl::forestAt(double x, double z) const {
  if (forest.empty()) return 0.0f;
  const double gx = gJ[0] * x + gJ[1] * z + gOf[0], gz = gJ[2] * x + gJ[3] * z + gOf[1];
  double u = gx / kForestM * kForestN - 0.5, v = gz / kForestM * kForestN - 0.5;
  const double fu = std::floor(u), fv = std::floor(v);
  const float tx = (float)(u - fu), ty = (float)(v - fv);
  auto at = [&](long i, long j) {
    i %= kForestN; if (i < 0) i += kForestN;
    j %= kForestN; if (j < 0) j += kForestN;
    return (float)forest[(size_t)j * kForestN + (size_t)i] / 255.0f;
  };
  const long i = (long)fu, j = (long)fv;
  const float a = at(i, j) + (at(i + 1, j) - at(i, j)) * tx, b = at(i, j + 1) + (at(i + 1, j + 1) - at(i, j + 1)) * tx;
  return a + (b - a) * ty;
}

// One tree to a 7 m cell at most, where the forest map says so. The same tree
// is the same tree at any distance: near, its mesh; far, its photograph; and
// both for a stretch between, where one fades into the other.
void LandingSite::Impl::scatterTrees(const LandInputs& in, double cx, double cz, const LandingSite& site) {
  PerfCpu perfJob("job: land: scatter trees");
  treeX = cx; treeZ = cz;
  std::vector<TreeInst> bucket[2][kTreeKinds];
  const float slack = kScatterStep * 1.5f;
  auto place = [&](int kind, const TreeInst& q, float dist, float fade0, float fade1) {
    if (dist < fade1 + slack) bucket[0][kind].push_back(q);
    if (dist > fade0 - slack) bucket[1][kind].push_back(q);
  };
  const float cell = 7.0f, salt = (float)(in.seed % 977U) + 500.0f + std::floor(in.siteSeed[1] * 13.0f);
  // Cells of the region's frame, not of the site: a tree is the same tree
  // when the site is built again further on.
  const double gcx = gJ[0] * cx + gJ[1] * cz + gOf[0], gcz = gJ[2] * cx + gJ[3] * cz + gOf[1];
  const double gdet = gJ[0] * gJ[3] - gJ[1] * gJ[2];
  const long i0 = (long)std::floor((gcx - kTreeReach) / cell), i1 = (long)std::floor((gcx + kTreeReach) / cell);
  const long j0 = (long)std::floor((gcz - kTreeReach) / cell), j1 = (long)std::floor((gcz + kTreeReach) / cell);
  for (long j = j0; j <= j1; ++j)
    for (long i = i0; i <= i1; ++i) {
      const float fi = (float)(((i % 4096) + 4096) % 4096), fj = (float)(((j % 4096) + 4096) % 4096);
      const double ux = ((double)i + 0.1 + 0.8 * Hash2(fi, fj, salt + 1.0f)) * cell - gOf[0];
      const double uz = ((double)j + 0.1 + 0.8 * Hash2(fi, fj, salt + 2.0f)) * cell - gOf[1];
      const double x = (gJ[3] * ux - gJ[1] * uz) / gdet, z = (-gJ[2] * ux + gJ[0] * uz) / gdet;
      const double dx = x - cx, dz = z - cz, d2 = dx * dx + dz * dz;
      if (d2 > (double)kTreeReach * kTreeReach) continue;
      const float dens = forestAt(x, z);
      // woods where the map says, and now and then a tree standing alone in the open
      if (Hash2(fi, fj, salt) > std::max(dens * 0.92f, 0.006f)) continue;
      const int l = levelAt(x, z);
      float A[4]; sampleA(l, x, z, A);
      if (A[3] > 0.5f) continue;
      const float sp = std::max(levelSpacing(l), 1.0f);
      const float sx = (sampleH(l, x + sp, z) - sampleH(l, x - sp, z)) / (2.0f * sp);
      const float sz = (sampleH(l, x, z + sp) - sampleH(l, x, z - sp)) / (2.0f * sp);
      if (sx * sx + sz * sz > 0.85f * 0.85f) continue;
      // Higher is colder: palms in the valley, spruce up the slope, nothing past the tree line.
      const float alt = site.Height(x, z);
      if (in.snowOn && alt > in.treeLine + 200.0f * (Hash2(fi, fj, salt + 12.0f) - 0.5f)) continue;
      const int species = TreeSpeciesFor(in.warmth - in.lapse * alt + (Hash2(fi, fj, salt + 4.0f) - 0.5f) * 0.16f);
      const int var = std::min((int)(Hash2(fi, fj, salt + 5.0f) * (float)kTreeVars), kTreeVars - 1);
      TreeInst q;
      q.pos[0] = (float)x; q.pos[1] = site.Height(x, z) - 0.15f; q.pos[2] = (float)z;
      q.pos[3] = Hash2(fi, fj, salt + 6.0f) * 100.0f;
      // Taller in the heart of a wood than at its edge; now and then a giant, more often a youngster.
      const float u7 = Hash2(fi, fj, salt + 7.0f);
      float size = 0.55f + 0.75f * u7 * u7 + (u7 > 0.94f ? 0.35f : 0.0f);
      if (Hash2(fi, fj, salt + 10.0f) < 0.18f) size *= 0.45f;
      q.par[0] = size * (dens > 0.05f ? 0.55f + 0.65f * dens * dens : 1.0f);
      q.par[1] = 6.2831853f * Hash2(fi, fj, salt + 8.0f);
      q.par[2] = Hash2(fi, fj, salt + 9.0f);
      q.par[3] = 0.80f + 0.45f * Hash2(fi, fj, salt + 11.0f);
      place(species * kTreeVars + var, q, (float)std::sqrt(d2), kTreeFade0, kTreeFade1);
    }
  // Bushes: thickest along the edge of a wood, some under it, a few in the open.
  {
    const float bc = 3.5f;
    const long a0 = (long)std::floor((cx - kBushReach) / bc), a1 = (long)std::floor((cx + kBushReach) / bc);
    const long b0 = (long)std::floor((cz - kBushReach) / bc), b1 = (long)std::floor((cz + kBushReach) / bc);
    for (long j = b0; j <= b1; ++j)
      for (long i = a0; i <= a1; ++i) {
        const float fi = (float)i, fj = (float)j;
        const double x = ((double)i + Hash2(fi, fj, salt + 21.0f)) * bc, z = ((double)j + Hash2(fi, fj, salt + 22.0f)) * bc;
        const double dx = x - cx, dz = z - cz, d2 = dx * dx + dz * dz;
        if (d2 > (double)kBushReach * kBushReach) continue;
        const float dens = forestAt(x, z);
        const float clump = VNoise((float)x / 18.0f, (float)z / 18.0f, salt + 23.0f);
        const float p = (0.02f + 0.55f * dens * (1.0f - dens) * 4.0f + 0.22f * dens) * (0.3f + 1.4f * clump);
        if (Hash2(fi, fj, salt + 20.0f) > p) continue;
        const int l = levelAt(x, z);
        float A[4]; sampleA(l, x, z, A);
        if (A[3] > 0.5f) continue;
        TreeInst q;
        q.pos[0] = (float)x; q.pos[1] = site.Height(x, z) - 0.05f; q.pos[2] = (float)z;
        if (in.snowOn && q.pos[1] > in.treeLine + 150.0f) continue;
        q.pos[3] = Hash2(fi, fj, salt + 24.0f) * 100.0f;
        const float u = Hash2(fi, fj, salt + 25.0f);
        q.par[0] = 0.35f + 1.3f * u * u;
        q.par[1] = 6.2831853f * Hash2(fi, fj, salt + 26.0f);
        q.par[2] = Hash2(fi, fj, salt + 27.0f);
        q.par[3] = 0.9f + 0.6f * Hash2(fi, fj, salt + 28.0f);
        const int var = std::min((int)(Hash2(fi, fj, salt + 29.0f) * (float)kTreeVars), kTreeVars - 1);
        place(kBush * kTreeVars + var, q, (float)std::sqrt(d2), kBushFade0, kBushFade1);
      }
  }
  // Photographs nearest first. A tree in front then hides the ones behind it
  // before they are lit, where in the order of the grid each pixel of a wood's
  // edge was lit once for every tree in line behind it. The picture is the
  // same: nothing here is blended.
  auto distOf = [&](const TreeInst& q) { const double dx = q.pos[0] - cx, dz = q.pos[2] - cz; return (float)std::sqrt(dx * dx + dz * dz); };
  for (int k = 0; k < kTreeKinds; ++k) {
    std::vector<TreeInst>& B = bucket[1][k];
    std::sort(B.begin(), B.end(), [&](const TreeInst& a, const TreeInst& b) { return distOf(a) < distOf(b); });
    int at = 0;
    for (int b = 0; b < kImpBands; ++b) {
      while (at < (int)B.size() && distOf(B[(size_t)at]) < kImpBandEdge[b]) ++at;
      tband[k][b] = at;
    }
    tband[k][kImpBands] = (int)B.size();
  }
  std::vector<TreeInst>& all = tinst;
  all.clear();
  for (int b = 0; b < 2; ++b)
    for (int k = 0; k < kTreeKinds; ++k) {
      tfirst[b][k] = (int)all.size();
      tcount[b][k] = (int)bucket[b][k].size();
      all.insert(all.end(), bucket[b][k].begin(), bucket[b][k].end());
    }
  tmesh = 0;
  for (int k = 0; k < kTreeKinds; ++k) tmesh += tcount[0][k];
  glBindBuffer(GL_ARRAY_BUFFER, treeInstVbo);
  // room after the scatter for two picks of the real meshes: the ones a shadow map needs, and the ones in view
  glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)((all.size() + 2 * (size_t)tmesh + 1) * sizeof(TreeInst)), nullptr, GL_DYNAMIC_DRAW);
  if (!all.empty()) glBufferSubData(GL_ARRAY_BUFFER, 0, (GLsizeiptr)(all.size() * sizeof(TreeInst)), all.data());
  if (std::getenv("LAND_TREE_DEBUG")) {
    std::cerr << "[trees] leaves/stem triangles:";
    for (int k = 0; k < kTreeKinds; k += kTreeVars) std::cerr << ' ' << tree[k].cards << '/' << tree[k].nStem / 3;
    int n0 = 0, n1 = 0;
    for (int k = 0; k < kTreeKinds; ++k) { n0 += tcount[0][k]; n1 += tcount[1][k]; }
    std::cerr << "\n[trees] " << n0 << " as meshes, " << n1 << " as photographs\n";
  }
}

void LandingSite::Impl::meshes() {
  PerfCpu perfJob("job: land: meshes");
  if (gridVao) return;
  glGenVertexArrays(1, &vaoTri);
  glGenFramebuffers(1, &fbo);
  // One grid, shared by every ring; a ring is this grid scaled.
  const int V = kGridN + 1, half = kGridN / 2;
  std::vector<float> verts; verts.reserve((size_t)V * V * 2);
  for (int j = 0; j < V; ++j) for (int i = 0; i < V; ++i) { verts.push_back((float)(i - half)); verts.push_back((float)(j - half)); }
  std::vector<unsigned> full, ring;
  const int kBlk = kGridN / 8;
  for (int bj = 0; bj < 8; ++bj) for (int bi = 0; bi < 8; ++bi) {
    const int B = bj * 8 + bi;
    blkFirst[0][B] = (GLsizei)full.size(); blkFirst[1][B] = (GLsizei)ring.size();
    for (int j = bj * kBlk; j < (bj + 1) * kBlk; ++j) for (int i = bi * kBlk; i < (bi + 1) * kBlk; ++i) {
      const unsigned a = (unsigned)(j * V + i), b = a + 1, c = a + (unsigned)V, e = c + 1;
      const unsigned q[6] = { a, c, b, b, c, e };
      full.insert(full.end(), q, q + 6);
      const int ci = i - half, cj = j - half;
      const bool hole = ci >= -kHoleHalf && ci < kHoleHalf && cj >= -kHoleHalf && cj < kHoleHalf;
      if (!hole) ring.insert(ring.end(), q, q + 6);
    }
    blkCount[0][B] = (GLsizei)full.size() - blkFirst[0][B]; blkCount[1][B] = (GLsizei)ring.size() - blkFirst[1][B];
  }
  nFull = (GLsizei)full.size(); nRing = (GLsizei)ring.size();
  glGenVertexArrays(1, &gridVao);
  glBindVertexArray(gridVao);
  glGenBuffers(1, &gridVbo);
  glBindBuffer(GL_ARRAY_BUFFER, gridVbo);
  glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(verts.size() * sizeof(float)), verts.data(), GL_STATIC_DRAW);
  glEnableVertexAttribArray(0);
  glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
  glGenBuffers(1, &iboFull);
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, iboFull);
  glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(full.size() * sizeof(unsigned)), full.data(), GL_STATIC_DRAW);
  glGenBuffers(1, &iboRing);
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, iboRing);
  glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(ring.size() * sizeof(unsigned)), ring.data(), GL_STATIC_DRAW);

  glGenBuffers(1, &instVbo);
  auto makeRock = [&](RockMesh& r, int sub, unsigned seed) {
      const MeshData m = MakeRock(sub, seed);
      glGenVertexArrays(1, &r.vao);
      glBindVertexArray(r.vao);
      glGenBuffers(1, &r.vbo);
      glBindBuffer(GL_ARRAY_BUFFER, r.vbo);
      glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(m.v.size() * sizeof(float)), m.v.data(), GL_STATIC_DRAW);
      glEnableVertexAttribArray(0);
      glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 6 * sizeof(float), nullptr);
      glEnableVertexAttribArray(1);
      glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 6 * sizeof(float), (void*)(3 * sizeof(float)));
      glGenBuffers(1, &r.ibo);
      glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, r.ibo);
      glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(m.idx.size() * sizeof(unsigned)), m.idx.data(), GL_STATIC_DRAW);
      r.count = (GLsizei)m.idx.size();
      glBindBuffer(GL_ARRAY_BUFFER, instVbo);
      for (GLuint a = 0; a < 3; ++a) {
        glEnableVertexAttribArray(2 + a);
        glVertexAttribPointer(2 + a, 4, GL_FLOAT, GL_FALSE, sizeof(RockInst), (void*)(size_t)(a * 16));
        glVertexAttribDivisor(2 + a, 1);
      }
  };
  for (int l = 0; l < kRockLods; ++l)
    for (int v = 0; v < kRockVars; ++v) {
      const unsigned seed = (unsigned)(v * 7 + l * 131 + 5);
      makeRock(rock[l][v], l + 1, seed);
      for (int d = 0; d < l; ++d) makeRock(rockLo[l][v][d], d + 1, seed);
    }
  glBindVertexArray(0);

  glGenFramebuffers(1, &shadowFbo);
  for (int c = 0; c < 3; ++c) {
    glGenTextures(1, &shadowTex[c]);
    glBindTexture(GL_TEXTURE_2D, shadowTex[c]);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_DEPTH_COMPONENT32F, kShadowRes, kShadowRes);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
  }
}

void LandingSite::Impl::target(int w, int h, int gw, int gh) {
  if (landFbo && w == landW && h == landH && gw == landGW && gh == landGH) return;
  landGW = gw; landGH = gh;
  if (landCol)   glDeleteTextures(1, &landCol);
  if (landDist)  glDeleteTextures(1, &landDist);
  if (landDepth) glDeleteTextures(1, &landDepth);
  if (!landFbo)  glGenFramebuffers(1, &landFbo);
  auto mk = [&](GLenum internal, GLenum filter) {
    GLuint t = 0;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexStorage2D(GL_TEXTURE_2D, 1, internal, gw, gh);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, (GLint)filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, (GLint)filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return t;
  };
  landCol   = mk(GL_RGBA16F, GL_NEAREST);
  landDist  = mk(GL_R32F, GL_NEAREST);
  landDepth = mk(GL_DEPTH_COMPONENT32F, GL_NEAREST);
  glBindFramebuffer(GL_FRAMEBUFFER, landFbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, landCol, 0);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, landDist, 0);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, landDepth, 0);
  if (skyTex) glDeleteTextures(1, &skyTex);
  if (!skyFbo) glGenFramebuffers(1, &skyFbo);
  glGenTextures(1, &skyTex);
  glBindTexture(GL_TEXTURE_2D, skyTex);
  glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA16F, (w + 1) / 2, (h + 1) / 2);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  if (frontTex) glDeleteTextures(1, &frontTex);
  glGenTextures(1, &frontTex);
  glBindTexture(GL_TEXTURE_2D, frontTex);
  glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA16F, (w + 1) / 2, (h + 1) / 2);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glBindFramebuffer(GL_FRAMEBUFFER, skyFbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, skyTex, 0);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, frontTex, 0);
  {
    const int hw = (w + 1) / 2, hh = (h + 1) / 2, qw = (hw + 1) / 2, qh = (hh + 1) / 2;
    auto mk2 = [&](GLuint& t, GLenum internal, int tw, int th, GLenum filter) {
      if (t) glDeleteTextures(1, &t);
      glGenTextures(1, &t);
      glBindTexture(GL_TEXTURE_2D, t);
      glTexStorage2D(GL_TEXTURE_2D, 1, internal, tw, th);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, (GLint)filter);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, (GLint)filter);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    };
    mk2(skyOk, GL_RG8, hw, hh, GL_LINEAR);       mk2(okOld, GL_RG8, hw, hh, GL_LINEAR);
    mk2(skyOld, GL_RGBA16F, hw, hh, GL_LINEAR);  mk2(frontOld, GL_RGBA16F, hw, hh, GL_LINEAR);
    mk2(skyQ, GL_RGBA16F, qw, qh, GL_NEAREST);   mk2(frontQ, GL_RGBA16F, qw, qh, GL_NEAREST);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT2, GL_TEXTURE_2D, skyOk, 0);
    if (!skyQFbo) glGenFramebuffers(1, &skyQFbo);
    glBindFramebuffer(GL_FRAMEBUFFER, skyQFbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, skyQ, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, frontQ, 0);
    skyKeep.valid = false;
  }
  if (spaceTex) glDeleteTextures(1, &spaceTex);
  if (!spaceFbo) glGenFramebuffers(1, &spaceFbo);
  glGenTextures(1, &spaceTex);
  glBindTexture(GL_TEXTURE_2D, spaceTex);
  glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA16F, (w + 1) / 2, (h + 1) / 2);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glBindFramebuffer(GL_FRAMEBUFFER, spaceFbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, spaceTex, 0);
  landW = w; landH = h;
}

int LandingSite::Impl::levelAt(double x, double z) const {
  int l = 0;
  while (l < levels - 1 && lvDist(l, x, z) > lvHalf(l) * 0.90) ++l;
  return l;
}
float LandingSite::Impl::sampleH(int l, double x, double z) const {
  if (cpuH.empty()) return 0.0f;
  const double s = (double)levelSpacing(l);
  double px = x / s + kTexN * 0.5 - 0.5, pz = z / s + kTexN * 0.5 - 0.5;
  int ix, iz, ix1, iz1;
  if (fol.on) {                         // the window is wrapped in the texture
    const double fxl = std::floor(px), fzl = std::floor(pz);
    ix = (int)(((long long)fxl % kTexN + kTexN) % kTexN); iz = (int)(((long long)fzl % kTexN + kTexN) % kTexN);
    ix1 = (ix + 1) % kTexN; iz1 = (iz + 1) % kTexN;
    px = px - fxl + ix; pz = pz - fzl + iz;
  } else {
    px = std::clamp(px, 0.0, (double)kTexN - 1.001); pz = std::clamp(pz, 0.0, (double)kTexN - 1.001);
    ix = (int)px; iz = (int)pz; ix1 = ix + 1; iz1 = iz + 1;
  }
  const float fx = (float)(px - ix), fz = (float)(pz - iz);
  const float* b = &cpuH[(size_t)l * kTexN * kTexN];
  const float a = b[(size_t)iz * kTexN + ix], c = b[(size_t)iz * kTexN + ix1];
  const float d = b[(size_t)iz1 * kTexN + ix], e = b[(size_t)iz1 * kTexN + ix1];
  return (a + (c - a) * fx) + ((d + (e - d) * fx) - (a + (c - a) * fx)) * fz;
}
void LandingSite::Impl::sampleA(int l, double x, double z, float out[4]) const {
  const double s = (double)levelSpacing(l);
  int ix, iz;
  if (fol.on) {
    ix = (int)(((long long)std::floor(x / s + kTexN * 0.5) % kTexN + kTexN) % kTexN);
    iz = (int)(((long long)std::floor(z / s + kTexN * 0.5) % kTexN + kTexN) % kTexN);
  } else {
    ix = std::clamp((int)(x / s + kTexN * 0.5), 0, kTexN - 1);
    iz = std::clamp((int)(z / s + kTexN * 0.5), 0, kTexN - 1);
  }
  const unsigned char* p = &cpuA[((size_t)l * kTexN * kTexN + (size_t)iz * kTexN + ix) * 4];
  for (int k = 0; k < 4; ++k) out[k] = (float)p[k] / 255.0f;
}

float LandingSite::Height(double x, double z) const {
  if (!impl || !ready) return 0.0f;
  // Cross-fade between levels the way the shaders do, so the walker's feet
  // meet the ground that is drawn.
  int l = 0;
  while (l < impl->levels - 1 && impl->lvDist(l, x, z) > impl->lvHalf(l) * 0.94) ++l;
  float h = impl->sampleH(l, x, z);
  if (l < impl->levels - 1) {
    const double t = std::clamp((impl->lvDist(l, x, z) / impl->lvHalf(l) - 0.80) / 0.14, 0.0, 1.0);
    const float fade = (float)(t * t * (3.0 - 2.0 * t));
    if (fade > 0.0f) h += (impl->sampleH(l + 1, x, z) - h) * fade;
  }
  return h;
}

double LandingSite::WalkLimit() const {
  if (!impl) return 100.0;
  if (impl->fol.on) return 1.5 * FollowReach();
  return 0.5 * kTexN * (double)impl->levelSpacing(impl->levels - 1) * 0.5;
}
bool   LandingSite::Following() const { return impl && ready && impl->fol.on; }
double LandingSite::FollowReach() const { return std::min(40000.0, 0.12 * in.radiusM); }
void   LandingSite::RegionOf(double x, double z, double g[2]) const {
  g[0] = g[1] = 0.0;
  if (!impl) return;
  g[0] = impl->gJ[0] * x + impl->gJ[1] * z + impl->gOf[0];
  g[1] = impl->gJ[2] * x + impl->gJ[3] * z + impl->gOf[1];
}
bool LandingSite::Impl::aux() {
  if (!auxTried) {
    auxTried = true;
    progAux = LinkProgram({ CompileStage(GL_VERTEX_SHADER, kTriVS, "tri"),
                            CompileStage(GL_FRAGMENT_SHADER, ReadWithIncludes("src/shaders/landGenFrag.glsl"), "landGenFrag") }, "gen (strips)");
    glGenFramebuffers(1, &fboAux);
  }
  return progAux != 0;
}
void LandingSite::Impl::folClear() {
  auto delTex = [](GLuint& t) { PoolGive(t); };
  for (int l = 0; l < kMaxLevels; ++l) {
    delTex(fol.rawH[l]); delTex(fol.rawA[l]);
    for (int k = 0; k < 4; ++k) delTex(fol.view[k][l]);
  }
  delTex(fol.tmpS); delTex(fol.mtnTex); delTex(fol.hgtTex);
  for (FolPend& p : fol.pend) {
    if (p.fence) glDeleteSync(p.fence);
    if (!p.pboH.empty()) glDeleteBuffers((GLsizei)p.pboH.size(), p.pboH.data());
    if (!p.pboA.empty()) glDeleteBuffers((GLsizei)p.pboA.size(), p.pboA.data());
  }
  fol = Fol{};
}
void LandingSite::SetMountains(const std::vector<float>& map, double cellM, const double o[2]) {
  if (!impl || map.size() != (size_t)kLandMtnN * kLandMtnN) return;
  in.mtnMap = map; in.mtnCell = cellM; in.mtnO[0] = o[0]; in.mtnO[1] = o[1];
  if (impl->fol.mtnTex) {
    GLint was = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &was);
    glBindTexture(GL_TEXTURE_2D, impl->fol.mtnTex);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, kLandMtnN, kLandMtnN, GL_RED, GL_FLOAT, map.data());
    glBindTexture(GL_TEXTURE_2D, (GLuint)was);
  }
}

// The site that stands goes: kept in memory if it was landed on, else freed.
void LandingSite::dropStanding() {
  if (!impl) return;
  Impl& m = *impl;
  auto delTex = [](GLuint& t) { PoolGive(t); };
  if (ready && m.key != 0 && m.used && !m.fol.on) {
    // A site you stood on is kept for a while: coming back to it costs nothing.
    // One that was only built ahead and never landed on is not: each is about 150 MB.
    Impl::Kept k;
    k.key = m.key; k.arrH = m.arrH; k.arrA = m.arrA; k.arrN = m.arrN; k.arrS = m.arrS;
    k.cpuH = std::move(m.cpuH); k.cpuA = std::move(m.cpuA);
    k.levels = m.levels; k.hMin = m.hMin; k.hMax = m.hMax;
    m.arrH = m.arrA = m.arrN = m.arrS = 0;
    m.kept.push_back(std::move(k));
    while ((int)m.kept.size() > kKeptSites) {
      Impl::Kept& o = m.kept.front();
      delTex(o.arrH); delTex(o.arrA); delTex(o.arrN); delTex(o.arrS);
      m.kept.erase(m.kept.begin());
    }
  }
  delTex(m.arrH); delTex(m.arrA); delTex(m.arrN); delTex(m.arrS);
  m.folClear();
  m.cpuH.clear(); m.cpuH.shrink_to_fit(); m.cpuA.clear(); m.cpuA.shrink_to_fit();
  m.inst.clear();
  m.sunBaked = false; m.sunStep = -1; m.sunRow = 0; m.sClear = false; m.rockX = 1e30; m.treeX = m.treeZ = 1e30; for (auto& k : m.keep) k = {}; m.shadowFrame = 0;
  if (m.weatherGlobe != 1) m.weatherHalf = -1.0;     // the globe's cloud map is the planet's, not the site's: it stays
  m.key = 0; m.used = false;
  ready = false;
}

// The site being built, or built and waiting, is given up.
void LandingSite::CancelNext() {
  if (!impl) return;
  Impl& m = *impl;
  auto delTex = [](GLuint& t) { PoolGive(t); };
  if (m.co) { m.co.destroy(); m.co = {}; }
  m.rbClear();
  for (int i = 0; i < 2; ++i) { delTex(m.texH[i]); delTex(m.texA[i]); delTex(m.texS[i]); }
  delTex(m.parentS); delTex(m.mtnTex); delTex(m.hgtTex);
  delTex(m.refH); delTex(m.refA); delTex(m.parentRA); delTex(m.parentRH);
  for (int i = 0; i < 3; ++i) { delTex(m.hH[i]); delTex(m.hA[i]); }
  for (int i = 0; i < 2; ++i) delTex(m.hS[i]);
  delTex(m.parentH); delTex(m.parentA); delTex(m.texDelta); delTex(m.texFlow);
  if (m.bldKept && m.bldDone) {                 // one taken out of memory and not used after all: back it goes
    m.kept.push_back(std::move(m.bld));
  } else {
    delTex(m.bld.arrH); delTex(m.bld.arrA); delTex(m.bld.arrN); delTex(m.bld.arrS);
    for (int l = 0; l < kMaxLevels; ++l) { delTex(m.bld.rawH[l]); delTex(m.bld.rawA[l]); }
  }
  m.bld = {};
  m.bldDone = m.bldAuto = m.bldKept = false;
}

void LandingSite::Destroy() {
  CancelNext();
  dropStanding();
  PoolFree();
}

// ─── Generation ──────────────────────────────────────────────────────────────
double LandingSite::TopHalfExtentM(double R) {
  int L = 2;
  while (L < kMaxLevels && 0.5 * kTexN * kSpacing0 * std::pow(4.0, L) <= 0.45 * R) ++L;
  return 0.5 * kTexN * kSpacing0 * std::pow(4.0, L - 1);
}
void LandingSite::Impl::genUniforms(const U& g, const LandInputs& in, int L) {
  Impl& m = *this;
  const double R = in.radiusM;
  const SurfaceRecipe& r = in.recipe;
  const float reliefM = (float)(R * 0.004 * std::clamp((double)r.relief, 0.3, 2.0));
  // The globe's finest features are about an eightieth of the radius across;
  // everything smaller is the site's to add.
  const float lambda0 = (float)std::min(R / 80.0, 0.5 * kTexN * (double)m.levelSpacing(L - 1));

  g.f("uSeed", (float)(r.seed % 100003U) + 1.0f);
  g.f3("uSiteSeed", in.siteSeed[0], in.siteSeed[1], in.siteSeed[2]);
  g.f4("uTerrain", r.continents, r.continentScale, r.mountains, r.mountainScale);
  g.f4("uDetail",  r.roughness, r.relief, r.bands, r.bandCount);
  g.f4("uCrater",  r.craters, r.craterSize, r.craterDepth, r.storms);
  g.f4("uLiquid",  r.liquid ? 1.0f : 0.0f, r.seaLevel, r.liquidDepth, r.ice);
  g.f4("uGround",  r.erosion, r.sediment, r.rocks, in.hasAir ? 1.0f : 0.0f);
  g.f3("uP0", (float)in.p0.x, (float)in.p0.y, (float)in.p0.z);
  g.f3("uE",  (float)in.east.x, (float)in.east.y, (float)in.east.z);
  g.f3("uNn", (float)in.north.x, (float)in.north.y, (float)in.north.z);
  g.f("uRadiusM", (float)R);
  g.f("uReliefM", reliefM);
  g.f("uLambda0", lambda0);
  g.f("uOcean", (in.ocean && !in.picSea) ? 1.0f : 0.0f);
  g.f3("uAE", (float)in.aEast.x, (float)in.aEast.y, (float)in.aEast.z);
  g.f3("uAS", (float)in.aSouth.x, (float)in.aSouth.y, (float)in.aSouth.z);
  g.f2("uGO", (float)in.gO[0], (float)in.gO[1]);
  g.i("uPic", 11); g.i("uPicSea", in.picSea ? 1 : 0);
  g.i("uQuick", in.quick ? 1 : 0);
  g.f("uLift", (float)(120.0 * R / 6.371e6 * std::clamp((double)r.relief, 0.3, 2.0)));
  g.f("uMtnCell", (float)std::max(in.mtnCell, 1.0)); g.f2("uMtnO", (float)in.mtnO[0], (float)in.mtnO[1]);
  g.f("uN", (float)kTexN);
  g.f("uAreaK", 1.0f);
  g.i("uParentH", 0); g.i("uParentA", 1); g.i("uSrcH", 2); g.i("uSrcA", 3);
  g.i("uDelta", 4); g.i("uFlowI", 5); g.i("uArrH", 6); g.i("uArrS", 7);
  g.i("uStream", 8); g.i("uMtnMap", 9); g.i("uParentS", 10);
  // Running water needs air; without it mountains are worn by impacts and by their own weight.
  const float water = in.hasAir ? std::clamp(r.erosion * 1.6f, 0.0f, 1.0f) : 0.0f;
  const bool  dry   = !in.hasAir;
  g.f("uMtnSpan", (float)(kTexN * (double)m.levelSpacing(L - 1)));
  g.f4("uMtn", in.mtnFromMap ? 1.0f : 0.0f, reliefM * 0.10f * (float)std::sqrt(6.371e6 / std::max(R, 1.0e5)) * (dry ? 1.6f : 1.0f), water, dry ? 1.0f : 0.0f);
  const bool hgtOn = in.hgt && in.hgtN > 0;
  g.i("uHgt", 12); g.i("uHgtOn", hgtOn ? 1 : 0);
  g.f("uHgtCell", (float)std::max(in.hgtCell, 1.0)); g.f2("uHgtO", (float)in.hgtO[0], (float)in.hgtO[1]);
  g.f("uHgtLam", in.hgtLam);
  g.f("uHgtCell2", (float)in.hgtCell2); g.f2("uHgtO2", (float)in.hgtO2[0], (float)in.hgtO2[1]);
  g.f("uPicRelief", in.readTex ? in.picRelief * reliefM * 0.10f * (float)std::sqrt(6.371e6 / std::max(R, 1.0e5)) * 1.6f : 0.0f);
  g.i("uFollow", in.follow ? 1 : 0); g.i("uTor", 0);
  g.f2("uWinC", 0.0f, 0.0f); g.f("uWinHalf", 0.0f); g.f("uReach", 0.0f);
}
LandingSite::Impl::BuildTask LandingSite::Impl::buildCo(LandInputs in) {
  Impl& m = *this;
  Impl::Kept& b = m.bld;
  const double R = in.radiusM;
  int L = 2;
  while (L < kMaxLevels && 0.5 * kTexN * kSpacing0 * std::pow(4.0, L) <= 0.45 * R) ++L;
  b.levels = L;

  for (int i = 0; i < 2; ++i) {
    m.texH[i] = MakeTex2D(GL_R32F, kTexN, GL_LINEAR);
    m.texA[i] = MakeTex2D(GL_RGBA16F, kTexN, GL_LINEAR);
  }
  if (!in.quick) for (int i = 0; i < 2; ++i) m.texS[i] = MakeTex2D(GL_R32F, kTexN, GL_LINEAR);
  // LAND_FAST: 1 = valleys cut at half size on the coarse levels, 2 = one round of rain instead of two (3 = both, the default; 0 = the old full erosion)
  static const int fast = std::getenv("LAND_FAST") ? std::atoi(std::getenv("LAND_FAST")) : 3;
  const int Nh = kTexN / 2;
  if (!in.quick) m.parentS  = MakeTex2D(GL_R32F, (fast & 1) ? Nh : kTexN, GL_LINEAR);
  if ((fast & 1) && !in.quick) {
    for (int i = 0; i < 3; ++i) { m.hH[i] = MakeTex2D(GL_R32F, Nh, GL_LINEAR); m.hA[i] = MakeTex2D(GL_RGBA16F, Nh, GL_LINEAR); }
    for (int i = 0; i < 2; ++i) m.hS[i] = MakeTex2D(GL_R32F, Nh, GL_LINEAR);
  }
  m.mtnTex   = MakeTex2D(GL_R32F, kLandMtnN, GL_LINEAR);
  {
    std::vector<float> mm((size_t)kLandMtnN * kLandMtnN, 0.0f);
    if (in.mtnFromMap && in.mtnMap.size() == mm.size()) mm = in.mtnMap;
    glBindTexture(GL_TEXTURE_2D, m.mtnTex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, kLandMtnN, kLandMtnN, GL_RED, GL_FLOAT, mm.data());
  }
  m.parentH  = MakeTex2D(GL_R32F, kTexN, GL_LINEAR);
  m.parentA  = MakeTex2D(GL_RGBA16F, kTexN, GL_LINEAR);
  if (!in.quick) {
    m.refH = MakeTex2D(GL_R32F, kTexN, GL_NEAREST);
    m.refA = MakeTex2D(GL_RGBA16F, kTexN, GL_LINEAR);
    m.parentRA = MakeTex2D(GL_RGBA16F, kTexN, GL_LINEAR);
    m.parentRH = MakeTex2D(GL_R32F, kTexN, GL_LINEAR);
    m.texDelta = MakeTex2D(GL_R32I, kTexN, GL_NEAREST);
    m.texFlow  = MakeTex2D(GL_R32I, kTexN, GL_NEAREST);
  }
  // (a new texture is cleared by the GPU as it is made: a pause between the
  // large ones, so a first site does not make them all in one frame)
  co_yield 0;
  b.arrH = MakeArray(GL_R32F, kTexN, L);
  b.arrA = MakeArray(GL_RGBA8, kTexN, L);
  co_yield 0;
  b.arrN = MakeArray(GL_RGBA16F, kTexN, L);
  co_yield 0;
  b.arrS = MakeArray(GL_R16F, kTexN, L);
  { const float one = 1.0f; glClearTexImage(b.arrS, 0, GL_RED, GL_FLOAT, &one); }   // no shadow yet: here, in a step with a budget, not on the site's first frame
  for (GLuint t : { b.arrH, b.arrA, b.arrN, b.arrS }) {
    glBindTexture(GL_TEXTURE_2D_ARRAY, t);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, in.follow ? GL_REPEAT : GL_MIRRORED_REPEAT);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, in.follow ? GL_REPEAT : GL_MIRRORED_REPEAT);
  }
  if (in.follow) for (int l = 0; l < L; ++l) {
    co_yield 0;
    b.rawH[l] = MakeTex2D(GL_R32F, kTexN, GL_LINEAR);
    b.rawA[l] = MakeTex2D(GL_RGBA16F, kTexN, GL_LINEAR);
    for (GLuint t : { b.rawH[l], b.rawA[l] }) {
      glBindTexture(GL_TEXTURE_2D, t);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    }
  }
  if (!m.drops) {
    glGenBuffers(1, &m.drops);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, m.drops);
    glBufferData(GL_SHADER_STORAGE_BUFFER, (GLsizeiptr)kDroplets * 32, nullptr, GL_DYNAMIC_COPY);
  }

  if (in.follow) co_yield 0;
  const SurfaceRecipe& r = in.recipe;
  const U g{m.progGen};
  glUseProgram(m.progGen);
  m.genUniforms(g, in, L);
  const float water = in.hasAir ? std::clamp(r.erosion * 1.6f, 0.0f, 1.0f) : 0.0f;
  const bool  dry   = !in.hasAir;
  glActiveTexture(GL_TEXTURE9); glBindTexture(GL_TEXTURE_2D, m.mtnTex);

  if (in.hgt && in.hgtN > 0 && in.hgt->size() == (size_t)in.hgtN * in.hgtN * 2) {
    PoolGive(m.hgtTex);
    m.hgtTex = MakeTex2D(GL_RG32F, in.hgtN, GL_NEAREST);
    glBindTexture(GL_TEXTURE_2D, m.hgtTex);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, in.hgtN, in.hgtN, GL_RG, GL_FLOAT, in.hgt->data());
  }
  auto enter = [&]() {
    glDisable(GL_BLEND); glDisable(GL_DEPTH_TEST); glDisable(GL_CULL_FACE); glDisable(GL_SCISSOR_TEST);
    glBindVertexArray(m.vaoTri);
    glViewport(0, 0, kTexN, kTexN);
    glActiveTexture(GL_TEXTURE9); glBindTexture(GL_TEXTURE_2D, m.mtnTex);
    glActiveTexture(GL_TEXTURE11); glBindTexture(GL_TEXTURE_2D, (GLuint)(in.readTex ? in.readTex : in.planetTex));
    glActiveTexture(GL_TEXTURE12); glBindTexture(GL_TEXTURE_2D, m.hgtTex);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, m.drops);
  };
  enter();
  const U e{m.progErode};
  glUseProgram(m.progErode);
  e.i("uH", 0);
  e.f("uSeedE", (float)(in.seed % 9973U) * 0.37f);

  glBindVertexArray(m.vaoTri);
  glViewport(0, 0, kTexN, kTexN);
  const GLenum two[2] = { GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1 };
  const GLenum three[3] = { GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1, GL_COLOR_ATTACHMENT2 };
  const GLint zero = 0;
  auto bind2D = [](int unit, GLuint t) { glActiveTexture(GL_TEXTURE0 + (GLenum)unit); glBindTexture(GL_TEXTURE_2D, t); };
  auto pass = [&](int mode, int cur) {      // reads level textures [cur], writes [1 - cur]
    glBindFramebuffer(GL_FRAMEBUFFER, m.fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m.texH[1 - cur], 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, m.texA[1 - cur], 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT2, GL_TEXTURE_2D, 0, 0);
    glDrawBuffers(2, two);
    glUseProgram(m.progGen);
    g.i("uMode", mode);
    bind2D(0, m.parentH); bind2D(1, m.parentA); bind2D(2, m.texH[cur]); bind2D(3, m.texA[cur]);
    bind2D(4, m.texDelta); bind2D(5, m.texFlow);
    glDrawArrays(GL_TRIANGLES, 0, 3);
  };

  auto spass = [&](int mode, int cur, int scur) {   // as pass, and drainage [scur] -> [1 - scur]
    glBindFramebuffer(GL_FRAMEBUFFER, m.fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m.texH[1 - cur], 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, m.texA[1 - cur], 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT2, GL_TEXTURE_2D, m.texS[1 - scur], 0);
    glDrawBuffers(3, three);
    glUseProgram(m.progGen);
    g.i("uMode", mode);
    bind2D(2, m.texH[cur]); bind2D(3, m.texA[cur]); bind2D(8, m.texS[scur]); bind2D(10, m.parentS);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT2, GL_TEXTURE_2D, 0, 0);
  };
  const float erosion = std::clamp(r.erosion, 0.0f, 1.0f);
  // How many pauses the whole build has, so that Progress() can say how far along it is.
  // Begun from high up, a following site is made only as fine as is any use
  // from there: the finer levels are let go at once anyway, and made when
  // the camera is low enough to want them.
  int lMin = 0;
  if (in.follow && in.folEyeM > 0.0)
    while (lMin < L - 1 && in.folEyeM >= 8.0 * 0.5 * kTexN * (double)m.levelSpacing(lMin)) ++lMin;
  b.lMin = lMin;
  {
    int total = 5 + 3 + (in.follow ? L + 1 : 0);
    for (int l = L - 1; l >= lMin; --l) {
      const float sp = m.levelSpacing(l);
      total += 12 + (in.follow ? 1 : 0);
      if (in.quick) continue;
      if (l < L - 1) total += 8;
      if (water > 0.01f && !in.ocean && sp >= 3.9f) total += (l == L - 1 ? 140 : (sp >= 60.0f ? 90 : (sp >= 15.0f ? 50 : 30))) / ((fast & 1) ? 8 : 1);
      if (erosion > 0.01f && !in.ocean) total += (fast & 2) ? 16 : 32;
      if (!in.ocean) total += (dry ? 14 : (sp >= 3.9f ? 30 : 10)) / 4;
    }
    m.unitsTotal = total;
  }
  // LAND_BUILD_TIME=1: where the build's time goes (each stage finished before the next is timed).
  static const bool bt = std::getenv("LAND_BUILD_TIME") != nullptr;
  double btAcc[6] = {0, 0, 0, 0, 0, 0}; double btLast = glfwGetTime();
  auto tick = [&](int k) { if (!bt) return; glFinish(); const double n = glfwGetTime(); btAcc[k] += n - btLast; btLast = n; };
  tick(5);
  // LAND_SKIP: 1 = no stream cutting, 2 = no rain erosion, 4 = no slumping (for finding what shapes a peak)
  const int skip = in.quick ? 7 : (std::getenv("LAND_SKIP") ? std::atoi(std::getenv("LAND_SKIP")) : 0);
  for (int l = L - 1; l >= lMin; --l) {
    const float sp = m.levelSpacing(l);
    glUseProgram(m.progGen);
    g.i("uTop", l == L - 1 ? 1 : 0);
    g.i("uFinest", l == 0 ? 1 : 0);
    g.f("uSpacing", sp);
    {
      // This level's own detail repeats every `per` metres of the region's
      // frame, so the site's place in it can be given to the shader small.
      const double per = l == L - 1 ? 0.0 : 256.0 * 16.0 * (double)sp;
      double wx = in.gO[0], wz = in.gO[1];
      if (per > 0.0) { wx = std::fmod(wx, per); if (wx < 0.0) wx += per; wz = std::fmod(wz, per); if (wz < 0.0) wz += per; }
      g.f("uGPer", (float)per);
      g.f2("uGOw", (float)wx, (float)wz);
    }
    int cur = 1;
    // The raw level is the one heavy pass: drawn in strips, with a pause after each.
    for (int strip = 0; strip < 8; ++strip) {
      glEnable(GL_SCISSOR_TEST);
      glScissor(0, strip * kTexN / 8, kTexN, kTexN / 8);
      pass(0, cur);
      glDisable(GL_SCISSOR_TEST);
      co_yield 0; enter();
    }
    cur = 0;                               // the raw level is now in [0]
    // A worked site: the same level as the quick ground has it (no crags, and
    // grown from a parent with no sediment on it), to hold the worked one near.
    if (!in.quick) {
      if (l == L - 1) {
        glCopyImageSubData(m.texH[0], GL_TEXTURE_2D, 0, 0, 0, 0, m.refH, GL_TEXTURE_2D, 0, 0, 0, 0, kTexN, kTexN, 1);
        glCopyImageSubData(m.texA[0], GL_TEXTURE_2D, 0, 0, 0, 0, m.refA, GL_TEXTURE_2D, 0, 0, 0, 0, kTexN, kTexN, 1);
      } else {
        for (int strip = 0; strip < 8; ++strip) {
          glBindFramebuffer(GL_FRAMEBUFFER, m.fbo);
          glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m.refH, 0);
          glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, m.refA, 0);
          glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT2, GL_TEXTURE_2D, 0, 0);
          glDrawBuffers(2, two);
          glUseProgram(m.progGen);
          g.i("uMode", 0); g.i("uQuick", 1);
          bind2D(0, m.parentRH); bind2D(1, m.parentRA);       // from the quick ground's own level above, not the worked one
          glEnable(GL_SCISSOR_TEST);
          glScissor(0, strip * kTexN / 8, kTexN, kTexN / 8);
          glDrawArrays(GL_TRIANGLES, 0, 3);
          glDisable(GL_SCISSOR_TEST);
          g.i("uQuick", 0);
          co_yield 0; enter();
        }
      }
      glCopyImageSubData(m.refA, GL_TEXTURE_2D, 0, 0, 0, 0, m.parentRA, GL_TEXTURE_2D, 0, 0, 0, 0, kTexN, kTexN, 1);
      glCopyImageSubData(m.refH, GL_TEXTURE_2D, 0, 0, 0, 0, m.parentRH, GL_TEXTURE_2D, 0, 0, 0, 0, kTexN, kTexN, 1);
    }
    tick(0);

    // Valleys: cut at every level wide enough to hold one, coarsest first.
    auto hpassDown = [&](GLuint sS) {
      glBindFramebuffer(GL_FRAMEBUFFER, m.fbo);
      glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m.parentS, 0);
      glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, 0, 0);
      glDrawBuffers(1, two);
      glUseProgram(m.progGen);
      g.i("uMode", 9);
      bind2D(2, sS);
      glViewport(0, 0, Nh, Nh);
      glDrawArrays(GL_TRIANGLES, 0, 3);
      glViewport(0, 0, kTexN, kTexN);
    };
    static const float fastMin = std::getenv("LAND_FAST_MIN") ? (float)std::atof(std::getenv("LAND_FAST_MIN")) : 200.0f;
    if (water > 0.01f && !in.ocean && sp >= 3.9f && !(skip & 1) && (fast & 1) && sp >= fastMin) {
      // At half size: a quarter of the cells, and each step carries the water twice as far.
      auto hpass = [&](int mode, GLuint sH, GLuint sA, GLuint sS, GLuint dH, GLuint dA, GLuint dS) {
        glBindFramebuffer(GL_FRAMEBUFFER, m.fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, dH, 0);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, dA, 0);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT2, GL_TEXTURE_2D, dS, 0);
        glDrawBuffers(dS ? 3 : 2, three);
        glUseProgram(m.progGen);
        g.i("uMode", mode);
        bind2D(2, sH); bind2D(3, sA); bind2D(8, sS); bind2D(10, m.parentS);
        glViewport(0, 0, Nh, Nh);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT2, GL_TEXTURE_2D, 0, 0);
      };
      hpass(7, m.texH[cur], m.texA[cur], 0, m.hH[0], m.hA[0], 0);
      g.f("uN", (float)Nh); g.f("uSpacing", sp * 2.0f); g.f("uAreaK", 4.0f);
      static const float fastRate = std::getenv("LAND_FAST_RATE") ? (float)std::atof(std::getenv("LAND_FAST_RATE")) : 2.0f;
      g.f("uRate", 3.5e-4f * fastRate * water);
      int scur = 0;
      hpass(6, m.hH[0], m.hA[0], m.hS[1], m.hH[1], m.hA[1], m.hS[0]);
      const int steps = (l == L - 1 ? 140 : (sp >= 60.0f ? 90 : (sp >= 15.0f ? 50 : 30))) / 2;
      int hc = 0;                                  // [0] stays as the level was before the cutting
      for (int k = 0; k < steps; ++k) {
        const int hn = hc == 1 ? 2 : 1;
        hpass(5, m.hH[hc], m.hA[hc], m.hS[scur], m.hH[hn], m.hA[hn], m.hS[1 - scur]);
        hc = hn; scur = 1 - scur;
        if ((k & 3) == 3) { co_yield 0; enter(); glUseProgram(m.progGen); }
      }
      glCopyImageSubData(m.hS[scur], GL_TEXTURE_2D, 0, 0, 0, 0, m.parentS, GL_TEXTURE_2D, 0, 0, 0, 0, Nh, Nh, 1);
      glUseProgram(m.progGen);
      g.f("uN", (float)kTexN); g.f("uSpacing", sp); g.f("uAreaK", 1.0f);
      glViewport(0, 0, kTexN, kTexN);
      glBindFramebuffer(GL_FRAMEBUFFER, m.fbo);
      glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m.texH[1 - cur], 0);
      glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, m.texA[1 - cur], 0);
      glDrawBuffers(2, two);
      g.i("uMode", 8);
      bind2D(0, m.hH[0]); bind2D(1, m.hA[0]); bind2D(2, m.texH[cur]); bind2D(3, m.texA[cur]); bind2D(8, m.hH[hc]); bind2D(10, m.hA[hc]);
      glDrawArrays(GL_TRIANGLES, 0, 3);
      cur = 1 - cur;
      co_yield 0; enter(); glUseProgram(m.progGen);
    } else if (water > 0.01f && !in.ocean && sp >= 3.9f && !(skip & 1)) {
      int scur = 0;
      spass(6, cur, 1 - scur);         // writes drainage [scur]; the height it writes is scratch
      const int steps = l == L - 1 ? 140 : (sp >= 60.0f ? 90 : (sp >= 15.0f ? 50 : 30));
      glUseProgram(m.progGen);
      g.f("uRate", 3.5e-4f * water);
      for (int k = 0; k < steps; ++k) {
        spass(5, cur, scur); cur = 1 - cur; scur = 1 - scur;
        co_yield 0; enter(); glUseProgram(m.progGen);
      }
      if (fast & 1) {          // the kept drainage map is half size in this mode
        hpassDown(m.texS[scur]);
      } else
  glCopyImageSubData(m.texS[scur], GL_TEXTURE_2D, 0, 0, 0, 0, m.parentS, GL_TEXTURE_2D, 0, 0, 0, 0, kTexN, kTexN, 1);

    }

    tick(1);
    if (erosion > 0.01f && !in.ocean && !(skip & 2)) {
      glUseProgram(m.progErode);
      e.f("uSpacing", sp);
      // Finer levels are carved more lightly: a rill is not a canyon.
      const float cap = 0.30f * erosion * (l == 0 ? 0.45f : (l == 1 ? 0.75f : 1.0f));
      e.f4("uP", 0.08f, cap, 0.30f, 0.30f);
      e.f4("uQ", 0.022f, 1.5f, 0.002f, 1.5f);
      glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, m.drops);
      const GLuint groups = (GLuint)((kDroplets + 255) / 256);
      const int rounds = (fast & 2) ? 1 : 2, steps = 64;
      for (int rd = 0; rd < rounds; ++rd) {
        glClearTexImage(m.texDelta, 0, GL_RED_INTEGER, GL_INT, &zero);
        glClearTexImage(m.texFlow,  0, GL_RED_INTEGER, GL_INT, &zero);
        glUseProgram(m.progErode);
        e.i("uInit", 1); e.i("uRound", rd + l * 16);
        glDispatchCompute(groups, 1, 1);
        glMemoryBarrier(GL_ALL_BARRIER_BITS);
        e.i("uInit", 0);
        for (int s = 0; s < steps; ++s) {
          glUseProgram(m.progErode);
          bind2D(0, m.texH[cur]);
          glBindImageTexture(0, m.texDelta, 0, GL_FALSE, 0, GL_READ_WRITE, GL_R32I);
          glBindImageTexture(1, m.texFlow,  0, GL_FALSE, 0, GL_READ_WRITE, GL_R32I);
          glDispatchCompute(groups, 1, 1);
          glMemoryBarrier(GL_ALL_BARRIER_BITS);
          if ((s & 1) == 1 || s == steps - 1) {
            pass(2, cur); cur = 1 - cur;
            glClearTexImage(m.texDelta, 0, GL_RED_INTEGER, GL_INT, &zero);
            glClearTexImage(m.texFlow,  0, GL_RED_INTEGER, GL_INT, &zero);
          }
          if ((s & 3) == 3) { co_yield 0; enter(); }
        }
      }
    }
    tick(2);
    if (!in.ocean && !(skip & 4)) {
      glUseProgram(m.progGen);
      // Slopes past the angle of repose slump.
      // Dry rubble rests at about thirty degrees, and has had forever to get there.
      const bool wide = sp >= 3.9f;      // levels that hold whole slopes: let them come to rest
      g.f("uTalus", dry ? 0.72f : (wide ? 0.62f : 0.80f)); g.f("uRate", 0.12f);
      for (int k = 0; k < (dry ? 14 : (wide ? 30 : 10)); ++k) {
        pass(1, cur); cur = 1 - cur;
        if ((k & 3) == 3) { co_yield 0; enter(); glUseProgram(m.progGen); }
      }
      // A little creep: it takes the droplets' own tracks out of the ground.
      g.f("uTalus", 0.10f); g.f("uRate", 0.05f);
      for (int k = 0; k < 3; ++k) { pass(1, cur); cur = 1 - cur; }
    }

    if (!in.quick) {
      glUseProgram(m.progGen);
      g.f("uLim", std::clamp(1.2f * sp, 0.35f, 1.5f));
      bind2D(8, m.refH);
      pass(10, cur); cur = 1 - cur;
    }
    tick(3);
    // Finish: final heights to the other texture, materials and normals
    // straight into their array layers.
    // in two halves, a frame apart: the whole of it was one 12 to 27 ms step
    for (int half = 0; half < 2; ++half) {
      if (half) { co_yield 0; enter(); }
      glBindFramebuffer(GL_FRAMEBUFFER, m.fbo);
      glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m.texH[1 - cur], 0);
      glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, b.arrA, 0, l);
      glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT2, b.arrN, 0, l);
      glDrawBuffers(3, three);
      glUseProgram(m.progGen);
      g.i("uMode", 3);
      bind2D(2, m.texH[cur]); bind2D(3, m.texA[cur]);
      glEnable(GL_SCISSOR_TEST);
      glScissor(0, half * (kTexN / 2), kTexN, kTexN / 2);
      glDrawArrays(GL_TRIANGLES, 0, 3);
      glDisable(GL_SCISSOR_TEST);
    }
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, 0, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT2, GL_TEXTURE_2D, 0, 0);
    co_yield 0; enter();
    glCopyImageSubData(m.texH[1 - cur], GL_TEXTURE_2D, 0, 0, 0, 0, b.arrH, GL_TEXTURE_2D_ARRAY, 0, 0, 0, l, kTexN, kTexN, 1);
    // The CPU's copy of this level, read back as it is finished, into buffers
    // the GPU fills in its own time. Read from the whole array at the end, the
    // first read made the driver lay out all of it: 47 ms in one frame.
    {
      const GLsizeiptr one = (GLsizeiptr)kTexN * kTexN;
      glPixelStorei(GL_PACK_ALIGNMENT, 1);
      for (int k = 0; k < 2; ++k) {
        if (!m.rbBuf[l][k]) glGenBuffers(1, &m.rbBuf[l][k]);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, m.rbBuf[l][k]);
        glBufferData(GL_PIXEL_PACK_BUFFER, one * 4, nullptr, GL_STREAM_READ);
        if (k == 0) glGetTextureSubImage(m.texH[1 - cur], 0, 0, 0, 0, kTexN, kTexN, 1, GL_RED, GL_FLOAT, (GLsizei)(one * 4), nullptr);
        else        glGetTextureSubImage(b.arrA, 0, 0, 0, l, kTexN, kTexN, 1, GL_RGBA, GL_UNSIGNED_BYTE, (GLsizei)(one * 4), nullptr);
      }
      glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
      glPixelStorei(GL_PACK_ALIGNMENT, 4);
      if (m.rbFence[l]) glDeleteSync(m.rbFence[l]);
      m.rbFence[l] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    }
    co_yield 0; enter();
    // The next level starts from this one with its sea bed, not from the drawn
    // level, whose water is flat at 0: from that it could not tell sea from
    // shore, and its own detail raised islands out of it.
    glCopyImageSubData(m.texH[cur], GL_TEXTURE_2D, 0, 0, 0, 0, m.parentH, GL_TEXTURE_2D, 0, 0, 0, 0, kTexN, kTexN, 1);
    glCopyImageSubData(m.texA[cur],     GL_TEXTURE_2D, 0, 0, 0, 0, m.parentA, GL_TEXTURE_2D, 0, 0, 0, 0, kTexN, kTexN, 1);
    if (in.follow) {
      co_yield 0; enter();
      glCopyImageSubData(m.texH[cur], GL_TEXTURE_2D, 0, 0, 0, 0, b.rawH[l], GL_TEXTURE_2D, 0, 0, 0, 0, kTexN, kTexN, 1);
      glCopyImageSubData(m.texA[cur], GL_TEXTURE_2D, 0, 0, 0, 0, b.rawA[l], GL_TEXTURE_2D, 0, 0, 0, 0, kTexN, kTexN, 1);
    }
    tick(4);
    co_yield 0; enter();
    if (bt) std::cerr << "[build] level " << l << " spacing " << sp << " m\n";
  }
  glBindFramebuffer(GL_FRAMEBUFFER, m.fbo);      // a pause hands the frame its own target back: never detach from that one
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
  glDrawBuffers(1, two);

  for (GLuint t : { b.arrH, b.arrA, b.arrN }) { glBindTexture(GL_TEXTURE_2D_ARRAY, t); glGenerateMipmap(GL_TEXTURE_2D_ARRAY); co_yield 0; enter(); }
  b.cpuH.resize((size_t)L * kTexN * kTexN);
  b.cpuA.resize((size_t)L * kTexN * kTexN * 4);
  {
    // a level a step, each once the GPU has filled its buffers
    const size_t one = (size_t)kTexN * kTexN;
    for (int l = L - 1; l >= lMin; --l) {
      while (m.rbFence[l] && glClientWaitSync(m.rbFence[l], 0, 0) == GL_TIMEOUT_EXPIRED) { co_yield 0; enter(); }
      for (int k = 0; k < 2; ++k) {
        glBindBuffer(GL_PIXEL_PACK_BUFFER, m.rbBuf[l][k]);
        const void* src = glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, (GLsizeiptr)(one * 4), GL_MAP_READ_BIT);
        if (src) std::memcpy(k == 0 ? (void*)(b.cpuH.data() + (size_t)l * one) : (void*)(b.cpuA.data() + (size_t)l * one * 4), src, one * 4);
        glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
      }
      glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
      if (l > lMin) { co_yield 0; enter(); }
    }
    m.rbClear();
    const auto mm = std::minmax_element(b.cpuH.begin() + (std::ptrdiff_t)((size_t)lMin * one), b.cpuH.end());   // (levels under lMin are never read)
    b.hMin = *mm.first; b.hMax = *mm.second;
  }
  if (bt) {
    const double n = glfwGetTime();
    std::cerr << "[build] setup " << btAcc[5] << " raw " << btAcc[0] << " valleys " << btAcc[1] << " rain " << btAcc[2]
              << " slump " << btAcc[3] << " finish " << btAcc[4] << " mips+readback " << n - btLast << " s\n";
    btLast = n;
  }

  // the scratch the build worked in is not needed to draw the site
  {
    auto delTex = [](GLuint& t) { PoolGive(t); };
    for (int i = 0; i < 2; ++i) { delTex(m.texH[i]); delTex(m.texA[i]); delTex(m.texS[i]); }
    delTex(m.parentS); delTex(m.mtnTex); delTex(m.hgtTex); delTex(m.parentH); delTex(m.parentA); delTex(m.texDelta); delTex(m.texFlow);
    delTex(m.refH); delTex(m.refA); delTex(m.parentRA); delTex(m.parentRH);
    for (int i = 0; i < 3; ++i) { delTex(m.hH[i]); delTex(m.hA[i]); }
    for (int i = 0; i < 2; ++i) delTex(m.hS[i]);
  }
  co_return;
}

// What makes two sites the same place.
static uint64_t SiteKey(const LandInputs& in) {
  uint64_t h = 1469598103934665603ULL;
  auto add = [&](const void* p, size_t n) { const unsigned char* b = (const unsigned char*)p; for (size_t i = 0; i < n; ++i) { h ^= b[i]; h *= 1099511628211ULL; } };
  const uint64_t rh = SurfaceHash(in.recipe);
  add(&rh, sizeof rh); add(&in.radiusM, sizeof in.radiusM); add(in.siteSeed, sizeof in.siteSeed);
  add(&in.p0, sizeof in.p0); add(&in.east, sizeof in.east); add(&in.north, sizeof in.north);
  const float f[] = { in.hasAir ? 1.f : 0.f, in.ocean ? 1.f : 0.f, in.ice, (float)in.planetTex, in.planetColor.x, in.planetColor.y, in.planetColor.z,
                      in.plants, in.pictured ? 1.f : 0.f, in.forest, in.warmth, in.climate, in.mtnFromMap ? 1.f : 0.f,
                      in.snowOn ? 1.f : 0.f, in.snowLine, in.treeLine, in.lapse };
  add(f, sizeof f); add(&in.seed, sizeof in.seed);
  add(&in.anchor, sizeof in.anchor); add(&in.aEast, sizeof in.aEast); add(in.gO, sizeof in.gO);
  const float f2[] = { in.quick ? 1.f : 0.f, in.follow ? 2.f : 0.f, in.picSea ? 1.f : 0.f, in.glade ? 1.f : 0.f, (float)in.mtnCell, (float)in.mtnO[0], (float)in.mtnO[1],
                       (float)in.readTex, in.picRelief, in.hgt ? 1.f : 0.f, (float)in.hgtCell, (float)in.hgtO[0], (float)in.hgtO[1],
                       (float)in.hgtCell2, (float)in.hgtO2[0], (float)in.hgtO2[1] };
  add(f2, sizeof f2);
  if (!in.mtnMap.empty()) add(in.mtnMap.data(), in.mtnMap.size() * sizeof(float));
  return h ? h : 1;
}

// Start building a site, or pick up one already built or being built for this place.
// The site builds and draws in the middle of a frame that is also drawing the
// globe. Whatever it binds is put back, or the next thing drawn (the planet,
// whose texture binding the renderer believes it still holds) comes out black.
struct GlBindGuard {
  GLint active{0}, tex2D[12]{}, texArr[12]{}, ssbo0{0}, arrayBuf{0}, scis[4]{}, pack{4}, depthFunc{0};
  GLboolean depthMask{GL_TRUE}, colorMask[4]{};
  bool on{std::getenv("LAND_NOGUARD") == nullptr};
  GlBindGuard() {
    if (!on) return;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
    for (int u = 0; u < 12; ++u) {
      glActiveTexture(GL_TEXTURE0 + (GLenum)u);
      glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex2D[u]);
      glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &texArr[u]);
    }
    glGetIntegeri_v(GL_SHADER_STORAGE_BUFFER_BINDING, 0, &ssbo0);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &arrayBuf);
    glGetIntegerv(GL_SCISSOR_BOX, scis);
    glGetIntegerv(GL_PACK_ALIGNMENT, &pack);
    glGetIntegerv(GL_DEPTH_FUNC, &depthFunc);
    glGetBooleanv(GL_DEPTH_WRITEMASK, &depthMask);
    glGetBooleanv(GL_COLOR_WRITEMASK, colorMask);
  }
  ~GlBindGuard() {
    if (!on) return;
    for (int u = 0; u < 12; ++u) {
      glActiveTexture(GL_TEXTURE0 + (GLenum)u);
      glBindTexture(GL_TEXTURE_2D, (GLuint)tex2D[u]);
      glBindTexture(GL_TEXTURE_2D_ARRAY, (GLuint)texArr[u]);
    }
    glActiveTexture((GLenum)active);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, (GLuint)ssbo0);
    glBindBuffer(GL_ARRAY_BUFFER, (GLuint)arrayBuf);
    glScissor(scis[0], scis[1], scis[2], scis[3]);
    glPixelStorei(GL_PACK_ALIGNMENT, pack);
    glDepthFunc((GLenum)depthFunc);
    glDepthMask(depthMask);
    glColorMask(colorMask[0], colorMask[1], colorMask[2], colorMask[3]);
    glDisable(GL_POLYGON_OFFSET_FILL);
  }
};

// What the build had bound when it paused, put back when it goes on: between
// two slices the frame has its own textures and target bound.
struct GlBuildState {
  bool valid{false};
  GLint tex2D[12]{}, texArr[12]{}, fbo{0}, prog{0};
  void save() {
    for (int u = 0; u < 12; ++u) {
      glActiveTexture(GL_TEXTURE0 + (GLenum)u);
      glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex2D[u]);
      glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &texArr[u]);
    }
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &fbo);
    glGetIntegerv(GL_CURRENT_PROGRAM, &prog);
    valid = true;
  }
  void load() const {
    if (!valid) return;
    for (int u = 0; u < 12; ++u) {
      glActiveTexture(GL_TEXTURE0 + (GLenum)u);
      glBindTexture(GL_TEXTURE_2D, (GLuint)tex2D[u]);
      glBindTexture(GL_TEXTURE_2D_ARRAY, (GLuint)texArr[u]);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)fbo);
    glUseProgram((GLuint)prog);
  }
};
static GlBuildState gBuildState;

void LandingSite::MarkUsed(bool on) { if (impl) impl->used = on; }

// The stored cloud noise: made once, some slices at a call (all of them when
// the ground view is warmed up, so a first approach does not pay for it).
void LandingSite::Impl::noiseFill(int slices) {
  Impl& m = *this;
  GLint pf = 0, pp = 0, vp[4];
  glGetIntegerv(GL_FRAMEBUFFER_BINDING, &pf); glGetIntegerv(GL_CURRENT_PROGRAM, &pp); glGetIntegerv(GL_VIEWPORT, vp);
  const GLboolean wasBlend = glIsEnabled(GL_BLEND);
  GLint pa = 0; glGetIntegerv(GL_ACTIVE_TEXTURE, &pa);
  {
      const int NN = 96, LV = 7;
      static const bool noNoise = std::getenv("LAND_NONOISE") != nullptr;
      if (!m.noiseTried && !noNoise) {
        m.noiseTried = true;
        m.progNoise = LinkProgram({ CompileStage(GL_VERTEX_SHADER, kTriVS, "tri"),
                                    CompileStage(GL_FRAGMENT_SHADER, ReadWithIncludes("src/shaders/landNoiseFrag.glsl"), "landNoiseFrag") }, "cloud noise");
      }
      if (!m.noise3 && m.progNoise) {
        glGenTextures(1, &m.noise3);
        glBindTexture(GL_TEXTURE_3D, m.noise3);
        glTexStorage3D(GL_TEXTURE_3D, LV, GL_RGBA8, NN, NN, NN);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_REPEAT);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_REPEAT);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_REPEAT);
        m.noiseSlice = 0;
      }
      if (m.noise3 && m.noiseSlice < NN) {
        GLuint fb = 0;
        glGenFramebuffers(1, &fb);
        glBindFramebuffer(GL_FRAMEBUFFER, fb);
        glViewport(0, 0, NN, NN);
        glDisable(GL_BLEND);
        const U n{m.progNoise};
        glUseProgram(m.progNoise);
        n.i("uOne", 1);
        for (int k = 0; k < slices && m.noiseSlice < NN; ++k, ++m.noiseSlice) {
          glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, m.noise3, 0, m.noiseSlice);
          const GLenum one[1] = { GL_COLOR_ATTACHMENT0 };
          glDrawBuffers(1, one);
          n.f("uSlice", ((float)m.noiseSlice + 0.5f) / (float)NN);
          glDrawArrays(GL_TRIANGLES, 0, 3);
        }
        glDeleteFramebuffers(1, &fb);
        if (m.noiseSlice >= NN) {
          glBindTexture(GL_TEXTURE_3D, m.noise3);
          glGenerateMipmap(GL_TEXTURE_3D);
          // its last, single value is the mean: what the billows are measured from
          glGetTexImage(GL_TEXTURE_3D, LV - 1, GL_RGBA, GL_FLOAT, m.noiseMean);
        }
      }
  }
  glActiveTexture((GLenum)pa);
  glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)pf); glUseProgram((GLuint)pp); glViewport(vp[0], vp[1], vp[2], vp[3]);
  if (wasBlend) glEnable(GL_BLEND); else glDisable(GL_BLEND);
}

void LandingSite::Prewarm() {
  GlBindGuard guard;
  if (!impl) impl = new Impl;
  if (!impl->programs()) return;
  impl->meshes();
  if (impl->progTree != 0 && impl->progImp != 0) impl->treeMeshes();
  impl->noiseFill(96);
  impl->aux();         // the second generator program: linked here, not by the first shadow of the first ground (30 ms)
}

bool LandingSite::Impl::startBuild(const LandInputs& inp, uint64_t k, bool autoSwap) {
  PerfCpu perfJob("job: land: start build");
  bld = {}; bld.key = k; bldIn = inp;
  bldDone = false; bldAuto = autoSwap; bldKept = false;
  for (size_t i = 0; i < kept.size(); ++i)
    if (kept[i].key == k) {                           // been here lately: it is still in memory
      bld = std::move(kept[i]);
      kept.erase(kept.begin() + (long)i);
      bldDone = true; bldKept = true;
      return true;
    }
  // The tree models (once): now, while the flight is only starting, not as a hitch at the moment of landing.
  if (inp.forest > 0.01f && progTree != 0 && progImp != 0) treeMeshes();
  unitsDone = 0; unitsTotal = 1;
  gBuildState.valid = false;
  co = buildCo(inp).h;
  return true;
}

// With nothing else left standing while it is built.
bool LandingSite::Begin(const LandInputs& inp) {
  GlBindGuard guard;
  if (!impl) impl = new Impl;
  Impl& m = *impl;
  if (!m.programs()) return false;
  m.meshes();
  const uint64_t key = SiteKey(inp);
  if (key == m.key && ready) { CancelNext(); return true; }
  if (key == m.bld.key && (m.co || m.bldDone)) {
    dropStanding();
    m.bldAuto = true;
    if (m.bldDone) Swap();
    return true;
  }
  Destroy();
  if (!m.startBuild(inp, key, true)) return false;
  if (m.bldDone) Swap();
  return true;
}

// With the site that stands left standing, and drawn, until this one is whole.
bool LandingSite::BeginNext(const LandInputs& inp) {
  GlBindGuard guard;
  if (!impl) impl = new Impl;
  Impl& m = *impl;
  if (!m.programs()) return false;
  m.meshes();
  const uint64_t key = SiteKey(inp);
  if (key == m.key && ready) { CancelNext(); return true; }
  if (key == m.bld.key && (m.co || m.bldDone)) return true;
  CancelNext();
  if (!m.startBuild(inp, key, !ready)) return false;
  if (m.bldDone && !ready) Swap();
  return true;
}

bool LandingSite::NextReady() const { return impl && impl->bldDone; }
bool LandingSite::NextIs(const LandInputs& inp) const { return impl && (impl->co || impl->bldDone) && impl->bld.key == SiteKey(inp); }
bool LandingSite::Is(const LandInputs& inp) const { return impl && ready && impl->key == SiteKey(inp); }

// The site that was being built takes the place of the one that stood.
bool LandingSite::Swap() {
  if (!impl || !impl->bldDone) return false;
  GlBindGuard guard;
  Impl& m = *impl;
  dropStanding();
  Impl::Kept& b = m.bld;
  m.arrH = b.arrH; m.arrA = b.arrA; m.arrN = b.arrN; m.arrS = b.arrS; m.sClear = !m.bldKept;   // a site kept in memory holds its old shadows
  m.cpuH = std::move(b.cpuH); m.cpuA = std::move(b.cpuA);
  m.levels = b.levels; m.hMin = b.hMin; m.hMax = b.hMax;
  m.key = b.key;
  m.used = m.bldKept;
  in = m.bldIn;
  if (in.follow) {
    Impl::Fol& F = m.fol;
    F.on = true;
    m.sunBaked = false; m.sunStep = -1; m.sunRow = 0; // its shadows are made again the way the strips make them
    for (int l = 0; l < kMaxLevels; ++l) {
      F.rawH[l] = b.rawH[l]; F.rawA[l] = b.rawA[l];
      F.valid[l] = l < m.levels && l >= b.lMin; F.w[l] = 1.0f;
      if (l < b.lMin) F.cpuC[l][0] = F.cpuC[l][1] = 1 << 28;      // not made yet: nothing of it is known to the CPU copy
    }
  }
  m.bld = {};
  m.bldDone = m.bldAuto = m.bldKept = false;
  m.buildForest(in);
  ready = true;
  return true;
}

// Do some of the build: about budgetMs of it. True once a site stands.
bool LandingSite::Step(double budgetMs) {
  PerfCpu perfJob("job: land: build step");
  if (!impl || !impl->co) return ready;
  GlBindGuard guard;
  Impl& m = *impl;
  GLint prevFbo = 0, prevProg = 0, prevVao = 0, vp[4];
  glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
  glGetIntegerv(GL_CURRENT_PROGRAM, &prevProg);
  glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVao);
  glGetIntegerv(GL_VIEWPORT, vp);
  const GLboolean wasBlend = glIsEnabled(GL_BLEND), wasDepth = glIsEnabled(GL_DEPTH_TEST),
                  wasCull = glIsEnabled(GL_CULL_FACE), wasScissor = glIsEnabled(GL_SCISSOR_TEST);
  const bool whole = budgetMs > 1e6;
  if (!whole) glFinish();          // what the frame already queued is not this slice's cost
  const double t0 = glfwGetTime();
  bool done = false;
  gBuildState.load();
  for (;;) {
    m.co.resume(); ++m.unitsDone;
    if (m.co.done()) { done = true; break; }
    if (whole) continue;
    glFinish();
    if ((glfwGetTime() - t0) * 1000.0 >= budgetMs) break;
  }
  if (!done) gBuildState.save();
  glActiveTexture(GL_TEXTURE0);
  glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prevFbo);
  glViewport(vp[0], vp[1], vp[2], vp[3]);
  glUseProgram((GLuint)prevProg);
  glBindVertexArray((GLuint)prevVao);
  if (wasBlend) glEnable(GL_BLEND);
  if (wasDepth) glEnable(GL_DEPTH_TEST);
  if (wasCull) glEnable(GL_CULL_FACE);
  if (done) {
    m.co.destroy(); m.co = {};
    m.bldDone = true;
    if (m.bldAuto || !ready) Swap();
  }
  if (wasScissor) glEnable(GL_SCISSOR_TEST);
  return ready;
}

bool LandingSite::Building() const { return impl && impl->co; }
float LandingSite::Progress() const {
  if (impl && impl->co) return std::min((float)impl->unitsDone / (float)std::max(impl->unitsTotal, 1), 0.99f);
  return (ready || (impl && impl->bldDone)) ? 1.0f : 0.0f;
}

bool LandingSite::Build(const LandInputs& inp) {
  if (!Begin(inp)) return false;
  return Step(1e30);
}

// Ground that follows the camera. Each level's window is moved to the camera
// in steps of a few texels, and only the strip that came into it is made: its
// raw ground from the level above, then the finish, its shadow, and a copy for
// the CPU a few frames later. A level too fine for this height or speed is let
// go, and made whole again a few rows a frame when it is wanted.
// (lookX, lookZ: the place on the ground the view is aimed at; lookM: how far
// off it is, made shorter by the zoom.)
void LandingSite::Follow(double x, double z, double eyeM, double speedMS, double dtS, bool advance, double lookX, double lookZ, double lookM) {
  if (!impl || !ready || !impl->fol.on) return;
  Impl& m = *impl;
  Impl::Fol& F = m.fol;
  const int L = m.levels, N = kTexN;
  for (int l = 0; l < L - 1; ++l) if (F.valid[l]) F.w[l] = std::min(1.0f, F.w[l] + (float)(dtS / 0.6));
  F.w[L - 1] = 1.0f;
  int  want[kMaxLevels][2];
  bool wanted[kMaxLevels];
  bool work = !F.pend.empty();
  for (int l = 0; l < L; ++l) {
    const double sp = (double)m.levelSpacing(l), half = 0.5 * N * sp;
    const bool   has = F.valid[l] || F.job == l;
    const bool   slow = speedMS * 0.5 < (has ? 1.4 : 1.0) * half;
    // What you look at counts, not only where you are: zoomed onto ground far
    // off, the levels go there. Only when that ground is nearer through the
    // zoom than the ground below, and too far off for the window under the
    // camera to hold it (and near enough to the level above for it to grow from).
    const double off = std::max(std::fabs(lookX - x), std::fabs(lookZ - z)) / sp;
    const bool   look = l < L - 1 && slow && off > (F.atLook[l] ? 180.0 : 250.0) && lookM < (F.atLook[l] ? 1.0 : 0.8) * eyeM
                        && lookM < (has ? 8.0 : 6.0) * half;
    F.atLook[l] = look;
    wanted[l] = l == L - 1 || look || (eyeM < (has ? 8.0 : 6.0) * half && slow);
    want[l][0] = (int)std::lround((look ? lookX : x) / (sp * kFolStride)) * kFolStride;
    want[l][1] = (int)std::lround((look ? lookZ : z) / (sp * kFolStride)) * kFolStride;
    if (advance && (wanted[l] != F.valid[l] || (wanted[l] && (want[l][0] != F.c[l][0] || want[l][1] != F.c[l][1])))) work = true;
  }
  if (!work) return;

  GlBindGuard guard;
  GLint prevFbo = 0, prevProg = 0, prevVao = 0, prevPack = 0, vp[4];
  glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
  glGetIntegerv(GL_CURRENT_PROGRAM, &prevProg);
  glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVao);
  glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &prevPack);
  glGetIntegerv(GL_VIEWPORT, vp);
  const GLboolean wasBlend = glIsEnabled(GL_BLEND), wasDepth = glIsEnabled(GL_DEPTH_TEST),
                  wasCull = glIsEnabled(GL_CULL_FACE), wasScissor = glIsEnabled(GL_SCISSOR_TEST);
  glPixelStorei(GL_PACK_ALIGNMENT, 1);

  // strips that have reached the CPU
  while (!F.pend.empty()) {
    Impl::FolPend& p = F.pend.front();
    const GLenum st = glClientWaitSync(p.fence, 0, 0);
    if (st != GL_ALREADY_SIGNALED && st != GL_CONDITION_SATISFIED) break;
    std::vector<float> th; std::vector<unsigned char> ta;
    for (size_t k = 0; k < p.r.size(); ++k) {
      const int rx = p.r[k][0], ry = p.r[k][1], rw = p.r[k][2], rh = p.r[k][3];
      th.resize((size_t)rw * rh); ta.resize((size_t)rw * rh * 4);
      glBindBuffer(GL_PIXEL_PACK_BUFFER, p.pboH[k]);
      glGetBufferSubData(GL_PIXEL_PACK_BUFFER, 0, (GLsizeiptr)(th.size() * sizeof(float)), th.data());
      glBindBuffer(GL_PIXEL_PACK_BUFFER, p.pboA[k]);
      glGetBufferSubData(GL_PIXEL_PACK_BUFFER, 0, (GLsizeiptr)ta.size(), ta.data());
      if (m.cpuH.size() >= (size_t)L * N * N && m.cpuA.size() >= (size_t)L * N * N * 4)
        for (int j = 0; j < rh; ++j) {
          std::memcpy(&m.cpuH[((size_t)p.l * N + (size_t)(ry + j)) * N + (size_t)rx], &th[(size_t)j * rw], (size_t)rw * sizeof(float));
          std::memcpy(&m.cpuA[(((size_t)p.l * N + (size_t)(ry + j)) * N + (size_t)rx) * 4], &ta[(size_t)j * rw * 4], (size_t)rw * 4);
        }
      for (float v : th) { m.hMin = std::min(m.hMin, v); m.hMax = std::max(m.hMax, v); }
    }
    F.cpuC[p.l][0] = p.c[0]; F.cpuC[p.l][1] = p.c[1];
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    glDeleteSync(p.fence);
    glDeleteBuffers((GLsizei)p.pboH.size(), p.pboH.data());
    glDeleteBuffers((GLsizei)p.pboA.size(), p.pboA.data());
    F.pend.pop_front();
  }

  if (advance && m.aux()) {
    const U g{m.progAux};
    glUseProgram(m.progAux);
    m.genUniforms(g, in, L);
    glDisable(GL_BLEND); glDisable(GL_DEPTH_TEST); glDisable(GL_CULL_FACE);
    glBindVertexArray(m.vaoTri);
    glViewport(0, 0, N, N);
    glBindFramebuffer(GL_FRAMEBUFFER, m.fboAux);
    if (!F.mtnTex) {
      F.mtnTex = MakeTex2D(GL_R32F, kLandMtnN, GL_LINEAR);
      std::vector<float> mm((size_t)kLandMtnN * kLandMtnN, 0.0f);
      if (in.mtnFromMap && in.mtnMap.size() == mm.size()) mm = in.mtnMap;
      glBindTexture(GL_TEXTURE_2D, F.mtnTex);
      glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, kLandMtnN, kLandMtnN, GL_RED, GL_FLOAT, mm.data());
    }
    if (!F.tmpS) F.tmpS = MakeTex2D(GL_R16F, N, GL_NEAREST);
    if (!F.hgtTex && in.hgt && in.hgtN > 0 && in.hgt->size() == (size_t)in.hgtN * in.hgtN * 2) {
      F.hgtTex = MakeTex2D(GL_RG32F, in.hgtN, GL_NEAREST);
      glBindTexture(GL_TEXTURE_2D, F.hgtTex);
      glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, in.hgtN, in.hgtN, GL_RG, GL_FLOAT, in.hgt->data());
    }
    auto bind2D  = [](int unit, GLuint t) { glActiveTexture(GL_TEXTURE0 + (GLenum)unit); glBindTexture(GL_TEXTURE_2D, t); };
    auto bindArr = [](int unit, GLuint t) { glActiveTexture(GL_TEXTURE0 + (GLenum)unit); glBindTexture(GL_TEXTURE_2D_ARRAY, t); };
    bind2D(9, F.mtnTex); bind2D(11, (GLuint)(in.readTex ? in.readTex : in.planetTex)); bind2D(12, F.hgtTex);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, m.drops);
    const GLenum bufs[3] = { GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1, GL_COLOR_ATTACHMENT2 };
    typedef std::vector<std::array<int, 4>> Rects;
    const Rects whole{ std::array<int, 4>{ 0, 0, N, N } };
    auto drawRects = [&](const Rects& rs) {
      glEnable(GL_SCISSOR_TEST);
      for (const auto& r : rs) { glScissor(r[0], r[1], r[2], r[3]); glDrawArrays(GL_TRIANGLES, 0, 3); }
      glDisable(GL_SCISSOR_TEST);
    };
    // the strips a window gains going from c0 to c1, as places in the wrapped texture
    auto slabs = [&](const int c0[2], const int c1[2], int hh) {
      Rects out;
      for (int ax = 0; ax < 2; ++ax) {
        const int d = c1[ax] - c0[ax];
        if (d == 0) continue;
        const int k0 = d > 0 ? c0[ax] + hh : c1[ax] - hh, n = std::abs(d);
        const int i0 = ((k0 + N / 2) % N + N) % N;
        const int n0 = std::min(n, N - i0);
        if (ax == 0) { out.push_back({ i0, 0, n0, N }); if (n > n0) out.push_back({ 0, 0, n - n0, N }); }
        else         { out.push_back({ 0, i0, N, n0 }); if (n > n0) out.push_back({ 0, 0, N, n - n0 }); }
      }
      return out;
    };
    auto setLevel = [&](int l, const int c[2]) {
      const float sp = m.levelSpacing(l);
      g.i("uTop", l == L - 1 ? 1 : 0); g.i("uFinest", l == 0 ? 1 : 0);
      g.f("uSpacing", sp); g.f("uN", (float)N); g.f("uAreaK", 1.0f);
      const double per = l == L - 1 ? 0.0 : 256.0 * 16.0 * (double)sp;
      double wx = in.gO[0], wz = in.gO[1];
      if (per > 0.0) { wx = std::fmod(wx, per); if (wx < 0.0) wx += per; wz = std::fmod(wz, per); if (wz < 0.0) wz += per; }
      g.f("uGPer", (float)per); g.f2("uGOw", (float)wx, (float)wz);
      g.f2("uWinC", (float)c[0], (float)c[1]); g.f("uWinHalf", (float)(N / 2 - kFolMargin - 24));
      g.f("uReach", (float)kFolReach);
      g.i("uTor", 1); g.i("uFollow", 1); g.i("uLayer", l);
    };
    auto rawPass = [&](int l, const Rects& rs) {
      glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, F.rawH[l], 0);
      glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, F.rawA[l], 0);
      glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT2, GL_TEXTURE_2D, 0, 0);
      glDrawBuffers(2, bufs);
      g.i("uMode", 0);
      bind2D(0, l < L - 1 ? F.rawH[l + 1] : 0); bind2D(1, l < L - 1 ? F.rawA[l + 1] : 0);
      bind2D(2, 0); bind2D(3, 0); bindArr(6, 0); bindArr(7, 0);
      drawRects(rs);
    };
    auto finishPass = [&](int l, const Rects& rs) {
      glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, m.arrH, 0, l);
      glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, m.arrA, 0, l);
      glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT2, m.arrN, 0, l);
      glDrawBuffers(3, bufs);
      g.i("uMode", 3);
      bind2D(0, 0); bind2D(1, 0); bind2D(2, F.rawH[l]); bind2D(3, F.rawA[l]); bindArr(6, 0); bindArr(7, 0);
      drawRects(rs);
      glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, 0, 0);
      glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT2, GL_TEXTURE_2D, 0, 0);
    };
    auto shadowPass = [&](int l, const Rects& rs) {
      if (!m.sunBaked) return;
      glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, F.tmpS, 0);
      glDrawBuffers(1, bufs);
      g.i("uMode", 4);
      g.v3("uSunDir", m.bakedSun); g.f("uSunSize", std::max(m.bakedSunSize, 0.002f));
      bind2D(2, 0); bind2D(3, 0); bindArr(6, m.arrH); bindArr(7, m.arrS);
      drawRects(rs);
      bindArr(6, 0); bindArr(7, 0);
      for (const auto& r : rs)
        glCopyImageSubData(F.tmpS, GL_TEXTURE_2D, 0, r[0], r[1], 0, m.arrS, GL_TEXTURE_2D_ARRAY, 0, r[0], r[1], l, r[2], r[3], 1);
    };
    auto mips = [&](int l) {
      const GLuint arr[4] = { m.arrH, m.arrA, m.arrN, m.arrS };
      const GLenum fmt[4] = { GL_R32F, GL_RGBA8, GL_RGBA16F, GL_R16F };
      int nm = 1; for (int s = N; s > 1; s /= 2) ++nm;
      glActiveTexture(GL_TEXTURE2);
      for (int k = 0; k < 4; ++k) {
        if (!F.view[k][l]) {
          glGenTextures(1, &F.view[k][l]);
          glTextureView(F.view[k][l], GL_TEXTURE_2D, arr[k], fmt[k], 0, (GLuint)nm, (GLuint)l, 1);
        }
        glBindTexture(GL_TEXTURE_2D, F.view[k][l]);
        glGenerateMipmap(GL_TEXTURE_2D);
      }
      glBindTexture(GL_TEXTURE_2D, 0);
      F.mipC[l][0] = F.c[l][0]; F.mipC[l][1] = F.c[l][1];
    };
    auto readback = [&](int l, const int c[2], const Rects& rs) {
      Impl::FolPend p;
      p.l = l; p.c[0] = c[0]; p.c[1] = c[1]; p.r = rs;
      glReadBuffer(GL_COLOR_ATTACHMENT0);
      for (const auto& r : rs) {
        GLuint b[2];
        glGenBuffers(2, b);
        glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, m.arrH, 0, l);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, b[0]);
        glBufferData(GL_PIXEL_PACK_BUFFER, (GLsizeiptr)((size_t)r[2] * r[3] * sizeof(float)), nullptr, GL_STREAM_READ);
        glReadPixels(r[0], r[1], r[2], r[3], GL_RED, GL_FLOAT, nullptr);
        glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, m.arrA, 0, l);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, b[1]);
        glBufferData(GL_PIXEL_PACK_BUFFER, (GLsizeiptr)((size_t)r[2] * r[3] * 4), nullptr, GL_STREAM_READ);
        glReadPixels(r[0], r[1], r[2], r[3], GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        p.pboH.push_back(b[0]); p.pboA.push_back(b[1]);
      }
      glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
      p.fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
      F.pend.push_back(std::move(p));
    };

    int  budget = 170000;                    // texels of raw ground a frame
    bool first = true;
    for (int l = L - 1; l >= 0; --l) {
      if (!wanted[l]) {
        F.valid[l] = false;
        if (F.job == l) F.job = -1;
        continue;
      }
      const bool run = F.job == l;
      const int* tc = run ? F.jobC : want[l];
      // its ground grows from the level above: that has to be there, and round the same place
      if (l < L - 1 && (!F.valid[l + 1] || std::abs(tc[0] / 4 - F.c[l + 1][0]) > 280 || std::abs(tc[1] / 4 - F.c[l + 1][1]) > 280)) break;
      if (F.valid[l]) {
        const int dx = want[l][0] - F.c[l][0], dz = want[l][1] - F.c[l][1];
        if (dx == 0 && dz == 0) continue;
        if (std::abs(dx) < N && std::abs(dz) < N) {
          const int cost = (std::abs(dx) + std::abs(dz)) * N;
          if (!first && cost > budget) continue;
          setLevel(l, want[l]);
          rawPass(l, slabs(F.c[l], want[l], N / 2));
          const Rects fin = slabs(F.c[l], want[l], N / 2 - kFolMargin);
          finishPass(l, fin);
          shadowPass(l, slabs(F.c[l], want[l], N / 2 - kFolMargin - kFolShade));
          F.c[l][0] = want[l][0]; F.c[l][1] = want[l][1];
          if (std::abs(F.c[l][0] - F.mipC[l][0]) >= 16 || std::abs(F.c[l][1] - F.mipC[l][1]) >= 16) mips(l);
          readback(l, F.c[l], fin);
          budget -= cost; first = false;
          continue;
        }
        for (int k = 0; k <= l; ++k) F.valid[k] = false;      // too far for strips: made whole again
        F.job = -1;
      }
      if (F.job != l) {
        F.job = l; F.jobPhase = 0; F.jobRow = 0; F.jobC[0] = want[l][0]; F.jobC[1] = want[l][1];
        for (int k = 0; k < l; ++k) F.valid[k] = false;
      }
      setLevel(l, F.jobC);
      if (F.jobPhase == 0) {
        rawPass(l, Rects{ std::array<int, 4>{ 0, F.jobRow, N, N / 8 } });
        F.jobRow += N / 8;
        if (F.jobRow >= N) { F.jobPhase = 1; F.jobRow = 0; }
      } else if (F.jobPhase == 1) {
        finishPass(l, Rects{ std::array<int, 4>{ 0, F.jobRow, N, N / 4 } });
        F.jobRow += N / 4;
        if (F.jobRow >= N) F.jobPhase = 2;
      } else {
        shadowPass(l, whole);
        F.c[l][0] = F.jobC[0]; F.c[l][1] = F.jobC[1];
        mips(l);
        readback(l, F.c[l], whole);
        F.valid[l] = true; F.w[l] = 0.0f; F.job = -1;
      }
      break;                                 // one level is made whole at a time, and the finer ones wait for it
    }
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, 0, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT2, GL_TEXTURE_2D, 0, 0);
    glDrawBuffers(1, bufs);
  }

  glBindBuffer(GL_PIXEL_PACK_BUFFER, (GLuint)prevPack);
  glActiveTexture(GL_TEXTURE0);
  glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prevFbo);
  glViewport(vp[0], vp[1], vp[2], vp[3]);
  glUseProgram((GLuint)prevProg);
  glBindVertexArray((GLuint)prevVao);
  if (wasBlend) glEnable(GL_BLEND);
  if (wasDepth) glEnable(GL_DEPTH_TEST);
  if (wasCull) glEnable(GL_CULL_FACE);
  if (wasScissor) glEnable(GL_SCISSOR_TEST); else glDisable(GL_SCISSOR_TEST);
}

void LandingSite::Impl::bakeShadow(const LandInputs& in, const vec3& sun, float sunSize, int lFrom, int lTo, bool mips, int y0, int y1) {
  if (lFrom < 0) lFrom = levels - 1;
  y0 = std::max(y0, 0); y1 = std::min(y1, kTexN);
  if (y1 <= y0) return;
  // Rows y0..y1 only: a texel's shadow reads its own level's heights and its
  // parent's shadow, never its neighbours' shadow, so a level can be made in strips.
  const bool wasScissor = glIsEnabled(GL_SCISSOR_TEST);
  glEnable(GL_SCISSOR_TEST);
  glScissor(0, y0, kTexN, y1 - y0);
  PerfCpu perfJob("job: land: ground shadow");
  (void)in;
  // Not the build's program: a build in the middle of a level keeps that
  // level's numbers in it from one frame to the next.
  const GLuint prog = aux() ? progAux : progGen;
  const U g{prog};
  glUseProgram(prog);
  glBindVertexArray(vaoTri);
  glViewport(0, 0, kTexN, kTexN);
  glDisable(GL_BLEND); glDisable(GL_DEPTH_TEST);
  g.i("uMode", 4);
  g.v3("uSunDir", sun);
  g.f("uSunSize", std::max(sunSize, 0.002f));
  g.f("uN", (float)kTexN);
  g.i("uArrH", 6); g.i("uArrS", 7);
  glActiveTexture(GL_TEXTURE6); glBindTexture(GL_TEXTURE_2D_ARRAY, arrH);
  glActiveTexture(GL_TEXTURE7); glBindTexture(GL_TEXTURE_2D_ARRAY, arrS);
  // Through a scratch texture: a level reads its parent's layer of the same
  // array, and a texture cannot be read while one of its layers is the target.
  static GLuint tmp = 0;
  if (!tmp) tmp = MakeTex2D(GL_R16F, kTexN, GL_NEAREST);
  glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tmp, 0);
  const GLenum one[1] = { GL_COLOR_ATTACHMENT0 };
  glDrawBuffers(1, one);
  for (int l = lFrom; l >= lTo; --l) {
    if (fol.on && !fol.valid[l]) continue;         // not there: it gets its shadow when it is made
    g.i("uTop", l == levels - 1 ? 1 : 0);
    g.i("uLayer", l);
    g.f("uSpacing", levelSpacing(l));
    g.i("uFollow", fol.on ? 1 : 0);
    g.f2("uWinC", (float)fol.c[l][0], (float)fol.c[l][1]);
    g.f("uWinHalf", fol.on ? (float)(kTexN / 2 - kFolMargin - 24) : 0.0f);
    g.f("uReach", fol.on ? (float)kFolReach : 0.0f);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glCopyImageSubData(tmp, GL_TEXTURE_2D, 0, 0, y0, 0, arrS, GL_TEXTURE_2D_ARRAY, 0, 0, y0, l, kTexN, y1 - y0, 1);
  }
  if (!wasScissor) glDisable(GL_SCISSOR_TEST);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
  glBindTexture(GL_TEXTURE_2D_ARRAY, arrS);
  if (mips) glGenerateMipmap(GL_TEXTURE_2D_ARRAY);
  glActiveTexture(GL_TEXTURE0);
  g.i("uFollow", 0); g.f2("uWinC", 0.0f, 0.0f); g.f("uWinHalf", 0.0f); g.f("uReach", 0.0f);
  bakedSun = sun; bakedSunSize = sunSize; sunBaked = true;
}

// Rocks are not stored: each cell of three grids (stones, rocks, boulders)
// either holds one or not, decided by a hash and by what the terrain maps say
// about that spot. Blocks gather below steep ground and round young craters,
// thin out on deep sediment, and cluster.
void LandingSite::Impl::scatterRocks(const LandInputs& in, double cx, double cz, const LandingSite& site) {
  PerfCpu perfJob("job: land: scatter rocks");
  struct Class { float cell, rmin, rmax, reach; int lod; float base; };
  const Class classes[3] = {
    { 0.5f,  0.022f, 0.10f, 30.0f,   0, 0.55f },
    { 2.4f,  0.10f,  0.55f, 230.0f,  1, 0.30f },
    { 15.0f, 0.55f,  3.4f,  2600.0f, 2, 0.14f } };
  std::vector<RockInst> bucket[kRockLods][kRockVars];
  const float rocks = std::clamp(in.recipe.rocks, 0.0f, 1.0f);
  const float salt0 = (float)(in.seed % 977U);
  for (int c = 0; c < 3 && rocks > 0.001f; ++c) {
    const Class& k = classes[c];
    const float salt = salt0 + (float)c * 17.0f;
    // cells of the region's frame, as the trees': a rock stays where it is when the site is built again
    const double gcx = gJ[0] * cx + gJ[1] * cz + gOf[0], gcz = gJ[2] * cx + gJ[3] * cz + gOf[1];
    const double gdet = gJ[0] * gJ[3] - gJ[1] * gJ[2];
    const long i0 = (long)std::floor((gcx - k.reach) / k.cell), i1 = (long)std::floor((gcx + k.reach) / k.cell);
    const long j0 = (long)std::floor((gcz - k.reach) / k.cell), j1 = (long)std::floor((gcz + k.reach) / k.cell);
    for (long j = j0; j <= j1; ++j)
      for (long i = i0; i <= i1; ++i) {
        const float fi = (float)(((i % 4096) + 4096) % 4096), fj = (float)(((j % 4096) + 4096) % 4096);
        const float u0 = Hash2(fi, fj, salt);
        const double gx = ((double)i + 0.15 + 0.7 * Hash2(fi, fj, salt + 1.0f)) * k.cell;
        const double gz = ((double)j + 0.15 + 0.7 * Hash2(fi, fj, salt + 2.0f)) * k.cell;
        const double ux = gx - gOf[0], uz = gz - gOf[1];
        const double x = (gJ[3] * ux - gJ[1] * uz) / gdet, z = (-gJ[2] * ux + gJ[0] * uz) / gdet;
        const double dx = x - cx, dz = z - cz;
        if (dx * dx + dz * dz > (double)k.reach * k.reach) continue;
        const int l = levelAt(x, z);
        float A[4]; sampleA(l, x, z, A);
        if (A[3] > 0.5f) continue;                                 // under water
        const float sp = levelSpacing(l);
        const float sx = (sampleH(l, x + sp, z) - sampleH(l, x - sp, z)) / (2.0f * sp);
        const float sz = (sampleH(l, x, z + sp) - sampleH(l, x, z - sp)) / (2.0f * sp);
        const float steep = std::sqrt(sx * sx + sz * sz);
        const float fx = (float)x, fz = (float)z;
        const float cgx = (float)std::fmod(gx, 70.0 * 1024.0), cgz = (float)std::fmod(gz, 70.0 * 1024.0);
        float cl = 0.6f * VNoise(cgx / 70.0f, cgz / 70.0f, salt0) + 0.4f * VNoise(cgx / 14.0f, cgz / 14.0f, salt0 + 5.0f);
        cl = std::clamp((cl - 0.47f) / 0.25f, 0.0f, 1.0f); cl = cl * cl * (3.0f - 2.0f * cl);
        const float talus = std::clamp((steep - 0.25f) / 0.4f, 0.0f, 1.0f) * (1.0f - std::clamp((steep - 1.0f) / 0.6f, 0.0f, 1.0f));
        float prob = k.base * rocks * 2.0f * (0.05f + 1.5f * cl + 1.3f * A[2] + 1.1f * talus) * (1.0f - 0.6f * A[0]);
        if (u0 > prob) continue;
        const float us = Hash2(fi, fj, salt + 3.0f);
        const float r  = k.rmin * std::pow(k.rmax / k.rmin, std::pow(us, 2.2f));
        RockInst q;
        const float hx = r * (0.75f + 0.5f * Hash2(fi, fj, salt + 4.0f));
        const float hz = r * (0.75f + 0.5f * Hash2(fi, fj, salt + 5.0f));
        const float hy = r * (0.42f + 0.45f * Hash2(fi, fj, salt + 6.0f));
        const float ground = site.Height(x, z);
        const float bury = 0.15f + 0.40f * Hash2(fi, fj, salt + 7.0f);
        q.pos[0] = fx; q.pos[1] = ground + hy * (1.0f - 2.0f * bury); q.pos[2] = fz;
        q.pos[3] = Hash2(fi, fj, salt + 8.0f) * 100.0f;
        const float yaw = 6.2831853f * Hash2(fi, fj, salt + 9.0f);
        const float tilt = 0.45f * Hash2(fi, fj, salt + 10.0f);
        const float ta = 6.2831853f * Hash2(fi, fj, salt + 11.0f);
        // tilt about a horizontal axis, then yaw
        const float qy[4] = { 0.0f, std::sin(yaw * 0.5f), 0.0f, std::cos(yaw * 0.5f) };
        const float qt[4] = { std::cos(ta) * std::sin(tilt * 0.5f), 0.0f, std::sin(ta) * std::sin(tilt * 0.5f), std::cos(tilt * 0.5f) };
        q.quat[0] = qt[3]*qy[0] + qt[0]*qy[3] + qt[1]*qy[2] - qt[2]*qy[1];
        q.quat[1] = qt[3]*qy[1] - qt[0]*qy[2] + qt[1]*qy[3] + qt[2]*qy[0];
        q.quat[2] = qt[3]*qy[2] + qt[0]*qy[1] - qt[1]*qy[0] + qt[2]*qy[3];
        q.quat[3] = qt[3]*qy[3] - qt[0]*qy[0] - qt[1]*qy[1] - qt[2]*qy[2];
        q.scale[0] = hx; q.scale[1] = hy; q.scale[2] = hz; q.scale[3] = ground;
        const int var = std::min((int)(Hash2(fi, fj, salt + 12.0f) * (float)kRockVars), kRockVars - 1);
        bucket[k.lod][var].push_back(q);
      }
  }
  inst.clear();
  for (int l = 0; l < kRockLods; ++l)
    for (int v = 0; v < kRockVars; ++v) {
      first[l][v] = (int)inst.size();
      count[l][v] = (int)bucket[l][v].size();
      inst.insert(inst.end(), bucket[l][v].begin(), bucket[l][v].end());
    }
  glBindBuffer(GL_ARRAY_BUFFER, instVbo);
  // room for the whole scatter, and after it for the part of it in view
  glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(std::max<size_t>(inst.size(), 1) * 2 * sizeof(RockInst)), nullptr, GL_DYNAMIC_DRAW);
  if (!inst.empty()) glBufferSubData(GL_ARRAY_BUFFER, 0, (GLsizeiptr)(inst.size() * sizeof(RockInst)), inst.data());
  rockX = cx; rockZ = cz;
}

// ─── Drawing ─────────────────────────────────────────────────────────────────
unsigned LandingSite::CoverTex() const { return impl ? impl->landCol : 0u; }
bool LandingSite::HidesSpace() const { return impl && impl->hidesSpace; }
unsigned LandingSite::SkyCoverTex() const { return (impl && in.hasAir && !std::getenv("LAND_SKYFULL")) ? impl->skyTex : 0u; }

void LandingSite::Render(const LandFrame& f) {
  GlBindGuard guard;
  const bool so = f.skyOnly;
  if (so) {
    // the sky alone, from high up: no site is needed, only the programs
    if (!impl) impl = new Impl;
    if (!impl->programs()) return;
    impl->meshes();
  } else if (!impl || !ready) return;
  Impl& m = *impl;
  const double radiusM = so ? f.radiusM : in.radiusM;
  const bool   hasAir  = so ? f.hasAir : in.hasAir;

  GLint prevProg = 0, prevVao = 0, vp[4], prevDepthFunc = GL_GREATER;
  GLint bs = 0, bd = 0, bsa = 0, bda = 0;
  glGetIntegerv(GL_CURRENT_PROGRAM, &prevProg);
  glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVao);
  glGetIntegerv(GL_VIEWPORT, vp);
  glGetIntegerv(GL_DEPTH_FUNC, &prevDepthFunc);
  glGetIntegerv(GL_BLEND_SRC_RGB, &bs); glGetIntegerv(GL_BLEND_DST_RGB, &bd);
  glGetIntegerv(GL_BLEND_SRC_ALPHA, &bsa); glGetIntegerv(GL_BLEND_DST_ALPHA, &bda);
  const GLboolean wasBlend = glIsEnabled(GL_BLEND), wasDepth = glIsEnabled(GL_DEPTH_TEST),
                  wasCull = glIsEnabled(GL_CULL_FACE), wasScissor = glIsEnabled(GL_SCISSOR_TEST);
  GLboolean wasDepthMask = GL_TRUE; glGetBooleanv(GL_DEPTH_WRITEMASK, &wasDepthMask);
  glDisable(GL_SCISSOR_TEST); glDisable(GL_CULL_FACE); glDisable(GL_BLEND);

  static const bool timeIt = std::getenv("LAND_TIME") != nullptr;
  std::chrono::steady_clock::time_point t0;
  if (timeIt) { glFinish(); t0 = std::chrono::steady_clock::now(); }
  double tOne[10] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
  static double tSec[10]; static const char* tName[10] = {"scatter","sun+ground shadow","rock shadow","terrain","rocks","trees","grass","sky half","composite","air block + dome"};
  std::chrono::steady_clock::time_point tm0 = t0;
  auto mark = [&](int i) { if (!timeIt) return; glFinish(); auto n = std::chrono::steady_clock::now();
                           const double d = std::chrono::duration<double, std::milli>(n - tm0).count(); tSec[i] += d; tOne[i] += d; tm0 = n; };
  const double cx = f.camSite[0], cy = f.camSite[1], cz = f.camSite[2];
  // From high up nothing a few metres across is a pixel: stones, grass and
  // their shadows from 3 km, trees from 60 km. They are neither placed nor drawn.
  // The ground, stones, trees and grass are drawn smaller than the view in
  // its own frames and enlarged by the composite: nearly all their cost is
  // by the pixel. A capture draws them at full size.
  // (Sky-only frames too: their buffer only says "no ground", and a change of
  // its size makes every target of the view again, 60 ms on the frame the ground first shows.)
  const float gScale = f.live ? std::clamp(gLandFast.groundSize, 0.5f, 1.0f) : 1.0f;
  const int   gW = std::max(1, (int)std::lround(f.targetW * gScale)), gH = std::max(1, (int)std::lround(f.targetH * gScale));
  // (also by the height over the sphere: on a site's first frames its own heights are not settled)
  const double upHi = (so || !gLandFast.high) ? 0.0 : std::max(cy - (double)Height(cx, cz), (double)f.camAltM - 9000.0);
  const bool   hiA = upHi > 3000.0, hiB = upHi > 12000.0, hiC = upHi > 60000.0;
  if (!so) {
    if (!hiA && (std::fabs(cx - m.rockX) > 1.5 || std::fabs(cz - m.rockZ) > 1.5)) m.scatterRocks(in, cx, cz, *this);
    if (m.forestOn && !hiB && (std::fabs(cx - m.treeX) > kScatterStep || std::fabs(cz - m.treeZ) > kScatterStep)) m.scatterTrees(in, cx, cz, *this);
  }

  mark(0);
  // ── the sun, through the air ──
  const Air air{ radiusM, std::max((double)f.thickM, 1.0), (double)f.falloff };
  const double coef[3] = { f.scatter.x * 1.35, f.scatter.y * 1.35, f.scatter.z * 1.35 };
  // Extinction is scattering plus ozone (the same numbers as the composite shader).
  const double ozBlue = std::clamp((double)(f.scatter.z - f.scatter.x) / std::max((double)f.scatter.z, 1e-3), 0.0, 1.0);
  const double ext[3] = { coef[0] + 0.085 * ozBlue, coef[1] + 0.170 * ozBlue, coef[2] + 0.016 * ozBlue };
  const double alt = std::max((double)f.camAltM, 0.0);
  vec3 sunRad = f.sunCol;
  vec3 skyAmb{0, 0, 0}, skyHor{0, 0, 0}, skyZen{0, 0, 0}, skyAmbDay{0, 0, 0};
  if (hasAir) {
    if (air.hitsPlanet(alt, f.sunDir.y)) sunRad = vec3{0, 0, 0};
    else {
      const double od = air.sunDepth(alt, f.sunDir.y);
      sunRad = vec3{ (float)(f.sunCol.x * std::exp(-od * ext[0])), (float)(f.sunCol.y * std::exp(-od * ext[1])),
                     (float)(f.sunCol.z * std::exp(-od * ext[2])) };
    }
    // Sky brightness in a direction: the same single scattering the composite marches.
    // From over the clouds the light that falls on them is what the sky gives at their height, not up here.
    const double altA = f.hasSky ? std::min(alt, std::max(1200.0, radiusM * 2.4e-4) * 7.0) : alt;
    vec3 sunA = f.sunDir;
    double altEval = altA;
    auto sky = [&](double dx, double dy, double dz) {
      const double alt = altEval;
      const double l = std::sqrt(dx * dx + dy * dy + dz * dz);
      dx /= l; dy /= l; dz /= l;
      const double t1 = air.exitDist(alt, dy);
      const double sd = dx * sunA.x + dy * sunA.y + dz * sunA.z;
      const double phase = 0.75 * (1.0 + sd * sd) + 1.5 * std::pow(std::max(sd, 0.0), 8.0);
      double od = 0.0, tp = 0.0, acc[3] = {0, 0, 0};
      const int NV = 14;
      for (int i = 0; i < NV; ++i) {
        const double f1 = (i + 1.0) / NV, tn = t1 * f1 * f1, tm = 0.5 * (tp + tn);
        const double al = air.altAt(alt, dy, tm), dn = air.dens(al), seg = (tn - tp) / air.thick;
        od += dn * seg;
        const double ms = (sunA.y * (air.R + alt) + tm * sd) / (air.R + al);
        if (!air.hitsPlanet(al, ms)) {
          const double so = air.sunDepth(al, ms);
          for (int c = 0; c < 3; ++c) acc[c] += std::exp(-(od + so) * ext[c]) * dn * seg * phase;
        }
        tp = tn;
      }
      return vec3{ (float)(f.sunCol.x * acc[0] * coef[0] * f.intensity), (float)(f.sunCol.y * acc[1] * coef[1] * f.intensity),
                   (float)(f.sunCol.z * acc[2] * coef[2] * f.intensity) };
    };
    // Light from the whole sky on flat ground: (1/pi) * integral of L cos.
    auto ambient = [&]() {
      const int NE = 4, NA = 8;
      double wsum = 0.0, a3[3] = {0, 0, 0};
      for (int e = 0; e < NE; ++e) {
        const double el = (e + 0.5) / NE * 1.5707963;
        for (int a = 0; a < NA; ++a) {
          const double az = (a + 0.5) / NA * 6.2831853;
          const vec3 L = sky(std::cos(el) * std::cos(az), std::sin(el), std::cos(el) * std::sin(az));
          const double w = std::sin(el) * std::cos(el);
          a3[0] += L.x * w; a3[1] += L.y * w; a3[2] += L.z * w; wsum += w;
        }
      }
      // integral of cos over the hemisphere is pi, so the mean weighted by cos is the answer
      return vec3{ (float)(a3[0] / wsum), (float)(a3[1] / wsum), (float)(a3[2] / wsum) };
    };
    if (f.hasSky) {                 // under a high sun, for clouds far off that have one (see the composite)
      sunA = vec3{0.6f, 0.7f, 0.3873f};
      skyAmbDay = ambient();
      sunA = f.sunDir;
    }
    skyAmb = ambient();
    skyZen = sky(0.0, 1.0, 0.0);
    skyHor = sky(-f.sunDir.x, 0.06, -f.sunDir.z + 1e-4);
    // By day the sky leaves nothing of space to see (`day` in the composite's
    // sky()): if that holds for the dimmest part of it, with room to spare,
    // space need not be drawn under it at all.
    m.hidesSpace = false;
    if (!so && f.fade >= 1.0f && f.groundFade >= 1.0f && f.sunDir.y > 0.03f) {
      const double lumSun = f.sunCol.x * 0.299 + f.sunCol.y * 0.587 + f.sunCol.z * 0.114;
      altEval = alt;
      vec3   L = sky(0.0, 1.0, 0.0);
      double least = L.x * 0.299 + L.y * 0.587 + L.z * 0.114;
      const double els[3] = { 0.07, 0.30, 0.90 };
      for (int e = 0; e < 3; ++e)
        for (int a = 0; a < 8; ++a) {
          const double az = a * 0.7853982;
          L = sky(std::cos(els[e]) * std::cos(az), std::sin(els[e]), std::cos(els[e]) * std::sin(az));
          least = std::min(least, L.x * 0.299 + L.y * 0.587 + L.z * 0.114);
        }
      altEval = altA;
      m.hidesSpace = lumSun > 0.0 && std::log10(std::max(least / lumSun, 1e-12)) > -1.4 + 0.2;
    }
  } else m.hidesSpace = false;
  // Night is not black: starlight and the sky's own faint glow leave the ground
  // just visible. Given back through the dusk dimming, so it only shows once that has set in.
  if (f.dim < 1.0f) {
    static const float kNight = std::getenv("LAND_NIGHT") ? (float)std::atof(std::getenv("LAND_NIGHT")) : 1e-3f;
    const float sl = (f.sunCol.x * 0.299f + f.sunCol.y * 0.587f + f.sunCol.z * 0.114f) * kNight * (1.0f - f.dim) / f.dim;
    skyAmb = vec3{ skyAmb.x + 0.55f * sl, skyAmb.y + 0.68f * sl, skyAmb.z + 1.0f * sl };
  }
  const float sunUp = std::clamp(f.sunDir.y * 6.0f + 0.1f, 0.0f, 1.0f);
  const vec3 bounce{ sunRad.x * std::max(f.sunDir.y, 0.0f) * 0.30f * sunUp, sunRad.y * std::max(f.sunDir.y, 0.0f) * 0.30f * sunUp,
                     sunRad.z * std::max(f.sunDir.y, 0.0f) * 0.30f * sunUp };

  if (!so) {
  // ── the ground's own shadow, rebuilt when the sun has moved ──
  {
    const float dot = f.sunDir.x * m.bakedSun.x + f.sunDir.y * m.bakedSun.y + f.sunDir.z * m.bakedSun.z;
    // All levels at once is 150 ms of GPU. That is only done where the
    // nearest ground would be seen without its shadows (a site first drawn
    // from low down); otherwise a level a frame, widest first, the levels not
    // yet done keeping the sun they had (or no shadow, on a new site, which
    // from high up is still fading in).
    if (!m.sunBaked && !hiA) { m.bakeShadow(in, f.sunDir, f.sunSize); m.sunStep = -1; m.sClear = false; }
    else {
      bool fresh = false;
      if (m.sunStep < 0 && (!m.sunBaked || dot < 0.999998f)) {
        if (!m.sunBaked) {
          if (!m.sClear) { const float one = 1.0f; glClearTexImage(m.arrS, 0, GL_RED, GL_FLOAT, &one); }
          fresh = true; m.sClear = false;
        }
        m.sunStep = m.levels - 1; m.sunRow = 0;
        m.bakedSun = f.sunDir; m.bakedSunSize = f.sunSize; m.sunBaked = true;
      }
      if (fresh) {}          // a site's first frame has enough first things in it: its shadows start on the next
      else {
      if (m.sunRow == 0)
        while (m.sunStep > 0 && m.fol.on && !m.fol.valid[std::min(m.sunStep, m.levels - 1)]) --m.sunStep;   // levels not there cost no frame
      if (m.sunStep >= 0) {
        const int l = std::min(m.sunStep, m.levels - 1), S = kTexN / 4;
        m.bakeShadow(in, m.bakedSun, m.bakedSunSize, l, l, l == 0 && m.sunRow + S >= kTexN, m.sunRow, m.sunRow + S);
        m.sunRow += S;
        if (m.sunRow >= kTexN) { m.sunRow = 0; m.sunStep = l - 1; }
      }
      }
    }
  }

  // Near trees as meshes. `share` > 0 fixes how much of each crown is drawn; otherwise distance decides.
  auto drawTrees = [&](const U& u, float share, const int* first, const int* count) {
    for (int k = 0; k < kTreeKinds; ++k) {
      if (count[k] <= 0) continue;
      const Impl::TreeGpu& T = m.tree[k];
      const int sp = k / kTreeVars;
      u.f4("uTree", T.height, T.crownY, T.crownR, kLeafAspect[sp]);
      u.i("uLeafKind", kLeafKind[sp]);
      u.f("uUnder", std::clamp(in.forest * 1.4f, 0.0f, 1.0f) * (sp == kBush ? 1.0f : 0.8f));
      u.f3("uLeafCol", kLeafCol[sp][0], kLeafCol[sp][1], kLeafCol[sp][2]);
      u.f3("uBarkCol", kBarkCol[sp][0], kBarkCol[sp][1], kBarkCol[sp][2]);
      u.f3("uLod", sp == kBush ? 12.0f : kTreeLodRef, share, 1.0f);
      if (sp == kBush) u.f2("uFade", kBushFade0, kBushFade1); else u.f2("uFade", kTreeFade0, kTreeFade1);
      glBindVertexArray(T.vao);
      glDrawElementsInstancedBaseInstance(GL_TRIANGLES, T.nStem, GL_UNSIGNED_INT, nullptr, count[k], (GLuint)first[k]);
      const int cards = share > 0.0f ? (int)std::ceil((float)T.cards * share) : T.cards;
      glDrawElementsInstancedBaseInstance(GL_TRIANGLES, cards * 6, GL_UNSIGNED_INT, (void*)((size_t)T.nStem * sizeof(unsigned)),
                                          count[k], (GLuint)first[k]);
    }
  };
  // A tree's ball, about the camera: where its middle is and how far anything of it reaches.
  auto treeBall = [&](const TreeInst& q, const Impl::TreeGpu& T, float c[3]) {
    c[0] = (float)(q.pos[0] - cx); c[1] = (float)(q.pos[1] + T.boundY * q.par[0] - cy); c[2] = (float)(q.pos[2] - cz);
    return T.boundR * q.par[0] * std::max(1.0f, q.par[3]) + 3.0f;      // thinned sprigs are drawn larger, and the wind leans it
  };
  // Far trees as photographs.
  auto drawImpostors = [&](const U& u, bool banded) {
    glActiveTexture(GL_TEXTURE10); glBindTexture(GL_TEXTURE_2D_ARRAY, m.impCol);
    glActiveTexture(GL_TEXTURE11); glBindTexture(GL_TEXTURE_2D_ARRAY, m.impNrm);
    u.i("uImpCol", 10); u.i("uImpNrm", 11);
    u.f("uTile", (float)kImpTile);
    glBindVertexArray(m.impVao);
    // nearest band first, every kind of tree in it, then the next band out (or each kind whole)
    for (int b = 0; b < (banded ? kImpBands : 1); ++b)
      for (int k = 0; k < kTreeKinds; ++k) {
        const int at = banded ? m.tband[k][b] : 0;
        const int n  = banded ? m.tband[k][b + 1] - at : m.tcount[1][k];
        if (n <= 0) continue;
        const Impl::TreeGpu& T = m.tree[k];
        const int sp = k / kTreeVars;
        u.i("uLayer", k);
        u.f4("uImp", T.boundY, T.boundR, 0.0f, 0.0f);
        u.f("uUnder", std::clamp(in.forest * 1.4f, 0.0f, 1.0f) * (sp == kBush ? 1.0f : 0.8f));
        if (sp == kBush) u.f2("uFade", kBushFade0, kBushFade1); else u.f2("uFade", kTreeFade0, kTreeFade1);
        glDrawArraysInstancedBaseInstance(GL_TRIANGLE_STRIP, 0, 4, n, (GLuint)(m.tfirst[1][k] + at));
      }
  };

  mark(1);
  // ── rock shadows: two square maps looking down the sun's direction ──
  float shadowMat[3][16];
  const bool sunVisible = f.sunDir.y > 0.01f;
  {
    const float radii[3] = { 40.0f, 520.0f, 40.0f };
    // The maps sit on the ground under the eye. From the air that is far below it.
    const double groundY = (double)Height(cx, cz);
    const double cyS = (cy - groundY > 30.0) ? groundY + 30.0 : cy;
    static const bool noKeep = std::getenv("LAND_NOKEEP") != nullptr;
    ++m.shadowFrame;
    glBindFramebuffer(GL_FRAMEBUFFER, m.shadowFbo);
    glDrawBuffer(GL_NONE);
    glViewport(0, 0, kShadowRes, kShadowRes);
    glEnable(GL_DEPTH_TEST); glDepthMask(GL_TRUE); glDepthFunc(GL_LESS);
    glEnable(GL_POLYGON_OFFSET_FILL); glPolygonOffset(1.5f, 3.0f);
    const U rk{m.progRock};
    glUseProgram(m.progRock);
    rk.i("uDepthOnly", 1);
    rk.f3("uCamSite", (float)cx, (float)cy, (float)cz);
    rk.f("uRadiusM", (float)in.radiusM);
    for (int c = 0; c < 3; ++c) {
      const float Sx = c == 2 ? 0.0f : f.sunDir.x, Sy = c == 2 ? 1.0f : f.sunDir.y, Sz = c == 2 ? 0.0f : f.sunDir.z;
      Impl::ShadowKeep& K = m.keep[c];
      const float kd[3] = { (float)(cx - K.c[0]), (float)(cyS - K.c[1]), (float)(cz - K.c[2]) };
      // Trees move in the wind, so the near map follows them; a stone's shadow does not move.
      // (every other frame; at a high frame rate, twenty times a second: a crown leans over seconds)
      const double wallNow = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
      // (not from kilometres up: no crown's shadow can be seen from there)
      const bool sway = m.forestOn && c == 0 && cy - groundY < 3000.0 && (m.shadowFrame - K.frame) >= 2 && (!gLandFast.shadows || wallNow - K.wall >= 0.05);
      // (from high up the map is emptied once and left: nothing it holds could be seen)
      const bool skipHi = c == 1 ? hiB : hiA;
      if (skipHi && K.valid && K.empty) { std::memset(shadowMat[c], 0, sizeof(shadowMat[c])); shadowMat[c][15] = 1.0f; shadowMat[c][12] = shadowMat[c][13] = 9.0f; continue; }
      const bool fresh = !K.valid || K.empty != skipHi || sway || noKeep || m.shadowFrame <= 2 || K.sun[0] * Sx + K.sun[1] * Sy + K.sun[2] * Sz < 0.999998f
                      || kd[0] * kd[0] + kd[1] * kd[1] + kd[2] * kd[2] > 0.01f * radii[c] * radii[c];
      // a kept map is still looking down the sun it was drawn with
      const float Lx = fresh ? Sx : K.sun[0], Ly = fresh ? Sy : K.sun[1], Lz = fresh ? Sz : K.sun[2];
      float X[3] = { Lz, 0.0f, -Lx };                                // up x L
      float xl = std::sqrt(X[0] * X[0] + X[2] * X[2]);
      if (xl < 1e-4f) { X[0] = 1; X[2] = 0; xl = 1; }
      X[0] /= xl; X[2] /= xl;
      const float Y[3] = { Ly * X[2] - Lz * X[1], Lz * X[0] - Lx * X[2], Lx * X[1] - Ly * X[0] };   // L x X
      const float Rr = radii[c], D = 2.0f * Rr, texel = 2.0f * Rr / (float)kShadowRes;
      if (fresh) {
        const double px = cx * X[0] + cyS * X[1] + cz * X[2], py = cx * Y[0] + cyS * Y[1] + cz * Y[2];
        K.ox = -(float)std::fmod(px, (double)texel) / Rr; K.oy = -(float)std::fmod(py, (double)texel) / Rr;
        K.c[0] = cx; K.c[1] = cyS; K.c[2] = cz; K.sun[0] = Sx; K.sun[1] = Sy; K.sun[2] = Sz;
        K.frame = m.shadowFrame; K.valid = true; K.wall = wallNow; K.empty = skipHi;
      }
      const float d[3] = { (float)(cx - K.c[0]), (float)(cy - K.c[1]), (float)(cz - K.c[2]) };
      float* M = shadowMat[c];
      M[0] = X[0] / Rr; M[4] = X[1] / Rr; M[8]  = X[2] / Rr; M[12] = K.ox + (X[0] * d[0] + X[1] * d[1] + X[2] * d[2]) / Rr;
      M[1] = Y[0] / Rr; M[5] = Y[1] / Rr; M[9]  = Y[2] / Rr; M[13] = K.oy + (Y[0] * d[0] + Y[1] * d[1] + Y[2] * d[2]) / Rr;
      M[2] = -Lx / (2 * D); M[6] = -Ly / (2 * D); M[10] = -Lz / (2 * D); M[14] = 0.5f - (Lx * d[0] + Ly * d[1] + Lz * d[2]) / (2 * D);
      M[3] = 0; M[7] = 0; M[11] = 0; M[15] = 1;
      if (!fresh) continue;
      // Empty from high up is a matrix that sends every lookup outside the map,
      // not a clear: the first read after a clear of these three (192 MB of
      // depth) cost 22 ms, on the frame the ground first showed.
      if (skipHi) { std::memset(M, 0, sizeof(shadowMat[c])); M[15] = 1.0f; M[12] = M[13] = 9.0f; continue; }
      glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, m.shadowTex[c], 0);
      glClearDepth(1.0);
      glClear(GL_DEPTH_BUFFER_BIT);
      if (!sunVisible && c < 2) continue;
      glUseProgram(m.progRock);
      rk.m4("uShadowMat", M);
      // stones are too small to matter in the wide map
      for (int l = (c == 1 ? 1 : 0); l < kRockLods; ++l)
        for (int v = 0; v < kRockVars; ++v) {
          if (m.count[l][v] <= 0) continue;
          glBindVertexArray(m.rock[l][v].vao);
          glDrawElementsInstancedBaseInstance(GL_TRIANGLES, m.rock[l][v].count, GL_UNSIGNED_INT, nullptr,
                                              m.count[l][v], (GLuint)m.first[l][v]);
        }
      if (m.forestOn && c < 2) {
        const U tr{m.progTree};
        glUseProgram(m.progTree);
        tr.i("uDepthOnly", 1);
        tr.f3("uCamSite", (float)cx, (float)cy, (float)cz);
        tr.f("uRadiusM", (float)in.radiusM);
        tr.f("uTime", f.timeS);
        tr.i("uShadowNear", 5); tr.i("uShadowFar", 6); tr.i("uShadowTop", 8);
        tr.m4("uShadowMat", M);
        int sf[kTreeKinds], sn[kTreeKinds];
        const int* pf = m.tfirst[0]; const int* pn = m.tcount[0];
        if (c == 0 && gLandFast.shadows && m.tmesh > 0) {
          // Only the trees that stand over this map as the sun sees it: the
          // rest were drawn whole and clipped away.
          m.tvis.clear();
          for (int k = 0; k < kTreeKinds; ++k) {
            sf[k] = (int)(m.tinst.size() + m.tvis.size());
            for (int i = 0; i < m.tcount[0][k]; ++i) {
              const TreeInst& q = m.tinst[(size_t)(m.tfirst[0][k] + i)];
              float b[3];
              const float R = treeBall(q, m.tree[k], b) / Rr;
              const float px = M[0] * b[0] + M[4] * b[1] + M[8] * b[2] + M[12], py = M[1] * b[0] + M[5] * b[1] + M[9] * b[2] + M[13];
              if (std::fabs(px) > 1.0f + R || std::fabs(py) > 1.0f + R) continue;
              m.tvis.push_back(q);
            }
            sn[k] = (int)(m.tinst.size() + m.tvis.size()) - sf[k];
          }
          if (!m.tvis.empty()) {
            glBindBuffer(GL_ARRAY_BUFFER, m.treeInstVbo);
            glBufferSubData(GL_ARRAY_BUFFER, (GLintptr)(m.tinst.size() * sizeof(TreeInst)), (GLsizeiptr)(m.tvis.size() * sizeof(TreeInst)), m.tvis.data());
          }
          pf = sf; pn = sn;
        }
        drawTrees(tr, c == 0 ? 0.0f : 0.25f, pf, pn);
        if (c == 1) {
          const U im{m.progImp};
          glUseProgram(m.progImp);
          im.i("uDepthOnly", 1);
          im.f3("uCamSite", (float)cx, (float)cy, (float)cz);
          im.f("uRadiusM", (float)in.radiusM);
          im.i("uShadowNear", 5); im.i("uShadowFar", 6); im.i("uShadowTop", 8);
          im.m4("uShadowMat", M);
          im.f3("uFaceDir", Lx, Ly, Lz);
          drawImpostors(im, false);
        }
      }
    }
    glDisable(GL_POLYGON_OFFSET_FILL);
    glClearDepth(0.0);
  }

  mark(2);
  // ── the ground and the rocks, into their own buffer ──
  m.target(f.targetW, f.targetH, gW, gH);
  glBindFramebuffer(GL_FRAMEBUFFER, m.landFbo);
  const GLenum two[2] = { GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1 };
  glDrawBuffers(2, two);
  glViewport(0, 0, gW, gH);
  const float c0[4] = { 0, 0, 0, 0 }, c1[4] = { 1e9f, 0, 0, 0 };
  glClearBufferfv(GL_COLOR, 0, c0);
  glClearBufferfv(GL_COLOR, 1, c1);
  glDepthFunc(GL_GREATER);
  glClear(GL_DEPTH_BUFFER_BIT);

  float proj[16];
  {
    // Reversed-Z, the same mapping as RenderedObject::perspective.
    // far enough for the horizon as the eye has it (reversed-Z in a float buffer: the far distance costs no precision)
    const double upF = std::max(cy - (double)m.hMin, 2.0);
    const float fl = 1.0f / std::tan(f.fovYRad * 0.5f), zn = 0.04f,
                zf = std::max(6.0e5f, (float)(1.15 * std::sqrt(upF * (2.0 * in.radiusM + upF)) + 5.0e4));
    for (float& v : proj) v = 0.0f;
    proj[0] = fl / ((float)f.targetW / (float)std::max(f.targetH, 1));
    proj[5] = fl; proj[10] = zn / (zf - zn); proj[11] = -1.0f; proj[14] = (zf * zn) / (zf - zn);
  }

  // Is any of a box (camera-relative, local axes) inside the view?
  static const bool noCull = std::getenv("LAND_NOCULL") != nullptr;
  const float cullTy = std::tan(f.fovYRad * 0.5f) * 1.03f, cullTx = cullTy * (float)f.targetW / (float)std::max(f.targetH, 1);
  auto boxInView = [&](const float lo[3], const float hi[3]) {
    if (noCull) return true;
    const float* R = f.view; const float* Up = f.view + 3; const float* Bk = f.view + 6;
    for (int p = 0; p < 4; ++p) {
      const float sg = (p & 1) ? -1.0f : 1.0f;
      const float* A = p < 2 ? R : Up; const float t = p < 2 ? cullTx : cullTy;
      float least = 0.0f;
      for (int i = 0; i < 3; ++i) { const float n = sg * A[i] + t * Bk[i]; least += std::min(n * lo[i], n * hi[i]); }
      if (least > 0.0f) return false;
    }
    return true;
  };
  float lvWin[kMaxLevels * 4];
  for (int l = 0; l < kMaxLevels; ++l) {
    const int    ll = std::min(l, std::max(m.levels - 1, 0));
    const double sp = (double)m.levelSpacing(ll);
    const bool   there = l < m.levels && (!m.fol.on || m.fol.valid[l]);
    lvWin[l * 4]     = (float)(m.fol.c[ll][0] * sp);
    lvWin[l * 4 + 1] = (float)(m.fol.c[ll][1] * sp);
    lvWin[l * 4 + 2] = there ? (float)((m.fol.on ? 0.5 * kTexN - kFolMargin - kFolShade : 0.5 * kTexN) * sp) : -1.0f;
    lvWin[l * 4 + 3] = m.fol.on ? m.fol.w[ll] : 1.0f;
  }
  auto bindCommon = [&](const U& u) {
    u.i("uLH", 0); u.i("uLA", 1); u.i("uLN", 2); u.i("uLS", 3);
    u.i("uLevels", m.levels); u.f("uSpacing0", kSpacing0); u.f("uTexN", (float)kTexN);
    glUniform4fv(u.loc("uLC"), kMaxLevels, lvWin);
    u.f("uRadiusM", (float)in.radiusM);
    u.f4("uGJ", (float)m.gJ[0], (float)m.gJ[1], (float)m.gJ[2], (float)m.gJ[3]);
    u.f2("uGOf", (float)m.gOf[0], (float)m.gOf[1]);
    u.f3("uCamSite", (float)cx, (float)cy, (float)cz);
    u.m3("uView", f.view); u.m4("uProj", proj);
    u.v3("uSunDir", f.sunDir); u.v3("uSunRad", sunRad); u.v3("uSkyAmb", skyAmb); u.v3("uBounce", bounce);
    u.i("uFillCount", f.fillCount);
    if (f.fillCount > 0) {
      glUniform3fv(u.loc("uFill"), f.fillCount, &f.fillDir[0].x);
      glUniform3fv(u.loc("uFillRad"), f.fillCount, &f.fillCol[0].x);
    }
    u.i("uShadowNear", 5); u.i("uShadowFar", 6);
    u.m4("uShadowMatNear", shadowMat[0]); u.m4("uShadowMatFar", shadowMat[1]);
    u.i("uShadowTop", 8); u.m4("uShadowMatTop", shadowMat[2]);
    u.f("uShadowOn", sunVisible ? 1.0f : 0.0f);
    const SurfaceRecipe& r = in.recipe;
    u.f("uSeed", (float)(r.seed % 100003U) + 1.0f);
    u.f3("uSiteSeed", in.siteSeed[0], in.siteSeed[1], in.siteSeed[2]);
    u.f4("uTerrain", r.continents, r.continentScale, r.mountains, r.mountainScale);
    u.f4("uDetail",  r.roughness, r.relief, r.bands, r.bandCount);
    u.f4("uCrater",  r.craters, r.craterSize, r.craterDepth, r.storms);
    u.f4("uLiquid",  r.liquid ? 1.0f : 0.0f, r.seaLevel, r.liquidDepth, r.ice);
    u.f4("uGround",  r.erosion, r.sediment, r.rocks, in.hasAir ? 1.0f : 0.0f);
    u.f("uLunar", in.hasAir ? 0.25f : 0.60f);
    u.f4("uSnow", in.snowOn ? 1.0f : 0.0f, in.snowLine, in.treeLine, in.p0.y >= 0.0 ? -1.0f : 1.0f);
  };
  glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D_ARRAY, m.arrH);
  glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D_ARRAY, m.arrA);
  glActiveTexture(GL_TEXTURE2); glBindTexture(GL_TEXTURE_2D_ARRAY, m.arrN);
  glActiveTexture(GL_TEXTURE3); glBindTexture(GL_TEXTURE_2D_ARRAY, m.arrS);
  glActiveTexture(GL_TEXTURE4); glBindTexture(GL_TEXTURE_2D, in.planetTex);
  glActiveTexture(GL_TEXTURE21); glBindTexture(GL_TEXTURE_2D, in.readTex ? in.readTex : in.planetTex);
  glActiveTexture(GL_TEXTURE5); glBindTexture(GL_TEXTURE_2D, m.shadowTex[0]);
  glActiveTexture(GL_TEXTURE6); glBindTexture(GL_TEXTURE_2D, m.shadowTex[1]);
  glActiveTexture(GL_TEXTURE8); glBindTexture(GL_TEXTURE_2D, m.shadowTex[2]);

  // Grass: blades out to kGrassFar, and the same rule colours the ground past it.
  const bool  grassOn  = in.plants > 0.001f && m.progGrass != 0;
  const float kGrassFar = 48.0f;
  auto bindGrass = [&](const U& u) {
    u.f4("uGJ", (float)m.gJ[0], (float)m.gJ[1], (float)m.gJ[2], (float)m.gJ[3]);
    u.f2("uGOf", (float)m.gOf[0], (float)m.gOf[1]);
    u.f3("uP0", (float)in.p0.x, (float)in.p0.y, (float)in.p0.z);
    u.f3("uE",  (float)in.east.x, (float)in.east.y, (float)in.east.z);
    u.f3("uNn", (float)in.north.x, (float)in.north.y, (float)in.north.z);
    u.i("uPlanetTex", 4); u.i("uHasPlanetTex", in.planetTex ? 1 : 0);
    u.i("uPlanetRead", 21); u.i("uHasRead", in.readTex ? 1 : 0);
    u.v3("uPlanetColor", in.planetColor);
    u.f4("uPlants", grassOn ? in.plants : 0.0f, in.pictured ? 1.0f : 0.0f, in.climate,
         0.07f + 0.21f * in.plants * in.climate);
    u.f("uGrassSeed", (float)(in.seed % 9973u));
    u.f3("uGrassCol", 0.100f, 0.170f, 0.048f);
    u.f3("uGrassDry", 0.330f, 0.290f, 0.125f);
    u.f("uGrassFar", kGrassFar);
    glActiveTexture(GL_TEXTURE9);
    glBindTexture(GL_TEXTURE_2D, m.forestOn ? m.forestTex : 0);
    u.i("uForest", 9);
    u.f4("uForestP", m.forestOn ? 1.0f : 0.0f, 1.0f / kForestM, kTreeReach, 9.0f);
    const float* cc = kLeafCol[TreeSpeciesFor(in.warmth)];
    u.f3("uCanopyCol", cc[0], cc[1], cc[2]);
  };

  // The ground costs the most to the pixel of anything here, so it is drawn
  // after what stands on it: a pixel a rock, a tree or a blade covers is then
  // never worked out. Nothing in these passes is blended, so the order changes
  // no pixel.
  auto drawGround = [&]() {
  const U t{m.progTerrain};
  glUseProgram(m.progTerrain);
  bindCommon(t);
  bindGrass(t);
  t.f("uFast", gLandFast.ground ? 1.0f : 0.0f);
  t.f("uTorus", m.fol.on ? 1.0f : 0.0f);
  t.v3("uColIce", in.recipe.colIce); t.v3("uColLiquid", in.recipe.colLiquid);
  t.f("uReliefFar", gLandFast.reliefFar);
  t.f("uZoomK", std::min(1.0f, std::tan(f.fovYRad * 0.5f) / 0.3492f));    // a narrow view brings far ground near (0.3492 = tan of half the ordinary 38.5 degrees)
  t.i("uFarSea", (in.picSea || (in.mtnFromMap && in.ocean)) ? 1 : (!in.mtnFromMap && in.planetTex && in.recipe.liquid) ? 2 : 0);
  t.f("uIce", in.ice);
  t.v3("uSkyHorizon", skyHor); t.v3("uSkyZenith", skyZen);
  t.f("uDebug", (float)f.debug);
  glBindVertexArray(m.gridVao);
  const double topHalf = 0.5 * kTexN * (double)m.levelSpacing(m.levels - 1);
  double prevC[2] = {0, 0};
  // The rings are sized for an eye on the ground. From the air the inner ones
  // are cells far under a pixel, all of them straight below: start at the ring
  // whose cells are, from here, the size every ring's are at its edge.
  int k0 = 0;
  if (gLandFast.ground) {
    const double up = cy - (double)Height(cx, cz);
    double nearM = up;
    for (int a = 0; a < 8 && up > 32.0; ++a)
      for (int rr = 1; rr <= 2; ++rr) {
        const double rad = 0.5 * rr * up, gx = cx + rad * std::cos(a * 0.7853982), gz = cz + rad * std::sin(a * 0.7853982);
        const double dy = cy - (double)Height(gx, gz);
        nearM = std::min(nearM, dy > 0.0 ? std::sqrt(rad * rad + dy * dy) : 0.0);
      }
    if (nearM > 32.0) k0 = std::min((int)std::floor(std::log2(nearM / 16.0)), 20);
  }
  for (int k = k0; k < 24; ++k) {
    const double step = (double)kRing0 * std::pow(2.0, k);
    const double c[2] = { std::floor(cx / (2.0 * step)) * 2.0 * step, std::floor(cz / (2.0 * step)) * 2.0 * step };
    t.f("uRingStep", (float)step);
    t.f2("uRingCentre", (float)c[0], (float)c[1]);
    t.f4("uInner", (float)prevC[0], (float)prevC[1], (float)(64.0 * step), k > k0 ? 1.0f : 0.0f);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, k == k0 ? m.iboFull : m.iboRing);
    {
      const int w = k == k0 ? 0 : 1;
      GLsizei cnt[64]; const void* off[64]; int nb = 0;
      const double bs = step * (kGridN / 8), x0 = c[0] - 0.5 * kGridN * step, z0 = c[1] - 0.5 * kGridN * step;
      for (int B = 0; B < 64; ++B) {
        if (m.blkCount[w][B] <= 0) continue;
        const double bx = x0 + (B % 8) * bs - cx, bz = z0 + (B / 8) * bs - cz;
        // where the vertex shader puts the block: drawn in toward the camera as the sphere curves away
        double lx = 1e30, lz = 1e30, hx = -1e30, hz = -1e30, far = 0.0;
        for (int q = 0; q < 4; ++q) {
          const double px = bx + (q & 1) * bs, pz = bz + (q >> 1) * bs;
          const double s = 1.0 / std::sqrt(1.0 + (px * px + pz * pz) / (in.radiusM * in.radiusM));
          lx = std::min(lx, px * s); hx = std::max(hx, px * s); lz = std::min(lz, pz * s); hz = std::max(hz, pz * s);
          far = std::max(far, std::sqrt(px * px + pz * pz) * s);
        }
        const double pad = 0.04 * (std::max(hx - lx, hz - lz));
        far = std::min(far, in.radiusM * 0.999);
        const double drop = in.radiusM - std::sqrt(in.radiusM * in.radiusM - far * far);
        const float lo[3] = { (float)(lx - pad), (float)(m.hMin - cy - drop - 0.4 * step - 2.0), (float)(lz - pad) };
        const float hi[3] = { (float)(hx + pad), (float)(m.hMax - cy + 20.0), (float)(hz + pad) };
        if (!boxInView(lo, hi)) continue;
        cnt[nb] = m.blkCount[w][B]; off[nb] = (const void*)((size_t)m.blkFirst[w][B] * sizeof(unsigned)); ++nb;
      }
      if (nb > 0) glMultiDrawElements(GL_TRIANGLES, cnt, GL_UNSIGNED_INT, off, nb);
    }
    prevC[0] = c[0]; prevC[1] = c[1];
    // out to the horizon as the eye has it, and past it for what stands up over it
    const double upM = std::max(cy - (double)m.hMin, 2.0);
    const double horizon = 1.3 * std::sqrt(upM * (2.0 * in.radiusM + upM)) + 30000.0;
    if (0.5 * kGridN * step > std::max(topHalf * 1.05, horizon)) break;
  }
  };
  if (!gLandFast.ground) drawGround();

  mark(3);
  const U rk{m.progRock};
  glUseProgram(m.progRock);
  bindCommon(rk);
  rk.i("uDepthOnly", 0);
  {
    // The site's own colour at its centre, for the rocks and the dust on them.
    vec3 base = in.planetColor;
    {
      const float lm = base.x * 0.3f + base.y * 0.5f + base.z * 0.2f;
      const float green = std::clamp((base.y - std::max(base.x, base.z)) * 8.0f, 0.0f, 1.0f);
      base = vec3{ base.x + (lm * 1.20f - base.x) * green, base.y + (lm - base.y) * green, base.z + (lm * 0.78f - base.z) * green };
    }
    const float lum = base.x * 0.3f + base.y * 0.5f + base.z * 0.2f;
    rk.f3("uRockColor", base.x * 0.62f * 0.6f + lum * 0.55f * 0.4f, base.y * 0.62f * 0.6f + lum * 0.55f * 0.4f,
                        base.z * 0.62f * 0.6f + lum * 0.55f * 0.4f);
    rk.v3("uDustColor", base);
  }
  {
    // Only the rocks in view, and each with no more faces than its size on screen can show.
    int vFirst[kRockLods][kRockVars][kRockLods], vCount[kRockLods][kRockVars][kRockLods];
    const float pxPerRad = 0.5f * (float)gH / std::tan(f.fovYRad * 0.5f);
    m.vis.clear();
    static std::vector<unsigned char> pick;
    for (int l = 0; l < kRockLods; ++l) for (int v = 0; v < kRockVars; ++v) for (int d = 0; d < kRockLods; ++d) vCount[l][v][d] = 0;
    if (!hiA)
    for (int l = 0; l < kRockLods; ++l)
      for (int v = 0; v < kRockVars; ++v) {
        const int n = m.count[l][v], i0 = m.first[l][v];
        pick.assign((size_t)n, 255);
        for (int i = 0; i < n; ++i) {
          const RockInst& q = m.inst[(size_t)(i0 + i)];
          const float r = 1.8f * std::max(q.scale[0], std::max(q.scale[1], q.scale[2]));
          const double dx = q.pos[0] - cx, dz = q.pos[2] - cz;
          const double dd = std::min(std::sqrt(dx * dx + dz * dz), in.radiusM * 0.98);
          const float y = (float)(q.pos[1] - cy - (in.radiusM - std::sqrt(in.radiusM * in.radiusM - dd * dd)));
          const float lo[3] = { (float)dx - r, y - r, (float)dz - r }, hi[3] = { (float)dx + r, y + r, (float)dz + r };
          if (!boxInView(lo, hi)) continue;
          const float px = r / 1.8f * pxPerRad / std::max((float)std::sqrt(dx * dx + dz * dz + (double)y * y), 0.05f);
          pick[(size_t)i] = (unsigned char)(noCull ? l : std::min(l, px > 16.0f ? 2 : px > 4.0f ? 1 : 0));
        }
        for (int d = 0; d <= l; ++d) {
          vFirst[l][v][d] = (int)m.vis.size();
          for (int i = 0; i < n; ++i) if (pick[(size_t)i] == d) m.vis.push_back(m.inst[(size_t)(i0 + i)]);
          vCount[l][v][d] = (int)m.vis.size() - vFirst[l][v][d];
        }
      }
    if (!m.vis.empty()) {
      glBindBuffer(GL_ARRAY_BUFFER, m.instVbo);
      glBufferSubData(GL_ARRAY_BUFFER, (GLintptr)(m.inst.size() * sizeof(RockInst)), (GLsizeiptr)(m.vis.size() * sizeof(RockInst)), m.vis.data());
    }
    for (int l = 0; l < kRockLods; ++l)
      for (int v = 0; v < kRockVars; ++v)
        for (int d = 0; d <= l; ++d) {
          if (vCount[l][v][d] <= 0) continue;
          const Impl::RockMesh& R = d == l ? m.rock[l][v] : m.rockLo[l][v][d];
          glBindVertexArray(R.vao);
          glDrawElementsInstancedBaseInstance(GL_TRIANGLES, R.count, GL_UNSIGNED_INT, nullptr,
                                              vCount[l][v][d], (GLuint)(m.inst.size() + (size_t)vFirst[l][v][d]));
        }
  }

  mark(4);
  if (m.forestOn && !hiC) {
    const U tr{m.progTree};
    glUseProgram(m.progTree);
    bindCommon(tr);
    tr.i("uDepthOnly", 0);
    tr.f("uTime", f.timeS);
    {
      int vf[kTreeKinds], vn[kTreeKinds];
      const int* pf = m.tfirst[0]; const int* pn = m.tcount[0];
      if (gLandFast.trees && m.tmesh > 0) {
        // Only the trees in view and inside the distance where the last of
        // their pixels gives way to the photograph, nearest first. Every tree
        // of the scatter used to go through the vertex shader, leaf by leaf,
        // behind the camera or not.
        struct Pick { float d; int i; };
        static std::vector<Pick> pk;
        m.tvis.clear();
        for (int k = 0; k < kTreeKinds; ++k) {
          const float fade1 = (k / kTreeVars == kBush) ? kBushFade1 : kTreeFade1;
          pk.clear();
          for (int i = 0; i < m.tcount[0][k]; ++i) {
            const TreeInst& q = m.tinst[(size_t)(m.tfirst[0][k] + i)];
            float b[3];
            const float R = treeBall(q, m.tree[k], b);
            const float d = std::sqrt(b[0] * b[0] + b[2] * b[2]);
            if (d >= fade1) continue;
            const float lo[3] = { b[0] - R, b[1] - R, b[2] - R }, hi[3] = { b[0] + R, b[1] + R, b[2] + R };
            if (!boxInView(lo, hi)) continue;
            pk.push_back({ d, m.tfirst[0][k] + i });
          }
          std::sort(pk.begin(), pk.end(), [](const Pick& a, const Pick& b) { return a.d < b.d; });
          vf[k] = (int)(m.tinst.size() + (size_t)m.tmesh + m.tvis.size());
          for (const Pick& p : pk) m.tvis.push_back(m.tinst[(size_t)p.i]);
          vn[k] = (int)pk.size();
        }
        if (!m.tvis.empty()) {
          glBindBuffer(GL_ARRAY_BUFFER, m.treeInstVbo);
          glBufferSubData(GL_ARRAY_BUFFER, (GLintptr)((m.tinst.size() + (size_t)m.tmesh) * sizeof(TreeInst)),
                          (GLsizeiptr)(m.tvis.size() * sizeof(TreeInst)), m.tvis.data());
        }
        pf = vf; pn = vn;
      }
      drawTrees(tr, 0.0f, pf, pn);
    }
    const U im{m.progImp};
    glUseProgram(m.progImp);
    bindCommon(im);
    im.i("uDepthOnly", 0);
    im.f("uFastT", gLandFast.trees ? 1.0f : 0.0f);
    static const bool farOff = std::getenv("LAND_FARTREES") && std::atoi(std::getenv("LAND_FARTREES")) == 0;
    const bool farOn = m.progFar != 0 && !farOff;
    if (farOn) im.f2("uFarFade", kFarTree0, kFarTree1); else im.f2("uFarFade", 1e9f, 2e9f);
    drawImpostors(im, gLandFast.trees);
    // Trees from there to the horizon, made on the GPU: nothing is stored for them.
    if (farOn) {
      const U fr{m.progFar};
      glUseProgram(m.progFar);
      bindCommon(fr);
      bindGrass(fr);
      fr.i("uDepthOnly", 0);
      glActiveTexture(GL_TEXTURE10); glBindTexture(GL_TEXTURE_2D_ARRAY, m.impCol);
      glActiveTexture(GL_TEXTURE11); glBindTexture(GL_TEXTURE_2D_ARRAY, m.impNrm);
      fr.i("uImpCol", 10); fr.i("uImpNrm", 11);
      fr.f("uTile", (float)kImpTile);
      fr.i("uLayer", 0);
      fr.f2("uFade", kTreeFade0, kTreeFade1);
      fr.f("uUnder", std::clamp(in.forest * 1.4f, 0.0f, 1.0f) * 0.8f);
      fr.f2("uClimate", in.warmth, in.lapse);
      float impK[kTreeKinds * 2];
      for (int k = 0; k < kTreeKinds; ++k) { impK[k * 2] = m.tree[k].boundY; impK[k * 2 + 1] = m.tree[k].boundR; }
      glUniform2fv(fr.loc("uImpK[0]"), kTreeKinds, impK);
      if (!m.grassCmd) glGenBuffers(1, &m.grassCmd);
      const double eyeUp = cy - (double)Height(cx, cz);
      const double reach = TopHalfExtentM(in.radiusM) * 0.9;
      const float  salt  = (float)(in.seed % 977U) + std::floor(in.siteSeed[1] * 13.0f);
      glBindVertexArray(m.vaoTri);
      static std::vector<GLuint> cmd;
      for (int k = 0; k < kFarRings; ++k) {
        const float a  = k == 0 ? kFarTree1 : 2.0f * kTreeReach * std::pow(2.0f, (float)(k - 1));
        const float a0 = k == 0 ? kFarTree0 : 0.85f * a;
        const float b  = 2.0f * kTreeReach * std::pow(2.0f, (float)k);
        const float b0 = (k == kFarRings - 1 ? 0.6f : 0.85f) * b;
        if ((double)a > reach) break;
        const float cell = 7.0f * std::pow(2.0f, (float)k);
        const int   side = 2 * (int)std::ceil(b / cell) + 2;
        const int   nbx  = (side + 31) / 32;
        fr.f("uCell", cell); fr.i("uSide", side); fr.i("uBlocksX", nbx);
        fr.f4("uBand", a0, a, b0, b);
        fr.f4("uFarP", salt + 37.0f * (float)k, k == 0 ? kTreeReach : a, kTreeReach, kFarGrow);
        cmd.clear();
        const double fx = std::floor(cx / (double)cell), fz = std::floor(cz / (double)cell);
        for (int by = 0; by < nbx; ++by)
          for (int bx = 0; bx < nbx; ++bx) {
            const double x0 = (fx + bx * 32 - side / 2) * cell - cx, x1 = x0 + 33.0 * cell;
            const double z0 = (fz + by * 32 - side / 2) * cell - cz, z1 = z0 + 33.0 * cell;
            const double nx = std::max(std::max(x0, -x1), 0.0), nz = std::max(std::max(z0, -z1), 0.0);
            const double mx = std::max(std::fabs(x0), std::fabs(x1)), mz = std::max(std::fabs(z0), std::fabs(z1));
            const double nearD = std::sqrt(nx * nx + nz * nz), farD = std::sqrt(mx * mx + mz * mz);
            if (!noCull) {
              if (nearD >= (double)b || farD <= (double)a0) continue;
              const float pad = 60.0f * std::pow(2.0f, 0.5f * (float)k);
              const float lo[3] = { (float)x0 - pad, (float)(-eyeUp - farD - 300.0), (float)z0 - pad };
              const float hi[3] = { (float)x1 + pad, (float)(-eyeUp + farD + 300.0), (float)z1 + pad };
              if (!boxInView(lo, hi)) continue;
            }
            cmd.insert(cmd.end(), { 4u, 1024u, 0u, (GLuint)((by * nbx + bx) * 1024) });
          }
        if (cmd.empty()) continue;
        glBindBuffer(GL_DRAW_INDIRECT_BUFFER, m.grassCmd);
        glBufferData(GL_DRAW_INDIRECT_BUFFER, (GLsizeiptr)(cmd.size() * sizeof(GLuint)), cmd.data(), GL_STREAM_DRAW);
        glMultiDrawArraysIndirect(GL_TRIANGLE_STRIP, nullptr, (GLsizei)(cmd.size() / 4), 0);
      }
    }
  }

  mark(5);
  if (grassOn && !hiA) {
    const U g{m.progGrass};
    glUseProgram(m.progGrass);
    bindCommon(g);
    bindGrass(g);
    g.f("uTime", f.timeS);
    if (!m.grassCmd) glGenBuffers(1, &m.grassCmd);
    const double eyeUp = cy - (double)Height(cx, cz);
    glBindVertexArray(m.vaoTri);
    // Each ring out: twice the reach, half the blades per square metre, wider blades.
    float inner = 0.0f;
    for (int k = 0; k < 5; ++k) {
      const float outer = 3.0f * std::pow(2.0f, (float)k);
      const float cell  = 0.032f * std::pow(1.5f, (float)k);
      const int   side  = 2 * (int)std::ceil(outer * 1.16f / cell) + 2;
      g.f("uCell", cell); g.i("uSide", side);
      g.f2("uBand", inner, outer);
      g.f("uWidth", 0.013f * std::pow(1.6f, (float)k));
      const int nbx = (side + 31) / 32;
      g.i("uBlocksX", nbx);
      static std::vector<GLuint> cmd;
      cmd.clear();
      const double fx = std::floor(cx / (double)cell), fz = std::floor(cz / (double)cell);
      for (int by = 0; by < nbx; ++by)
        for (int bx = 0; bx < nbx; ++bx) {
          const double x0 = (fx + bx * 32 - side / 2) * cell - cx, x1 = x0 + 33.0 * cell;
          const double z0 = (fz + by * 32 - side / 2) * cell - cz, z1 = z0 + 33.0 * cell;
          const double nx = std::max(std::max(x0, -x1), 0.0), nz = std::max(std::max(z0, -z1), 0.0);
          const double mx = std::max(std::fabs(x0), std::fabs(x1)), mz = std::max(std::fabs(z0), std::fabs(z1));
          const double nearD = std::sqrt(nx * nx + nz * nz), farD = std::sqrt(mx * mx + mz * mz);
          if (!noCull) {
            if (nearD >= outer * 1.15 || farD < inner * 0.85) continue;          // wholly outside this ring's band
            const float lo[3] = { (float)x0, (float)(-eyeUp - farD - 1.0), (float)z0 };
            const float hi[3] = { (float)x1, (float)(-eyeUp + farD + 1.5), (float)z1 };
            if (!boxInView(lo, hi)) continue;
          }
          cmd.insert(cmd.end(), { 7u, 1024u, 0u, (GLuint)((by * nbx + bx) * 1024) });
        }
      if (cmd.empty()) { inner = outer; continue; }
      glBindBuffer(GL_DRAW_INDIRECT_BUFFER, m.grassCmd);
      glBufferData(GL_DRAW_INDIRECT_BUFFER, (GLsizeiptr)(cmd.size() * sizeof(GLuint)), cmd.data(), GL_STREAM_DRAW);
      glMultiDrawArraysIndirect(GL_TRIANGLE_STRIP, nullptr, (GLsizei)(cmd.size() / 4), 0);
      inner = outer;
    }
  }
  if (gLandFast.ground) { mark(6); drawGround(); mark(3); }

  } else {
    // no ground: its buffer says so everywhere
    m.target(f.targetW, f.targetH, gW, gH);
    glBindFramebuffer(GL_FRAMEBUFFER, m.landFbo);
    const GLenum two[2] = { GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1 };
    glDrawBuffers(2, two);
    glViewport(0, 0, gW, gH);
    const float c0[4] = { 0, 0, 0, 0 }, c1[4] = { 1e9f, 0, 0, 0 };
    glClearBufferfv(GL_COLOR, 0, c0);
    glClearBufferfv(GL_COLOR, 1, c1);
  }

  mark(6);
  // ── over the sky ──
  // First a copy of what is there now, for the water to mirror.
  static const bool noMirror = std::getenv("LAND_NOMIRROR") != nullptr;
  const bool mirror = m.spaceTex != 0 && !noMirror && f.fade > 0.0f && !so;
  if (mirror) {
    glBindFramebuffer(GL_READ_FRAMEBUFFER, f.targetFbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m.spaceFbo);
    glBlitFramebuffer(0, 0, f.targetW, f.targetH, 0, 0, (f.targetW + 1) / 2, (f.targetH + 1) / 2, GL_COLOR_BUFFER_BIT, GL_LINEAR);
  }
  glBindFramebuffer(GL_FRAMEBUFFER, f.targetFbo);
  glViewport(0, 0, f.targetW, f.targetH);
  glDisable(GL_DEPTH_TEST); glDepthMask(GL_FALSE);
  glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  const U c{m.progComp};
  glUseProgram(m.progComp);
  glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, m.landCol);
  glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, m.landDist);
  c.i("uColor", 0); c.i("uDistTex", 1);
  // always given its own unit: left at 0 it would share one with a flat texture, and nothing at all would be drawn
  c.i("uNoise3", 13); c.f("uNoiseOn", 0.0f);
  c.f("uCloudSunOn", 0.0f);
  // (Every 3D texture of this program has its unit before anything is drawn with it. The air's two got theirs
  // further down, after the weather map: on a session's first frame they stood at unit 0 with a 2D one, the
  // map's draw failed without a word and there was no cloud until something drew it again.)
  c.i("uAirIns", 22); c.i("uAirTr", 23);
  const float* vw = f.hasSky ? f.skyView : f.view;
  const float vinv[9] = { vw[0], vw[3], vw[6], vw[1], vw[4], vw[7], vw[2], vw[5], vw[8] };
  c.m3("uViewInv", vinv);
  c.f("uFade", f.fade); c.f("uGFade", so ? 1.0f : f.groundFade);
  c.f("uGlobeUnder", (so || f.groundFade < 1.0f) ? 1.0f : 0.0f);
  const float th = std::tan(f.fovYRad * 0.5f);
  c.f2("uTanHalf", th * (float)f.targetW / (float)std::max(f.targetH, 1), th);
  c.f("uHasAir", hasAir ? 1.0f : 0.0f);
  c.f("uDim", f.dim);
  c.f("uRadiusM", (float)radiusM); c.f("uThickM", std::max(f.thickM, 1.0f));
  c.f("uFalloff", f.falloff); c.f("uIntensity", f.intensity);
  c.v3("uScatter", f.scatter);
  c.f("uCamAlt", f.hasSky ? f.skyAltM : f.camAltM);
  c.f2("uCamXZ", (float)cx, (float)cz);
  c.f("uTime", f.timeS);
  c.f("uCloudTime", f.cloudTimeS);
  c.f4("uGJ", (float)m.gJ[0], (float)m.gJ[1], (float)m.gJ[2], (float)m.gJ[3]);
  c.f2("uGOf", (float)m.gOf[0], (float)m.gOf[1]);
  // The view's frame in the planet's own space, at the point under the eye: east, out, south.
  double fr[3][3];
  if (f.hasSky) std::memcpy(fr, f.fr, sizeof(fr));
  else {
    const double rc = radiusM + (double)f.camAltM;       // the camera stands on the site's flat map, this far out
    const double p[3] = { in.p0.x + (in.east.x * cx - in.north.x * cz) / rc,
                          in.p0.y + (in.east.y * cx - in.north.y * cz) / rc,
                          in.p0.z + (in.east.z * cx - in.north.z * cz) / rc };
    const double pl = std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
    for (int k = 0; k < 3; ++k) fr[1][k] = p[k] / pl;
    const double e[3] = { in.east.x, in.east.y, in.east.z }, n[3] = { in.north.x, in.north.y, in.north.z };
    const double ed = e[0] * fr[1][0] + e[1] * fr[1][1] + e[2] * fr[1][2];
    double el = 0.0;
    for (int k = 0; k < 3; ++k) { fr[0][k] = e[k] - ed * fr[1][k]; el += fr[0][k] * fr[0][k]; }
    el = std::sqrt(std::max(el, 1e-30));
    for (int k = 0; k < 3; ++k) fr[0][k] /= el;
    const double nd = n[0] * fr[1][0] + n[1] * fr[1][1] + n[2] * fr[1][2];
    double nl = 0.0;
    for (int k = 0; k < 3; ++k) { fr[2][k] = -(n[k] - nd * fr[1][k]); nl += fr[2][k] * fr[2][k]; }
    nl = std::sqrt(std::max(nl, 1e-30));
    for (int k = 0; k < 3; ++k) fr[2][k] /= nl;
  }
  c.f4("uGlobeCloud0", f.cloudGlobe ? f.cloudCover : 0.0f, f.cloudScale, f.cloudBanded, f.cloudTurb);
  c.f4("uGlobeCloud1", f.cloudSoft, 0.0f, f.cloudWhite, f.cloudDrift);
  glActiveTexture(GL_TEXTURE5); glBindTexture(GL_TEXTURE_2D, m.spaceTex);
  c.i("uSpaceTex", 5); c.f("uSpaceOn", mirror ? 1.0f : 0.0f);
  c.i("uGlintCount", f.glintCount);
  for (int i = 0; i < f.glintCount && i < 3; ++i) {
    const std::string k = "[" + std::to_string(i) + "]";
    c.v3(("uGlintDir" + k).c_str(), f.glintDir[i]); c.v3(("uGlintCol" + k).c_str(), f.glintCol[i]);
  }
  c.f("uDebug", (float)f.debug);
  c.v3("uSunDir", f.hasSky ? f.skySun : f.sunDir); c.v3("uSunCol", f.sunCol);
  c.v3("uSkyAmb", skyAmb); c.v3("uSkyAmbDay", skyAmbDay);
  c.f4("uCloud", hasAir ? f.cloudCover : 0.0f, f.cloudWhite, f.cloudDrift, f.cloudSoft);
  c.v3("uCloudTint", f.cloudTint);
  {
    const float base = (float)std::max(1200.0, radiusM * 2.4e-4);
    c.f2("uCloudAlt", base, base * 7.0f);       // from the flat bases to where a storm's top spreads out
  }
  glBindVertexArray(m.vaoTri);
  static const bool skyFull = std::getenv("LAND_SKYFULL") != nullptr;
  static const bool noLut = std::getenv("LAND_NOLUT") != nullptr;
  const bool lutOn = hasAir && !noLut;
  if (lutOn) {
    const int LW = 512, LH = 128;
    if (!m.lutTex) {
      glGenTextures(1, &m.lutTex);
      glBindTexture(GL_TEXTURE_2D, m.lutTex);
      glTexStorage2D(GL_TEXTURE_2D, 1, GL_R32F, LW, LH);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      glGenFramebuffers(1, &m.lutFbo);
      glBindFramebuffer(GL_FRAMEBUFFER, m.lutFbo);
      glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m.lutTex, 0);
      m.lutKey[0] = -1;
    }
    glActiveTexture(GL_TEXTURE3); glBindTexture(GL_TEXTURE_2D, m.lutTex);
    c.i("uSunLut", 3);
    const double key[3] = { radiusM, (double)std::max(f.thickM, 1.0f), (double)f.falloff };
    if (key[0] != m.lutKey[0] || key[1] != m.lutKey[1] || key[2] != m.lutKey[2]) {
      glBindFramebuffer(GL_FRAMEBUFFER, m.lutFbo);
      const GLenum one[1] = { GL_COLOR_ATTACHMENT0 };
      glDrawBuffers(1, one);
      glViewport(0, 0, LW, LH);
      glDisable(GL_BLEND);
      c.i("uPass", 3); c.i("uSunLutOn", 0);
      glDrawArrays(GL_TRIANGLES, 0, 3);
      glEnable(GL_BLEND);
      glBindFramebuffer(GL_FRAMEBUFFER, f.targetFbo);
      glViewport(0, 0, f.targetW, f.targetH);
      m.lutKey[0] = key[0]; m.lutKey[1] = key[1]; m.lutKey[2] = key[2];
    }
  }
  c.i("uSunLutOn", lutOn ? 1 : 0);
  // Where clouds stand and how tall they grow changes over kilometres, and every
  // step of every cloud ray asks for it: drawn once, over all the sky in reach.
  static const bool noWeather = std::getenv("LAND_NOWEATHER") != nullptr;
  const bool weatherOn = hasAir && f.cloudCover > 0.001f && !noWeather;
  if (weatherOn) {
    // The stored cloud noise: filled a few slices a frame the first time
    // clouds are drawn, used once it is whole.
    {
      const int NN = 96;
      m.noiseFill(8);
      const bool on = m.noise3 && m.noiseSlice >= NN;
      glActiveTexture(GL_TEXTURE13); glBindTexture(GL_TEXTURE_3D, on ? m.noise3 : 0);
      c.f("uNoiseOn", on ? 1.0f : 0.0f);
      c.f4("uNoiseMean", m.noiseMean[0], m.noiseMean[1], m.noiseMean[2], m.noiseMean[3]);
    }
    // (The globe's cloud has no shape finer than tens of kilometres: the map need not be large. It was 2048 while it also held cells.)
    const int WN = 768;
    const double R = radiusM;
    const float base = (float)std::max(1200.0, R * 2.4e-4);
    const double top = (double)base * 7.0;
    if (!m.weatherTex) {
      glGenTextures(1, &m.weatherTex);
      glBindTexture(GL_TEXTURE_2D, m.weatherTex);
      glTexStorage2D(GL_TEXTURE_2D, 1, GL_RG16F, WN, WN);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      glGenFramebuffers(1, &m.weatherFbo);
      glBindFramebuffer(GL_FRAMEBUFFER, m.weatherFbo);
      glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m.weatherTex, 0);
      glBindFramebuffer(GL_FRAMEBUFFER, f.targetFbo);
      m.weatherHalf = -1.0;
    }
    glActiveTexture(GL_TEXTURE4); glBindTexture(GL_TEXTURE_2D, m.weatherTex);
    c.i("uWeather", 4);
    auto drawMap = [&](double half) {
      glBindFramebuffer(GL_FRAMEBUFFER, m.weatherFbo);
      const GLenum one[1] = { GL_COLOR_ATTACHMENT0 };
      glDrawBuffers(1, one);
      glViewport(0, 0, WN, WN);
      glDisable(GL_BLEND);
      c.i("uPass", 4);
      glDrawArrays(GL_TRIANGLES, 0, 3);
      glEnable(GL_BLEND);
      glBindFramebuffer(GL_FRAMEBUFFER, f.targetFbo);
      glViewport(0, 0, f.targetW, f.targetH);
      (void)half;
    };
    if (f.cloudGlobe) {
      // The globe's own deck. The map is of the planet round the point under
      // the eye, as far as cloud can be seen from this height; it is looked up
      // by the place on the planet, turned by how far the deck has drifted
      // since, so nothing jumps when it is drawn again.
      auto dot = [](const double* a, const double* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
      auto rotY = [](const double* v, double a, double* o) {          // about the planet's axis: longitude grows by a
        const double cs = std::cos(a), sn = std::sin(a);
        o[0] = v[0] * cs - v[2] * sn; o[1] = v[1]; o[2] = v[0] * sn + v[2] * cs;
      };
      const double a0  = std::max((double)f.camAltM, 0.0);
      const double th  = std::min(std::acos(R / (R + a0)) + std::acos(R / (R + top)) + 70000.0 / R, 1.2);
      const double reach = R * std::tan(th) * 1.05;
      const double phase = (double)f.cloudDrift;
      const double shear = phase * (double)f.cloudBanded * 1.5;
      const float  look[6] = { f.cloudCover, f.cloudScale, f.cloudBanded, f.cloudTurb, f.cloudSoft, (float)R };
      float toMap[9];
      double camOff = 0.0, camOut = 1.0;
      auto mapMatrix = [&]() {
        for (int col = 0; col < 3; ++col) {
          double v[3];
          rotY(fr[col], phase - m.weatherPhase, v);
          for (int r = 0; r < 3; ++r) toMap[r * 3 + col] = (float)dot(m.weatherB[r], v);
        }
        camOut = (double)toMap[4];
        camOff = camOut > 0.05 ? R * std::sqrt((double)toMap[1] * toMap[1] + (double)toMap[7] * toMap[7]) / camOut : 1e30;
      };
      mapMatrix();
      ++m.weatherAge;
      const bool stale = m.weatherGlobe != 1 || m.weatherHalf <= 0.0 || std::memcmp(look, m.weatherLook, sizeof(look)) != 0
                      || camOff + reach > m.weatherHalf || reach * 3.2 < m.weatherHalf
                      || std::fabs(shear - m.weatherShear) > 0.0005;
      if (stale) {
        for (int r = 0; r < 3; ++r) for (int k = 0; k < 3; ++k) m.weatherB[r][k] = fr[r][k];
        m.weatherPhase = phase; m.weatherShear = shear; m.weatherGlobe = 1;
        // drawn again a moment ago (the deck is sweeping over, or the camera is): wider, so it lasts longer
        m.weatherHalf = reach * (m.weatherAge < 90 ? 2.0 : 1.25);
        m.weatherAge = 0;
        std::memcpy(m.weatherLook, look, sizeof(look));
        c.f3("uWP0", (float)fr[1][0], (float)fr[1][1], (float)fr[1][2]);
        c.f3("uWE",  (float)fr[0][0], (float)fr[0][1], (float)fr[0][2]);
        c.f3("uWN",  (float)-fr[2][0], (float)-fr[2][1], (float)-fr[2][2]);
        c.f4("uWeatherMap", 0.0f, 0.0f, (float)(0.5 / m.weatherHalf), 0.0f);
        drawMap(m.weatherHalf);
        mapMatrix();
      }
      // The clouds' own shapes ride with the deck and a little wind. With time
      // played fast the deck sweeps over faster than a shape can be followed:
      // the cover still goes at its true pace, the shapes at most 30 m a frame.
      float toDeck[9];
      {
        const double trueA = phase + (double)f.cloudTimeS * 18.0 / R, cap = 30.0 / R;
        double dA = m.deckInit ? trueA - m.deckTrue : 0.0;
        m.deckTrue = trueA; m.deckInit = true;
        dA = std::clamp(dA, -4.0 * cap, 4.0 * cap);
        m.deckVel += (dA - m.deckVel) * 0.1;
        m.deckAngle += std::clamp(m.deckVel, -cap, cap);
        for (int col = 0; col < 3; ++col) {
          double v[3];
          rotY(fr[col], m.deckAngle, v);
          for (int r = 0; r < 3; ++r) toDeck[r * 3 + col] = (float)v[r];
        }
      }
      c.m3("uToMap", toMap); c.m3("uToDeck", toDeck);
      // Blasts, with ground zero put in the frame under the eye (the one the deck is looked up by).
      c.i("uBlastN", f.blastN);
      for (int b = 0; b < f.blastN; ++b) {
        const double g[3] = { f.blastA[b * 4], f.blastA[b * 4 + 1], f.blastA[b * 4 + 2] };
        const std::string ia = "uBlastA[" + std::to_string(b) + "]", ib = "uBlastB[" + std::to_string(b) + "]";
        c.f4(ia.c_str(), (float)dot(fr[0], g), (float)dot(fr[1], g), (float)dot(fr[2], g), f.blastA[b * 4 + 3]);
        c.f4(ib.c_str(), f.blastB[b * 4], f.blastB[b * 4 + 1], f.blastB[b * 4 + 2], f.blastB[b * 4 + 3]);
      }
      c.f4("uWeatherMap", 0.0f, 0.0f, (float)(0.5 / m.weatherHalf), 2.0f);
      // Cloud toward the sun, stored by place and height: filled whole when the
      // map is drawn again, a few heights a frame when only the sun has moved
      // against the deck.
      if (gLandFast.cloudLight) {
        const vec3  sv = f.hasSky ? f.skySun : f.sunDir;
        const float sl[3] = { sv.x, sv.y, sv.z };
        double sm[3], sdk[3];
        for (int r = 0; r < 3; ++r) {
          sm[r]  = (double)toMap[r * 3] * sl[0] + (double)toMap[r * 3 + 1] * sl[1] + (double)toMap[r * 3 + 2] * sl[2];
          sdk[r] = (double)toDeck[r * 3] * sl[0] + (double)toDeck[r * 3 + 1] * sl[1] + (double)toDeck[r * 3 + 2] * sl[2];
        }
        // The two far looks toward the sun read the weather map itself (the
        // shader's sunFar): a stored block of them, three times coarser than
        // the map, drew staircases where the light turns at dusk.
        c.f3("uSunMap", (float)sm[0], (float)sm[1], (float)sm[2]);
        c.f3("uSunDeck", (float)sdk[0], (float)sdk[1], (float)sdk[2]);
        c.f("uCloudSunOn", 1.0f);
      }
    } else {
      const double reach = (std::sqrt(2.0 * R * top) + 70000.0) * 1.05;
      const double gcx = m.gJ[0] * cx + m.gJ[1] * cz + m.gOf[0], gcz = m.gJ[2] * cx + m.gJ[3] * cz + m.gOf[1];
      const double wx = gcx + (double)f.cloudDrift * 4000.0 + (double)f.cloudTimeS * 18.0;
      const double wz = gcz + (double)f.cloudDrift * 900.0 + (double)f.cloudTimeS * 5.0;
      const double slack = 0.12 * reach, half = reach + slack;
      if (m.weatherGlobe != 0 || m.weatherHalf != half || std::fabs(wx - m.weatherC[0]) > slack || std::fabs(wz - m.weatherC[1]) > slack) {
        m.weatherC[0] = wx; m.weatherC[1] = wz; m.weatherHalf = half; m.weatherGlobe = 0;
        c.f4("uWeatherMap", (float)wx, (float)wz, (float)(0.5 / half), 0.0f);
        drawMap(half);
      }
      c.f4("uWeatherMap", (float)m.weatherC[0], (float)m.weatherC[1], (float)(0.5 / m.weatherHalf), 1.0f);
    }
  } else c.f4("uWeatherMap", 0.0f, 0.0f, 1.0f, 0.0f);
  // The sky by direction, for water to mirror. A quarter of it a frame in the
  // main view (what it shows changes slowly, and the sea blurs it); whole for
  // a picture that stands alone.
  const bool domeOn = gLandFast.water && hasAir && !so;
  if (domeOn) {
    const int DN = 256;
    if (!m.domeTex) {
      m.domeTex = MakeTex2D(GL_RGBA16F, DN, GL_LINEAR);
      glGenFramebuffers(1, &m.domeFbo);
      glBindFramebuffer(GL_FRAMEBUFFER, m.domeFbo);
      glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m.domeTex, 0);
      m.domeValid = false;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, m.domeFbo);
    glViewport(0, 0, DN, DN);
    glDisable(GL_BLEND);
    c.i("uPass", 5);
    const bool whole = !f.live || !m.domeValid;
    const GLboolean wasSc = glIsEnabled(GL_SCISSOR_TEST);
    GLint sb[4]; glGetIntegerv(GL_SCISSOR_BOX, sb);
    if (whole) glDisable(GL_SCISSOR_TEST);
    else { glEnable(GL_SCISSOR_TEST); glScissor(0, m.domeRow * (DN / 4), DN, DN / 4); m.domeRow = (m.domeRow + 1) & 3; }
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glScissor(sb[0], sb[1], sb[2], sb[3]);
    if (wasSc) glEnable(GL_SCISSOR_TEST); else glDisable(GL_SCISSOR_TEST);
    m.domeValid = true;
    glEnable(GL_BLEND);
    glBindFramebuffer(GL_FRAMEBUFFER, f.targetFbo);
    glViewport(0, 0, f.targetW, f.targetH);
    glActiveTexture(GL_TEXTURE19); glBindTexture(GL_TEXTURE_2D, m.domeTex);
  }
  c.i("uDome", 19); c.f("uDomeOn", domeOn ? 1.0f : 0.0f); c.f("uFastW", gLandFast.water ? 1.0f : 0.0f);
  const bool skyHalf = hasAir && !skyFull;
  if (skyHalf) {
    const int hw = (f.targetW + 1) / 2, hh = (f.targetH + 1) / 2;
    const GLenum three[3] = { GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1, GL_COLOR_ATTACHMENT2 };
    if (!m.keepTried) {
      m.keepTried = true;
      m.progKeep = LinkProgram({ CompileStage(GL_VERTEX_SHADER, kTriVS, "tri"),
                                 CompileStage(GL_FRAGMENT_SHADER, ReadWithIncludes("src/shaders/landSkyKeepFrag.glsl"), "landSkyKeepFrag") }, "sky keep");
    }
    // Sky kept from the last frame is good while nothing in it has gone
    // further than a texel shows in the frames a texel waits for its turn:
    // the camera against the nearest cloud, the cloud cover over the ground,
    // the sun. Past that (fast flight near cloud, time played fast) the whole
    // pass is run, as it always was.
    Impl::SkyKeep& K = m.skyKeep;
    const float  cbase  = (float)std::max(1200.0, radiusM * 2.4e-4);
    const double a0s    = std::max((double)(f.hasSky ? f.skyAltM : f.camAltM), 0.0);
    const bool   cloudy = hasAir && f.cloudCover > 0.001f;
    const vec3   sunS   = f.hasSky ? f.skySun : f.sunDir;
    const float  thX    = th * (float)f.targetW / (float)std::max(f.targetH, 1);
    double pos[3] = { cx, cy, cz };
    if (f.hasSky) for (int a = 0; a < 3; ++a) pos[a] = f.fr[1][a] * (radiusM + a0s);
    const double deck = cloudy ? ((double)f.cloudDrift + (double)f.cloudTimeS * 18.0 / radiusM) * radiusM : 0.0;
    // From the sky alone to the ground coming in, the sky is the same sky (it is
    // worked out under the fading ground too): the last picture still holds.
    bool part = gLandFast.sky && f.live && K.valid && m.progKeep && K.hasSky == f.hasSky
             && (K.so == so || (K.so && !so && f.groundFade < 0.05f));
    if (part) {
      const double nearM = !cloudy ? 20000.0
                         : std::max(a0s < cbase ? cbase - a0s : a0s > cbase * 7.63 ? a0s - cbase * 7.63 : 0.0, 300.0);
      const double mv = std::sqrt((pos[0] - K.pos[0]) * (pos[0] - K.pos[0]) + (pos[1] - K.pos[1]) * (pos[1] - K.pos[1]) +
                                  (pos[2] - K.pos[2]) * (pos[2] - K.pos[2]))
                      + std::fabs(deck - K.deck) + (cloudy ? std::fabs(m.deckVel) * radiusM : 0.0);
      const double texel = 4.0 * (double)th / (double)std::max(f.targetH, 1);
      const double ds = std::sqrt((double)(sunS.x - K.sun.x) * (sunS.x - K.sun.x) + (double)(sunS.y - K.sun.y) * (sunS.y - K.sun.y) +
                                  (double)(sunS.z - K.sun.z) * (sunS.z - K.sun.z));
      part = mv / nearM < 0.6 * texel && ds < 3.5e-4 && std::fabs(f.dim - K.dim) <= 0.004f * K.dim;
    }
    std::swap(m.skyTex, m.skyOld); std::swap(m.frontTex, m.frontOld); std::swap(m.skyOk, m.okOld);
    glBindFramebuffer(GL_FRAMEBUFFER, m.skyFbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m.skyTex, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, m.frontTex, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT2, GL_TEXTURE_2D, m.skyOk, 0);
    glDrawBuffers(3, three);
    glDisable(GL_BLEND);
    c.i("uPass", 1);
    if (part) {
      static const int phx[4] = { 0, 1, 1, 0 }, phy[4] = { 0, 1, 0, 1 };
      K.phase = (K.phase + 1) & 3;
      glBindFramebuffer(GL_FRAMEBUFFER, m.skyQFbo);
      glDrawBuffers(2, three);
      glViewport(0, 0, (hw + 1) / 2, (hh + 1) / 2);
      c.f4("uKeep", (float)phx[K.phase], (float)phy[K.phase], 1.0f, 0.0f);
      c.f2("uKeepSize", (float)hw, (float)hh);
      glDrawArrays(GL_TRIANGLES, 0, 3);
      c.f4("uKeep", 0.0f, 0.0f, 0.0f, 0.0f);
      const U k{m.progKeep};
      glUseProgram(m.progKeep);
      glBindFramebuffer(GL_FRAMEBUFFER, m.skyFbo);
      glViewport(0, 0, hw, hh);
      glActiveTexture(GL_TEXTURE14); glBindTexture(GL_TEXTURE_2D, m.skyQ);
      glActiveTexture(GL_TEXTURE15); glBindTexture(GL_TEXTURE_2D, m.frontQ);
      glActiveTexture(GL_TEXTURE16); glBindTexture(GL_TEXTURE_2D, m.skyOld);
      glActiveTexture(GL_TEXTURE17); glBindTexture(GL_TEXTURE_2D, m.frontOld);
      glActiveTexture(GL_TEXTURE18); glBindTexture(GL_TEXTURE_2D, m.okOld);
      k.i("uColor", 0); k.i("uQSky", 14); k.i("uQFront", 15); k.i("uOSky", 16); k.i("uOFront", 17); k.i("uOOk", 18);
      glUniform2i(k.loc("uPhase"), phx[K.phase], phy[K.phase]);
      k.m3("uViewInv", vinv); k.m3("uPrevViewInv", K.vinv);
      k.f2("uTanHalf", thX, th); k.f2("uPrevTanHalf", K.tanX, K.tanY);
      k.f("uAll", (!so && f.groundFade < 1.0f) ? 1.0f : 0.0f);
      k.f("uFront", (cloudy && a0s >= (double)cbase) ? 1.0f : 0.0f);
      glDrawArrays(GL_TRIANGLES, 0, 3);
      glUseProgram(m.progComp);
    } else {
      glViewport(0, 0, hw, hh);
      c.f4("uKeep", 0.0f, 0.0f, 0.0f, 0.0f);
      glDrawArrays(GL_TRIANGLES, 0, 3);
    }
    K.valid = true; K.hasSky = f.hasSky; K.so = so;
    std::memcpy(K.vinv, vinv, sizeof(K.vinv));
    K.tanX = thX; K.tanY = th; K.dim = f.dim; K.sun = sunS; K.deck = deck;
    for (int a = 0; a < 3; ++a) K.pos[a] = pos[a];
    glEnable(GL_BLEND);
    glBindFramebuffer(GL_FRAMEBUFFER, f.targetFbo);
    glViewport(0, 0, f.targetW, f.targetH);
    glActiveTexture(GL_TEXTURE2); glBindTexture(GL_TEXTURE_2D, m.skyTex);
    c.i("uSkyTex", 2);
    glActiveTexture(GL_TEXTURE12); glBindTexture(GL_TEXTURE_2D, m.frontTex);
    c.i("uFrontTex", 12);
  }
  mark(7);
  // The air over the ground: worked out for a small block of the view and
  // looked up by each ground pixel, where each used to march it.
  const bool airLut = gLandFast.air && hasAir && !so;
  glActiveTexture(GL_TEXTURE22); glBindTexture(GL_TEXTURE_3D, 0);
  glActiveTexture(GL_TEXTURE23); glBindTexture(GL_TEXTURE_3D, 0);
  c.i("uAirIns", 22); c.i("uAirTr", 23);
  c.f("uAirLut", airLut ? 1.0f : 0.0f);
  c.f("uGScale", (gW != f.targetW || gH != f.targetH) ? 1.0f : 0.0f);
  if (airLut) {
    const int AW = 64, AH = 36, AD = 64;
    if (!m.airFbo) {
      glGenFramebuffers(1, &m.airFbo);
      GLuint* tx[2] = { &m.airIns, &m.airTr };
      for (int i = 0; i < 2; ++i) {
        glGenTextures(1, tx[i]);
        glBindTexture(GL_TEXTURE_3D, *tx[i]);
        glTexImage3D(GL_TEXTURE_3D, 0, GL_RGBA16F, AW, AH, AD, 0, GL_RGBA, GL_FLOAT, nullptr);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
      }
      glBindTexture(GL_TEXTURE_3D, 0);
    }
    const double upA = std::max((double)f.camAltM, 0.0);
    const float  airMax = (float)std::max(6.0e5, 1.15 * std::sqrt(upA * (2.0 * radiusM + upA)) + 5.0e4);
    c.f("uAirMax", airMax);
    // From high up no ground is nearer than the ground below: the distances
    // kept start there, or they are too far apart where the ground is and
    // show as rings round the point under the camera.
    const double upG = cy - (double)Height(cx, cz);
    c.f("uAirMin", upG > 2000.0 ? (float)(0.8 * upG) : 0.0f);
    // From above all the ground the block is kept by the ground's height (see
    // the shader, pass 7): 32 heights between the lowest and highest there is.
    const double hHi = std::max((double)m.hMax + 300.0, 0.0015 * radiusM), hLo = std::min((double)m.hMin, 0.0) - 100.0;
    const bool   byAlt = upA > hHi + 1000.0;
    const int    AN = byAlt ? 32 : AD;
    c.f4("uAirAlt", byAlt ? 1.0f : 0.0f, (float)hLo, (float)hHi, (float)AN);
    const bool blendWas = glIsEnabled(GL_BLEND);
    glDisable(GL_BLEND);
    glBindFramebuffer(GL_FRAMEBUFFER, m.airFbo);
    const GLenum two[2] = { GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1 };
    glViewport(0, 0, AW, AH);
    c.i("uPass", 7);
    if (LayerVsOk()) {
      // every distance in one draw: 64 changes of target cost more than the air they filled
      glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, m.airIns, 0);
      glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, m.airTr, 0);
      glDrawBuffers(2, two);
      c.i("uLayered", 1); c.f("uAirW", -1.0f);
      glDrawArraysInstanced(GL_TRIANGLES, 0, 3, AN);
      c.i("uLayered", 0);
    } else
    for (int k = 0; k < AN; ++k) {
      glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, m.airIns, 0, k);
      glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, m.airTr, 0, k);
      if (k == 0) glDrawBuffers(2, two);
      c.f("uAirW", (float)k / (float)(AN - 1));
      glDrawArrays(GL_TRIANGLES, 0, 3);
    }
    if (blendWas) glEnable(GL_BLEND);
    glBindFramebuffer(GL_FRAMEBUFFER, f.targetFbo);
    glViewport(0, 0, f.targetW, f.targetH);
    glActiveTexture(GL_TEXTURE22); glBindTexture(GL_TEXTURE_3D, m.airIns);
    glActiveTexture(GL_TEXTURE23); glBindTexture(GL_TEXTURE_3D, m.airTr);
  }
  mark(9);
  c.i("uPass", skyHalf ? 2 : 0);
  glDrawArrays(GL_TRIANGLES, 0, 3);

  glActiveTexture(GL_TEXTURE0);
  glUseProgram((GLuint)prevProg);
  glBindVertexArray((GLuint)prevVao);
  glViewport(vp[0], vp[1], vp[2], vp[3]);
  glDepthFunc((GLenum)prevDepthFunc);
  glDepthMask(wasDepthMask);
  glBlendFuncSeparate((GLenum)bs, (GLenum)bd, (GLenum)bsa, (GLenum)bda);
  if (wasBlend) glEnable(GL_BLEND); else glDisable(GL_BLEND);
  if (wasDepth) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
  if (timeIt) {
    glFinish();
    static int n = 0; static double sum = 0.0;
    const double one = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    sum += one;
    mark(8);
    // LAND_TIME=<ms>: every single call longer than that, with its parts
    static const double slow = std::atof(std::getenv("LAND_TIME"));
    if (slow > 1.5 && one > slow) {
      std::cerr << "[land-slow] " << one << " ms" << (so ? " (sky only)" : "") << " up " << upHi << ":";
      for (int i = 0; i < 10; ++i) std::cerr << "  " << tName[i] << " " << tOne[i];
      std::cerr << "\n";
    }
    if (n == 7) { for (int i = 0; i < 10; ++i) { std::cerr << "[land]   " << tName[i] << ": " << tSec[i] / 8.0 << " ms\n"; tSec[i] = 0.0; } }
    if (++n == 8) { std::cerr << "[land] ground, plants and sky: " << sum / n << " ms a frame\n"; n = 0; sum = 0.0; }
  }
  if (wasCull) glEnable(GL_CULL_FACE);
  if (wasScissor) glEnable(GL_SCISSOR_TEST);
}
