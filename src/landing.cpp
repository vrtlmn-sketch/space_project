#include "landing.h"
#include "renderedObject.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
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
namespace {

constexpr int   kTexN      = 1024;
constexpr float kSpacing0  = 0.25f;
constexpr int   kMaxLevels = 6;
constexpr int   kGridN     = 256;       // cells across one ring of the ground mesh
constexpr float kRing0     = 0.125f;    // metres per cell in the innermost ring
constexpr int   kHoleHalf  = 62;        // cells left out of a ring's middle (the finer ring covers 64)
constexpr int   kRockLods  = 3;
constexpr int   kRockVars  = 6;
constexpr int   kDroplets  = 200000;
constexpr int   kShadowRes = 4096;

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

GLuint MakeTex2D(GLenum internal, int n, GLenum filter) {
  GLuint t = 0;
  glGenTextures(1, &t);
  glBindTexture(GL_TEXTURE_2D, t);
  glTexStorage2D(GL_TEXTURE_2D, 1, internal, n, n);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, (GLint)filter);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, (GLint)filter);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  return t;
}
GLuint MakeArray(GLenum internal, int n, int layers) {
  GLuint t = 0;
  int mips = 1; for (int s = n; s > 1; s /= 2) ++mips;
  glGenTextures(1, &t);
  glBindTexture(GL_TEXTURE_2D_ARRAY, t);
  glTexStorage3D(GL_TEXTURE_2D_ARRAY, mips, internal, n, n, layers);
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
  GLuint progGen{0}, progErode{0}, progTerrain{0}, progRock{0}, progComp{0}, progGrass{0};
  GLuint fbo{0}, vaoTri{0};
  GLuint texH[2]{0, 0}, texA[2]{0, 0}, parentH{0}, parentA{0}, texDelta{0}, texFlow{0};
  GLuint arrH{0}, arrA{0}, arrN{0}, arrS{0};
  GLuint drops{0};
  int    levels{0};
  std::vector<float>         cpuH;     // levels * N * N
  std::vector<unsigned char> cpuA;     // levels * N * N * 4

  GLuint gridVao{0}, gridVbo{0}, iboFull{0}, iboRing{0};
  GLsizei nFull{0}, nRing{0};

  struct RockMesh { GLuint vao{0}, vbo{0}, ibo{0}; GLsizei count{0}; };
  RockMesh rock[kRockLods][kRockVars];
  GLuint   instVbo{0};
  std::vector<RockInst> inst;
  int      first[kRockLods][kRockVars]{};
  int      count[kRockLods][kRockVars]{};
  double   rockX{1e30}, rockZ{1e30};

  GLuint shadowFbo{0}, shadowTex[3]{0, 0, 0};   // toward the sun: near, far. Straight down: what the rocks hide of the sky
  vec3   bakedSun{0, 0, 0};
  bool   sunBaked{false};

  GLuint landFbo{0}, landCol{0}, landDist{0}, landDepth{0};
  int    landW{0}, landH{0};

  bool programs();
  void meshes();
  void target(int w, int h);
  float levelSpacing(int l) const { return kSpacing0 * (float)(1 << (2 * l)); }
  float sampleH(int l, double x, double z) const;
  void  sampleA(int l, double x, double z, float out[4]) const;
  int   levelAt(double x, double z) const;
  void  scatterRocks(const LandInputs& in, double cx, double cz, const LandingSite& site);
  void  bakeShadow(const LandInputs& in, const vec3& sun, float sunSize);
};

bool LandingSite::Impl::programs() {
  if (progGen && progErode && progTerrain && progRock && progComp) return true;
  const std::string d = "src/shaders/";
  progGen = LinkProgram({ CompileStage(GL_VERTEX_SHADER, kTriVS, "tri"),
                          CompileStage(GL_FRAGMENT_SHADER, ReadWithIncludes(d + "landGenFrag.glsl"), "landGenFrag") }, "gen");
  progErode = LinkProgram({ CompileStage(GL_COMPUTE_SHADER, ReadWithIncludes(d + "landErode.glsl"), "landErode") }, "erode");
  progTerrain = LinkProgram({ CompileStage(GL_VERTEX_SHADER, ReadWithIncludes(d + "landTerrainVert.glsl"), "landTerrainVert"),
                              CompileStage(GL_FRAGMENT_SHADER, ReadWithIncludes(d + "landTerrainFrag.glsl"), "landTerrainFrag") }, "terrain");
  progRock = LinkProgram({ CompileStage(GL_VERTEX_SHADER, ReadWithIncludes(d + "landRockVert.glsl"), "landRockVert"),
                           CompileStage(GL_FRAGMENT_SHADER, ReadWithIncludes(d + "landRockFrag.glsl"), "landRockFrag") }, "rock");
  progComp = LinkProgram({ CompileStage(GL_VERTEX_SHADER, kTriVS, "tri"),
                           CompileStage(GL_FRAGMENT_SHADER, ReadWithIncludes(d + "landCompositeFrag.glsl"), "landCompositeFrag") }, "composite");
  // Grass is an extra: a site without it is still a site.
  progGrass = LinkProgram({ CompileStage(GL_VERTEX_SHADER, ReadWithIncludes(d + "landGrassVert.glsl"), "landGrassVert"),
                            CompileStage(GL_FRAGMENT_SHADER, ReadWithIncludes(d + "landGrassFrag.glsl"), "landGrassFrag") }, "grass");
  return progGen && progErode && progTerrain && progRock && progComp;
}

void LandingSite::Impl::meshes() {
  if (gridVao) return;
  glGenVertexArrays(1, &vaoTri);
  glGenFramebuffers(1, &fbo);
  // One grid, shared by every ring; a ring is this grid scaled.
  const int V = kGridN + 1, half = kGridN / 2;
  std::vector<float> verts; verts.reserve((size_t)V * V * 2);
  for (int j = 0; j < V; ++j) for (int i = 0; i < V; ++i) { verts.push_back((float)(i - half)); verts.push_back((float)(j - half)); }
  std::vector<unsigned> full, ring;
  for (int j = 0; j < kGridN; ++j) for (int i = 0; i < kGridN; ++i) {
    const unsigned a = (unsigned)(j * V + i), b = a + 1, c = a + (unsigned)V, e = c + 1;
    const unsigned q[6] = { a, c, b, b, c, e };
    full.insert(full.end(), q, q + 6);
    const int ci = i - half, cj = j - half;
    const bool hole = ci >= -kHoleHalf && ci < kHoleHalf && cj >= -kHoleHalf && cj < kHoleHalf;
    if (!hole) ring.insert(ring.end(), q, q + 6);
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
  for (int l = 0; l < kRockLods; ++l)
    for (int v = 0; v < kRockVars; ++v) {
      const MeshData m = MakeRock(l + 1, (unsigned)(v * 7 + l * 131 + 5));
      RockMesh& r = rock[l][v];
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

void LandingSite::Impl::target(int w, int h) {
  if (landFbo && w == landW && h == landH) return;
  if (landCol)   glDeleteTextures(1, &landCol);
  if (landDist)  glDeleteTextures(1, &landDist);
  if (landDepth) glDeleteTextures(1, &landDepth);
  if (!landFbo)  glGenFramebuffers(1, &landFbo);
  auto mk = [&](GLenum internal, GLenum filter) {
    GLuint t = 0;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexStorage2D(GL_TEXTURE_2D, 1, internal, w, h);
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
  landW = w; landH = h;
}

int LandingSite::Impl::levelAt(double x, double z) const {
  const double d = std::max(std::fabs(x), std::fabs(z));
  int l = 0;
  double ext = 0.5 * kTexN * kSpacing0;
  while (l < levels - 1 && d > ext * 0.90) { ++l; ext *= 4.0; }
  return l;
}
float LandingSite::Impl::sampleH(int l, double x, double z) const {
  if (cpuH.empty()) return 0.0f;
  const double s = (double)levelSpacing(l);
  double px = x / s + kTexN * 0.5 - 0.5, pz = z / s + kTexN * 0.5 - 0.5;
  px = std::clamp(px, 0.0, (double)kTexN - 1.001); pz = std::clamp(pz, 0.0, (double)kTexN - 1.001);
  const int ix = (int)px, iz = (int)pz;
  const float fx = (float)(px - ix), fz = (float)(pz - iz);
  const float* b = &cpuH[(size_t)l * kTexN * kTexN];
  const float a = b[(size_t)iz * kTexN + ix], c = b[(size_t)iz * kTexN + ix + 1];
  const float d = b[(size_t)(iz + 1) * kTexN + ix], e = b[(size_t)(iz + 1) * kTexN + ix + 1];
  return (a + (c - a) * fx) + ((d + (e - d) * fx) - (a + (c - a) * fx)) * fz;
}
void LandingSite::Impl::sampleA(int l, double x, double z, float out[4]) const {
  const double s = (double)levelSpacing(l);
  const int ix = std::clamp((int)(x / s + kTexN * 0.5), 0, kTexN - 1);
  const int iz = std::clamp((int)(z / s + kTexN * 0.5), 0, kTexN - 1);
  const unsigned char* p = &cpuA[((size_t)l * kTexN * kTexN + (size_t)iz * kTexN + ix) * 4];
  for (int k = 0; k < 4; ++k) out[k] = (float)p[k] / 255.0f;
}

float LandingSite::Height(double x, double z) const {
  if (!impl || !ready) return 0.0f;
  // Cross-fade between levels the way the shaders do, so the walker's feet
  // meet the ground that is drawn.
  const double d = std::max(std::fabs(x), std::fabs(z));
  int l = 0;
  double ext = 0.5 * kTexN * kSpacing0;
  while (l < impl->levels - 1 && d > ext * 0.94) { ++l; ext *= 4.0; }
  float h = impl->sampleH(l, x, z);
  if (l < impl->levels - 1) {
    const double t = std::clamp((d / ext - 0.80) / 0.14, 0.0, 1.0);
    const float fade = (float)(t * t * (3.0 - 2.0 * t));
    if (fade > 0.0f) h += (impl->sampleH(l + 1, x, z) - h) * fade;
  }
  return h;
}

double LandingSite::WalkLimit() const {
  if (!impl) return 100.0;
  return 0.5 * kTexN * (double)impl->levelSpacing(impl->levels - 1) * 0.5;
}

void LandingSite::Destroy() {
  if (!impl) return;
  Impl& m = *impl;
  auto delTex = [](GLuint& t) { if (t) { glDeleteTextures(1, &t); t = 0; } };
  for (int i = 0; i < 2; ++i) { delTex(m.texH[i]); delTex(m.texA[i]); }
  delTex(m.parentH); delTex(m.parentA); delTex(m.texDelta); delTex(m.texFlow);
  delTex(m.arrH); delTex(m.arrA); delTex(m.arrN); delTex(m.arrS);
  m.cpuH.clear(); m.cpuH.shrink_to_fit(); m.cpuA.clear(); m.cpuA.shrink_to_fit();
  m.inst.clear();
  m.sunBaked = false; m.rockX = 1e30;
  ready = false;
}

// ─── Generation ──────────────────────────────────────────────────────────────
bool LandingSite::Build(const LandInputs& inp) {
  if (!impl) impl = new Impl;
  Impl& m = *impl;
  if (!m.programs()) return false;
  m.meshes();
  Destroy();
  in = inp;

  const double R = in.radiusM;
  int L = 2;
  while (L < kMaxLevels && 0.5 * kTexN * kSpacing0 * std::pow(4.0, L) <= 0.45 * R) ++L;
  m.levels = L;

  GLint prevFbo = 0, prevProg = 0, prevVao = 0, vp[4];
  glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
  glGetIntegerv(GL_CURRENT_PROGRAM, &prevProg);
  glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVao);
  glGetIntegerv(GL_VIEWPORT, vp);
  const GLboolean wasBlend = glIsEnabled(GL_BLEND), wasDepth = glIsEnabled(GL_DEPTH_TEST),
                  wasCull = glIsEnabled(GL_CULL_FACE), wasScissor = glIsEnabled(GL_SCISSOR_TEST);
  glDisable(GL_BLEND); glDisable(GL_DEPTH_TEST); glDisable(GL_CULL_FACE); glDisable(GL_SCISSOR_TEST);

  for (int i = 0; i < 2; ++i) {
    m.texH[i] = MakeTex2D(GL_R32F, kTexN, GL_LINEAR);
    m.texA[i] = MakeTex2D(GL_RGBA16F, kTexN, GL_LINEAR);
  }
  m.parentH  = MakeTex2D(GL_R32F, kTexN, GL_LINEAR);
  m.parentA  = MakeTex2D(GL_RGBA16F, kTexN, GL_LINEAR);
  m.texDelta = MakeTex2D(GL_R32I, kTexN, GL_NEAREST);
  m.texFlow  = MakeTex2D(GL_R32I, kTexN, GL_NEAREST);
  m.arrH = MakeArray(GL_R32F, kTexN, L);
  m.arrA = MakeArray(GL_RGBA8, kTexN, L);
  m.arrN = MakeArray(GL_RGBA16F, kTexN, L);
  m.arrS = MakeArray(GL_R16F, kTexN, L);
  if (!m.drops) {
    glGenBuffers(1, &m.drops);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, m.drops);
    glBufferData(GL_SHADER_STORAGE_BUFFER, (GLsizeiptr)kDroplets * 32, nullptr, GL_DYNAMIC_COPY);
  }

  const SurfaceRecipe& r = in.recipe;
  const float reliefM = (float)(R * 0.004 * std::clamp((double)r.relief, 0.3, 2.0));
  // The globe's finest features are about an eightieth of the radius across;
  // everything smaller is the site's to add.
  const float lambda0 = (float)std::min(R / 80.0, 0.5 * kTexN * (double)m.levelSpacing(L - 1));

  const U g{m.progGen};
  glUseProgram(m.progGen);
  g.f("uSeed", (float)(r.seed % 100003U) + 1.0f);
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
  g.f("uOcean", in.ocean ? 1.0f : 0.0f);
  g.f("uN", (float)kTexN);
  g.i("uParentH", 0); g.i("uParentA", 1); g.i("uSrcH", 2); g.i("uSrcA", 3);
  g.i("uDelta", 4); g.i("uFlowI", 5); g.i("uArrH", 6); g.i("uArrS", 7);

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

  const float erosion = std::clamp(r.erosion, 0.0f, 1.0f);
  for (int l = L - 1; l >= 0; --l) {
    const float sp = m.levelSpacing(l);
    glUseProgram(m.progGen);
    g.i("uTop", l == L - 1 ? 1 : 0);
    g.i("uFinest", l == 0 ? 1 : 0);
    g.f("uSpacing", sp);
    int cur = 1;
    pass(0, cur); cur = 0;                 // the raw level is now in [0]

    if (erosion > 0.01f && !in.ocean) {
      glUseProgram(m.progErode);
      e.f("uSpacing", sp);
      // Finer levels are carved more lightly: a rill is not a canyon.
      const float cap = 0.30f * erosion * (l == 0 ? 0.45f : (l == 1 ? 0.75f : 1.0f));
      e.f4("uP", 0.08f, cap, 0.30f, 0.30f);
      e.f4("uQ", 0.022f, 1.5f, 0.002f, 1.5f);
      glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, m.drops);
      const GLuint groups = (GLuint)((kDroplets + 255) / 256);
      const int rounds = 2, steps = 64;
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
        }
      }
    }
    if (!in.ocean) {
      glUseProgram(m.progGen);
      // Slopes past the angle of repose slump.
      g.f("uTalus", 0.80f); g.f("uRate", 0.12f);
      for (int k = 0; k < 10; ++k) { pass(1, cur); cur = 1 - cur; }
      // A little creep: it takes the droplets' own tracks out of the ground.
      g.f("uTalus", 0.10f); g.f("uRate", 0.05f);
      for (int k = 0; k < 3; ++k) { pass(1, cur); cur = 1 - cur; }
    }

    // Finish: final heights to the other texture, materials and normals
    // straight into their array layers.
    glBindFramebuffer(GL_FRAMEBUFFER, m.fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m.texH[1 - cur], 0);
    glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, m.arrA, 0, l);
    glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT2, m.arrN, 0, l);
    glDrawBuffers(3, three);
    glUseProgram(m.progGen);
    g.i("uMode", 3);
    bind2D(2, m.texH[cur]); bind2D(3, m.texA[cur]);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, 0, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT2, GL_TEXTURE_2D, 0, 0);
    glCopyImageSubData(m.texH[1 - cur], GL_TEXTURE_2D, 0, 0, 0, 0, m.arrH, GL_TEXTURE_2D_ARRAY, 0, 0, 0, l, kTexN, kTexN, 1);
    glCopyImageSubData(m.texH[1 - cur], GL_TEXTURE_2D, 0, 0, 0, 0, m.parentH, GL_TEXTURE_2D, 0, 0, 0, 0, kTexN, kTexN, 1);
    glCopyImageSubData(m.texA[cur],     GL_TEXTURE_2D, 0, 0, 0, 0, m.parentA, GL_TEXTURE_2D, 0, 0, 0, 0, kTexN, kTexN, 1);
  }
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
  glDrawBuffers(1, two);

  for (GLuint t : { m.arrH, m.arrA, m.arrN }) { glBindTexture(GL_TEXTURE_2D_ARRAY, t); glGenerateMipmap(GL_TEXTURE_2D_ARRAY); }
  m.cpuH.resize((size_t)L * kTexN * kTexN);
  m.cpuA.resize((size_t)L * kTexN * kTexN * 4);
  glPixelStorei(GL_PACK_ALIGNMENT, 1);
  glBindTexture(GL_TEXTURE_2D_ARRAY, m.arrH);
  glGetTexImage(GL_TEXTURE_2D_ARRAY, 0, GL_RED, GL_FLOAT, m.cpuH.data());
  glBindTexture(GL_TEXTURE_2D_ARRAY, m.arrA);
  glGetTexImage(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA, GL_UNSIGNED_BYTE, m.cpuA.data());
  glPixelStorei(GL_PACK_ALIGNMENT, 4);

  glActiveTexture(GL_TEXTURE0);
  glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prevFbo);
  glViewport(vp[0], vp[1], vp[2], vp[3]);
  glUseProgram((GLuint)prevProg);
  glBindVertexArray((GLuint)prevVao);
  if (wasBlend) glEnable(GL_BLEND);
  if (wasDepth) glEnable(GL_DEPTH_TEST);
  if (wasCull) glEnable(GL_CULL_FACE);
  if (wasScissor) glEnable(GL_SCISSOR_TEST);
  ready = true;
  return true;
}

void LandingSite::Impl::bakeShadow(const LandInputs& in, const vec3& sun, float sunSize) {
  (void)in;
  const U g{progGen};
  glUseProgram(progGen);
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
  for (int l = levels - 1; l >= 0; --l) {
    g.i("uTop", l == levels - 1 ? 1 : 0);
    g.i("uLayer", l);
    g.f("uSpacing", levelSpacing(l));
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glCopyImageSubData(tmp, GL_TEXTURE_2D, 0, 0, 0, 0, arrS, GL_TEXTURE_2D_ARRAY, 0, 0, 0, l, kTexN, kTexN, 1);
  }
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
  glBindTexture(GL_TEXTURE_2D_ARRAY, arrS);
  glGenerateMipmap(GL_TEXTURE_2D_ARRAY);
  glActiveTexture(GL_TEXTURE0);
  bakedSun = sun; sunBaked = true;
}

// Rocks are not stored: each cell of three grids (stones, rocks, boulders)
// either holds one or not, decided by a hash and by what the terrain maps say
// about that spot. Blocks gather below steep ground and round young craters,
// thin out on deep sediment, and cluster.
void LandingSite::Impl::scatterRocks(const LandInputs& in, double cx, double cz, const LandingSite& site) {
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
    const long i0 = (long)std::floor((cx - k.reach) / k.cell), i1 = (long)std::floor((cx + k.reach) / k.cell);
    const long j0 = (long)std::floor((cz - k.reach) / k.cell), j1 = (long)std::floor((cz + k.reach) / k.cell);
    for (long j = j0; j <= j1; ++j)
      for (long i = i0; i <= i1; ++i) {
        const float fi = (float)i, fj = (float)j;
        const float u0 = Hash2(fi, fj, salt);
        const double x = ((double)i + 0.15 + 0.7 * Hash2(fi, fj, salt + 1.0f)) * k.cell;
        const double z = ((double)j + 0.15 + 0.7 * Hash2(fi, fj, salt + 2.0f)) * k.cell;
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
        float cl = 0.6f * VNoise(fx / 70.0f, fz / 70.0f, salt0) + 0.4f * VNoise(fx / 14.0f, fz / 14.0f, salt0 + 5.0f);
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
  glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(std::max<size_t>(inst.size(), 1) * sizeof(RockInst)),
               inst.empty() ? nullptr : inst.data(), GL_DYNAMIC_DRAW);
  rockX = cx; rockZ = cz;
}

// ─── Drawing ─────────────────────────────────────────────────────────────────
void LandingSite::Render(const LandFrame& f) {
  if (!impl || !ready) return;
  Impl& m = *impl;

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

  const double cx = f.camSite[0], cy = f.camSite[1], cz = f.camSite[2];
  if (std::fabs(cx - m.rockX) > 1.5 || std::fabs(cz - m.rockZ) > 1.5) m.scatterRocks(in, cx, cz, *this);

  // ── the sun, through the air ──
  const Air air{ in.radiusM, std::max((double)f.thickM, 1.0), (double)f.falloff };
  const double coef[3] = { f.scatter.x * 1.35, f.scatter.y * 1.35, f.scatter.z * 1.35 };
  // Extinction is scattering plus ozone (the same numbers as the composite shader).
  const double ozBlue = std::clamp((double)(f.scatter.z - f.scatter.x) / std::max((double)f.scatter.z, 1e-3), 0.0, 1.0);
  const double ext[3] = { coef[0] + 0.085 * ozBlue, coef[1] + 0.170 * ozBlue, coef[2] + 0.016 * ozBlue };
  const double alt = std::max((double)f.camAltM, 0.0);
  vec3 sunRad = f.sunCol;
  vec3 skyAmb{0, 0, 0}, skyHor{0, 0, 0}, skyZen{0, 0, 0};
  if (in.hasAir) {
    if (air.hitsPlanet(alt, f.sunDir.y)) sunRad = vec3{0, 0, 0};
    else {
      const double od = air.sunDepth(alt, f.sunDir.y);
      sunRad = vec3{ (float)(f.sunCol.x * std::exp(-od * ext[0])), (float)(f.sunCol.y * std::exp(-od * ext[1])),
                     (float)(f.sunCol.z * std::exp(-od * ext[2])) };
    }
    // Sky brightness in a direction: the same single scattering the composite marches.
    auto sky = [&](double dx, double dy, double dz) {
      const double l = std::sqrt(dx * dx + dy * dy + dz * dz);
      dx /= l; dy /= l; dz /= l;
      const double t1 = air.exitDist(alt, dy);
      const double sd = dx * f.sunDir.x + dy * f.sunDir.y + dz * f.sunDir.z;
      const double phase = 0.75 * (1.0 + sd * sd) + 1.5 * std::pow(std::max(sd, 0.0), 8.0);
      double od = 0.0, tp = 0.0, acc[3] = {0, 0, 0};
      const int NV = 14;
      for (int i = 0; i < NV; ++i) {
        const double f1 = (i + 1.0) / NV, tn = t1 * f1 * f1, tm = 0.5 * (tp + tn);
        const double al = air.altAt(alt, dy, tm), dn = air.dens(al), seg = (tn - tp) / air.thick;
        od += dn * seg;
        const double ms = (f.sunDir.y * (air.R + alt) + tm * sd) / (air.R + al);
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
    skyAmb = vec3{ (float)(a3[0] / wsum), (float)(a3[1] / wsum), (float)(a3[2] / wsum) };
    skyZen = sky(0.0, 1.0, 0.0);
    skyHor = sky(-f.sunDir.x, 0.06, -f.sunDir.z + 1e-4);
  }
  const float sunUp = std::clamp(f.sunDir.y * 6.0f + 0.1f, 0.0f, 1.0f);
  const vec3 bounce{ sunRad.x * std::max(f.sunDir.y, 0.0f) * 0.30f * sunUp, sunRad.y * std::max(f.sunDir.y, 0.0f) * 0.30f * sunUp,
                     sunRad.z * std::max(f.sunDir.y, 0.0f) * 0.30f * sunUp };

  // ── the ground's own shadow, rebuilt when the sun has moved ──
  {
    const float dot = f.sunDir.x * m.bakedSun.x + f.sunDir.y * m.bakedSun.y + f.sunDir.z * m.bakedSun.z;
    if (!m.sunBaked || dot < 0.999998f) m.bakeShadow(in, f.sunDir, f.sunSize);
  }

  // ── rock shadows: two square maps looking down the sun's direction ──
  float shadowMat[3][16];
  const bool sunVisible = f.sunDir.y > 0.01f;
  {
    const float radii[3] = { 40.0f, 520.0f, 40.0f };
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
      const float Lx = c == 2 ? 0.0f : f.sunDir.x, Ly = c == 2 ? 1.0f : f.sunDir.y, Lz = c == 2 ? 0.0f : f.sunDir.z;
      float X[3] = { Lz, 0.0f, -Lx };                                // up x L
      float xl = std::sqrt(X[0] * X[0] + X[2] * X[2]);
      if (xl < 1e-4f) { X[0] = 1; X[2] = 0; xl = 1; }
      X[0] /= xl; X[2] /= xl;
      const float Y[3] = { Ly * X[2] - Lz * X[1], Lz * X[0] - Lx * X[2], Lx * X[1] - Ly * X[0] };   // L x X
      const float Rr = radii[c], D = 2.0f * Rr, texel = 2.0f * Rr / (float)kShadowRes;
      const double px = cx * X[0] + cy * X[1] + cz * X[2], py = cx * Y[0] + cy * Y[1] + cz * Y[2];
      const float ox = -(float)std::fmod(px, (double)texel) / Rr, oy = -(float)std::fmod(py, (double)texel) / Rr;
      float* M = shadowMat[c];
      M[0] = X[0] / Rr; M[4] = X[1] / Rr; M[8]  = X[2] / Rr; M[12] = ox;
      M[1] = Y[0] / Rr; M[5] = Y[1] / Rr; M[9]  = Y[2] / Rr; M[13] = oy;
      M[2] = -Lx / (2 * D); M[6] = -Ly / (2 * D); M[10] = -Lz / (2 * D); M[14] = 0.5f;
      M[3] = 0; M[7] = 0; M[11] = 0; M[15] = 1;
      glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, m.shadowTex[c], 0);
      glClearDepth(1.0);
      glClear(GL_DEPTH_BUFFER_BIT);
      if (!sunVisible && c < 2) continue;
      rk.m4("uShadowMat", M);
      // stones are too small to matter in the wide map
      for (int l = (c == 1 ? 1 : 0); l < kRockLods; ++l)
        for (int v = 0; v < kRockVars; ++v) {
          if (m.count[l][v] <= 0) continue;
          glBindVertexArray(m.rock[l][v].vao);
          glDrawElementsInstancedBaseInstance(GL_TRIANGLES, m.rock[l][v].count, GL_UNSIGNED_INT, nullptr,
                                              m.count[l][v], (GLuint)m.first[l][v]);
        }
    }
    glDisable(GL_POLYGON_OFFSET_FILL);
    glClearDepth(0.0);
  }

  // ── the ground and the rocks, into their own buffer ──
  m.target(f.targetW, f.targetH);
  glBindFramebuffer(GL_FRAMEBUFFER, m.landFbo);
  const GLenum two[2] = { GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1 };
  glDrawBuffers(2, two);
  glViewport(0, 0, f.targetW, f.targetH);
  const float c0[4] = { 0, 0, 0, 0 }, c1[4] = { 1e9f, 0, 0, 0 };
  glClearBufferfv(GL_COLOR, 0, c0);
  glClearBufferfv(GL_COLOR, 1, c1);
  glDepthFunc(GL_GREATER);
  glClear(GL_DEPTH_BUFFER_BIT);

  float proj[16];
  {
    // Reversed-Z, the same mapping as RenderedObject::perspective.
    const float fl = 1.0f / std::tan(f.fovYRad * 0.5f), zn = 0.04f, zf = 6.0e5f;
    for (float& v : proj) v = 0.0f;
    proj[0] = fl / ((float)f.targetW / (float)std::max(f.targetH, 1));
    proj[5] = fl; proj[10] = zn / (zf - zn); proj[11] = -1.0f; proj[14] = (zf * zn) / (zf - zn);
  }

  auto bindCommon = [&](const U& u) {
    u.i("uLH", 0); u.i("uLA", 1); u.i("uLN", 2); u.i("uLS", 3);
    u.i("uLevels", m.levels); u.f("uSpacing0", kSpacing0); u.f("uTexN", (float)kTexN);
    u.f("uRadiusM", (float)in.radiusM);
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
    u.f4("uTerrain", r.continents, r.continentScale, r.mountains, r.mountainScale);
    u.f4("uDetail",  r.roughness, r.relief, r.bands, r.bandCount);
    u.f4("uCrater",  r.craters, r.craterSize, r.craterDepth, r.storms);
    u.f4("uLiquid",  r.liquid ? 1.0f : 0.0f, r.seaLevel, r.liquidDepth, r.ice);
    u.f4("uGround",  r.erosion, r.sediment, r.rocks, in.hasAir ? 1.0f : 0.0f);
    u.f("uLunar", in.hasAir ? 0.25f : 0.60f);
  };
  glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D_ARRAY, m.arrH);
  glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D_ARRAY, m.arrA);
  glActiveTexture(GL_TEXTURE2); glBindTexture(GL_TEXTURE_2D_ARRAY, m.arrN);
  glActiveTexture(GL_TEXTURE3); glBindTexture(GL_TEXTURE_2D_ARRAY, m.arrS);
  glActiveTexture(GL_TEXTURE4); glBindTexture(GL_TEXTURE_2D, in.planetTex);
  glActiveTexture(GL_TEXTURE5); glBindTexture(GL_TEXTURE_2D, m.shadowTex[0]);
  glActiveTexture(GL_TEXTURE6); glBindTexture(GL_TEXTURE_2D, m.shadowTex[1]);
  glActiveTexture(GL_TEXTURE8); glBindTexture(GL_TEXTURE_2D, m.shadowTex[2]);

  // Grass: blades out to kGrassFar, and the same rule colours the ground past it.
  const bool  grassOn  = in.plants > 0.001f && m.progGrass != 0;
  const float kGrassFar = 48.0f;
  auto bindGrass = [&](const U& u) {
    u.f3("uP0", (float)in.p0.x, (float)in.p0.y, (float)in.p0.z);
    u.f3("uE",  (float)in.east.x, (float)in.east.y, (float)in.east.z);
    u.f3("uNn", (float)in.north.x, (float)in.north.y, (float)in.north.z);
    u.i("uPlanetTex", 4); u.i("uHasPlanetTex", in.planetTex ? 1 : 0);
    u.v3("uPlanetColor", in.planetColor);
    u.f4("uPlants", grassOn ? in.plants : 0.0f, in.pictured ? 1.0f : 0.0f, in.climate,
         0.07f + 0.21f * in.plants * in.climate);
    u.f("uGrassSeed", (float)(in.seed % 9973u));
    u.f3("uGrassCol", 0.100f, 0.170f, 0.048f);
    u.f3("uGrassDry", 0.330f, 0.290f, 0.125f);
    u.f("uGrassFar", kGrassFar);
  };

  const U t{m.progTerrain};
  glUseProgram(m.progTerrain);
  bindCommon(t);
  bindGrass(t);
  t.v3("uColIce", in.recipe.colIce); t.v3("uColLiquid", in.recipe.colLiquid);
  t.f("uIce", in.ice);
  t.v3("uSkyHorizon", skyHor); t.v3("uSkyZenith", skyZen);
  t.f("uDebug", (float)f.debug);
  glBindVertexArray(m.gridVao);
  const double topHalf = 0.5 * kTexN * (double)m.levelSpacing(m.levels - 1);
  double prevC[2] = {0, 0};
  for (int k = 0; k < 24; ++k) {
    const double step = (double)kRing0 * std::pow(2.0, k);
    const double c[2] = { std::floor(cx / (2.0 * step)) * 2.0 * step, std::floor(cz / (2.0 * step)) * 2.0 * step };
    t.f("uRingStep", (float)step);
    t.f2("uRingCentre", (float)c[0], (float)c[1]);
    t.f4("uInner", (float)prevC[0], (float)prevC[1], (float)(64.0 * step), k > 0 ? 1.0f : 0.0f);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, k == 0 ? m.iboFull : m.iboRing);
    glDrawElements(GL_TRIANGLES, k == 0 ? m.nFull : m.nRing, GL_UNSIGNED_INT, nullptr);
    prevC[0] = c[0]; prevC[1] = c[1];
    if (0.5 * kGridN * step > topHalf * 1.05) break;
  }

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
  for (int l = 0; l < kRockLods; ++l)
    for (int v = 0; v < kRockVars; ++v) {
      if (m.count[l][v] <= 0) continue;
      glBindVertexArray(m.rock[l][v].vao);
      glDrawElementsInstancedBaseInstance(GL_TRIANGLES, m.rock[l][v].count, GL_UNSIGNED_INT, nullptr,
                                          m.count[l][v], (GLuint)m.first[l][v]);
    }

  if (grassOn) {
    const U g{m.progGrass};
    glUseProgram(m.progGrass);
    bindCommon(g);
    bindGrass(g);
    g.f("uTime", f.timeS);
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
      glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 7, side * side);
      inner = outer;
    }
  }

  // ── over the sky ──
  glBindFramebuffer(GL_FRAMEBUFFER, f.targetFbo);
  glViewport(0, 0, f.targetW, f.targetH);
  glDisable(GL_DEPTH_TEST); glDepthMask(GL_FALSE);
  glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  const U c{m.progComp};
  glUseProgram(m.progComp);
  glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, m.landCol);
  glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, m.landDist);
  c.i("uColor", 0); c.i("uDistTex", 1);
  const float vinv[9] = { f.view[0], f.view[3], f.view[6], f.view[1], f.view[4], f.view[7], f.view[2], f.view[5], f.view[8] };
  c.m3("uViewInv", vinv);
  const float th = std::tan(f.fovYRad * 0.5f);
  c.f2("uTanHalf", th * (float)f.targetW / (float)std::max(f.targetH, 1), th);
  c.f("uHasAir", in.hasAir ? 1.0f : 0.0f);
  c.f("uRadiusM", (float)in.radiusM); c.f("uThickM", std::max(f.thickM, 1.0f));
  c.f("uFalloff", f.falloff); c.f("uIntensity", f.intensity);
  c.v3("uScatter", f.scatter);
  c.f("uCamAlt", f.camAltM);
  c.f2("uCamXZ", (float)cx, (float)cz);
  c.f("uTime", f.timeS);
  c.f("uDebug", (float)f.debug);
  c.v3("uSunDir", f.sunDir); c.v3("uSunCol", f.sunCol);
  c.v3("uSkyAmb", skyAmb);
  c.f4("uCloud", in.hasAir ? f.cloudCover : 0.0f, f.cloudWhite, f.cloudDrift, f.cloudSoft);
  c.v3("uCloudTint", f.cloudTint);
  {
    const float base = (float)std::max(1200.0, in.radiusM * 2.4e-4);
    c.f2("uCloudAlt", base, base * 3.4f);
  }
  glBindVertexArray(m.vaoTri);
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
  if (wasCull) glEnable(GL_CULL_FACE);
  if (wasScissor) glEnable(GL_SCISSOR_TEST);
}
