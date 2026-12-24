#include "renderer.h"
#include "collision.h"
#include "landing.h"
#include "physicsObject.h"
#include "units.h"
#include "imgui.h"
#include <GLFW/glfw3.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <cstdio>
#include <map>
#include <future>
#include <memory>
#include <string>
#ifndef _WIN32
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

// ─── Landing: standing on a planet ───────────────────────────────────────────
// Look at a body in exploration and press l. The camera is put on its surface
// and from then on is OWNED here: its place in space is recomputed every frame
// from the body's position and rotation (so it rides along if time is running),
// and the mouse and WASD walk it over the site's ground. The space renderer
// draws everything except the body you are standing on; the ground goes on top
// (LandingSite::Render). l again leaves, back to where you were.
namespace {
LandingSite gSite;
static LandInputs landPreIn;      // what the descent prepared (Renderer::landPreValid)
// The ground following a flying camera (Renderer::LandFollow).
struct LandFollowState {
  int    obj{-1};
  dvec3  prevSub{0, 1, 0};        // the point under the camera last frame, in the world's own frame
  double prevAt{-1.0};
  dvec3  vel{0, 0, 0};            // how fast that point moves over the ground, metres a second
  LandInputs nextIn;              // the site being built to take over
  bool   nextValid{false};
  double slow{1.0};               // flight is slowed by this where it would outrun the ground
  double floorM{-1.0};            // held this far above ground that is still waiting for its detail (-1 not decided, 0 none)
  double retryAt{0.0};
  dvec3  mtnP0{0, 0, 0};          // following ground: the site and the place its mountain map was last read for
  double mtnAt[2]{0, 0};
};
static LandFollowState gFollow;

// A texture read back at a size no wider than maxW, and kept: in flight a site
// is prepared every second or two, and each read is megabytes.
struct TexRead {
  GLuint tex{0}; uint64_t stamp{0}; int maxW{0};
  GLint w0{0}, h0{0}, lw{0}, lh{0};
  std::vector<unsigned char> px;
  float seaShare{-1.0f};
};
TexRead& ReadTex(GLuint tex, int maxW, uint64_t stamp) {
  PerfCpu perfJob("job: land: read picture");
  static TexRead slots[4];
  static int next = 0;
  glBindTexture(GL_TEXTURE_2D, tex);
  GLint w = 0, h = 0, level = 0;
  glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &w);
  glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &h);
  for (TexRead& t : slots) if (t.tex == tex && t.maxW == maxW && t.stamp == stamp && t.w0 == w && t.h0 == h) return t;
  TexRead& t = slots[next];
  next = (next + 1) % 4;
  t = TexRead{};
  t.tex = tex; t.maxW = maxW; t.stamp = stamp; t.w0 = w; t.h0 = h;
  while (w > maxW && h > 1) { w /= 2; h /= 2; ++level; }
  glGetTexLevelParameteriv(GL_TEXTURE_2D, level, GL_TEXTURE_WIDTH, &t.lw);
  glGetTexLevelParameteriv(GL_TEXTURE_2D, level, GL_TEXTURE_HEIGHT, &t.lh);
  if (t.lw <= 0 || t.lh <= 0) { t.lw = t.lh = 0; return t; }
  t.px.resize((size_t)t.lw * (size_t)t.lh * 4);
  glPixelStorei(GL_PACK_ALIGNMENT, 1);
  glGetTexImage(GL_TEXTURE_2D, level, GL_RGBA, GL_UNSIGNED_BYTE, t.px.data());
  glPixelStorei(GL_PACK_ALIGNMENT, 4);
  return t;
}
// The colour of a texture at (u, v), read from a small mip.
bool TexelAt(GLuint tex, double u, double v, vec3& out, uint64_t stamp = 0) {
  if (!tex) return false;
  const TexRead& t = ReadTex(tex, 1024, stamp);
  if (t.px.empty()) return false;
  const int lw = t.lw, lh = t.lh;
  const int x = std::clamp((int)(u * lw), 0, lw - 1), y = std::clamp((int)(v * lh), 0, lh - 1);
  const unsigned char* p = &t.px[((size_t)y * (size_t)lw + (size_t)x) * 4];
  out = vec3{ (float)p[0] / 255.0f, (float)p[1] / 255.0f, (float)p[2] / 255.0f };
  return true;
}
// How much of a planet's picture is sea, by the rule the ground itself goes by.
float SeaShare(GLuint tex, uint64_t stamp) {
  if (!tex) return 0.0f;
  TexRead& t = ReadTex(tex, 1024, stamp);
  if (t.seaShare >= 0.0f || t.px.empty()) return std::max(t.seaShare, 0.0f);
  size_t n = 0, sea = 0;
  for (size_t i = 0; i + 3 < t.px.size(); i += 16) {
    const float r = t.px[i] / 255.0f, g = t.px[i + 1] / 255.0f, b = t.px[i + 2] / 255.0f;
    ++n;
    if ((b - std::max(r, g)) / std::max(b, 0.02f) > 0.25f && r * 0.299f + g * 0.587f + b * 0.114f < 0.5f) ++sea;
  }
  t.seaShare = n ? (float)sea / (float)n : 0.0f;
  return t.seaShare;
}
// A planet's measured heights: <picture>_height.r16 beside its picture (made
// by tools/planet_heights.py). 16 bytes of header, then uint16 metres + 32768,
// laid out as the picture is. The file is mapped, not read: a whole Earth at
// a minute of arc is 466 MB and only the part round the camera is touched.
struct HeightFile {
  int w{0}, h{0};
  bool sea{false};              // heights under 0 are under water
  const uint16_t* px{nullptr};
  std::vector<uint16_t> own;
  // u is the planet's own texture column. A planet's picture is loaded
  // mirrored east to west (loadTexture's mirrorU), the file is not: 1 - u.
  float At(double u, double v) const {
    const double x = (1.0 - u) * w - 0.5, y = std::clamp(v * h - 0.5, 0.0, (double)h - 1.0);
    const double fx = std::floor(x), fy = std::floor(y);
    const int x0 = (int)(((long long)fx % w + w) % w), x1 = (x0 + 1) % w;
    const int y0 = (int)fy, y1 = std::min(y0 + 1, h - 1);
    const double ax = x - fx, ay = y - fy;
    const double a = px[(size_t)y0 * w + x0], b = px[(size_t)y0 * w + x1], c = px[(size_t)y1 * w + x0], d = px[(size_t)y1 * w + x1];
    return (float)((a + (b - a) * ax) * (1.0 - ay) + (c + (d - c) * ax) * ay - 32768.0);
  }
};
const HeightFile* HeightsBeside(const std::string& picture) {
  PerfCpu perfJob("job: land: open heights");
  static std::map<std::string, HeightFile> files;
  if (picture.empty()) return nullptr;
  auto it = files.find(picture);
  if (it != files.end()) return it->second.px ? &it->second : nullptr;
  HeightFile& f = files[picture];
  const size_t dot = picture.find_last_of('.');
  const std::string path = (dot == std::string::npos ? picture : picture.substr(0, dot)) + "_height.r16";
  FILE* fp = std::fopen(path.c_str(), "rb");
  if (!fp) return nullptr;
  unsigned char hd[16];
  uint32_t w = 0, h = 0;
  const bool ok = std::fread(hd, 1, 16, fp) == 16 && hd[0] == 'P' && hd[1] == 'H' && hd[2] == '1' && hd[3] == '6';
  if (ok) { w = hd[4] | (hd[5] << 8) | (hd[6] << 16) | ((uint32_t)hd[7] << 24); h = hd[8] | (hd[9] << 8) | (hd[10] << 16) | ((uint32_t)hd[11] << 24); }
  if (!ok || w < 16 || h < 8 || w > 200000 || h > 100000) { std::fclose(fp); return nullptr; }
  const size_t n = (size_t)w * h;
#ifndef _WIN32
  std::fclose(fp);
  const int fd = open(path.c_str(), O_RDONLY);
  struct stat st;
  if (fd < 0) return nullptr;
  if (fstat(fd, &st) != 0 || (size_t)st.st_size < 16 + n * 2) { close(fd); return nullptr; }
  void* p = mmap(nullptr, 16 + n * 2, PROT_READ, MAP_PRIVATE, fd, 0);
  close(fd);
  if (p == MAP_FAILED) return nullptr;
  f.px = (const uint16_t*)((const unsigned char*)p + 16);
#else
  f.own.resize(n);
  const bool got = std::fread(f.own.data(), 2, n, fp) == n;
  std::fclose(fp);
  if (!got) { f.own.clear(); return nullptr; }
  f.px = f.own.data();
#endif
  f.w = (int)w; f.h = (int)h; f.sea = (hd[12] & 1) != 0;
  std::cout << "[land] measured heights: " << path << " (" << w << " x " << h << ")\n";
  return &f;
}

// A pictured planet, read once. The picture is all there is to say what the
// planet is like at a place, and three things in it mislead the ground when it
// is taken as it comes: deep water that is nearly black and not blue, a
// crater's painted shadow (it is light, not dark soil), and relief, which the
// picture only shows as light and dark.
//  rgb  the colour, with what is darker than its surroundings by a few texels
//       (a shadow) raised to them; large dark country is left as it is
//  a    a world with air: sea, 0..1.  An airless one: relief, 0.5 = level,
//       under it where the picture is darker than round about (a hollow in
//       shadow), over it where it is brighter (a lit rim). It is what the
//       globe's own relief map is made from, so the two agree.
struct PlanetRead {
  GLuint src{0}, tex{0}; uint64_t stamp{0}; GLint w0{0}, h0{0}; bool air{false}; const HeightFile* hf{nullptr};
  int w{0}, h{0};
  std::vector<unsigned char> px;
  float seaShare{0.0f};
  std::shared_ptr<std::future<void>> job;      // the reading is worked out off the main thread
  bool ready{false};
};
// A landing can be prepared without waiting: work that is not done yet is
// begun on another thread, and the caller is told to ask again.
static bool gPrepNoWait = false, gPrepPending = false;
static bool JobDone(const std::shared_ptr<std::future<void>>& j) {
  return !j || j->wait_for(std::chrono::seconds(0)) == std::future_status::ready;
}
static bool ReadingFinish(PlanetRead& t) {
  if (t.ready) return true;
  if (!t.job) return true;
  if (gPrepNoWait && !JobDone(t.job)) { gPrepPending = true; return false; }
  t.job->get();
  GLint was = 0;
  glGetIntegerv(GL_TEXTURE_BINDING_2D, &was);
  glGenTextures(1, &t.tex);
  glBindTexture(GL_TEXTURE_2D, t.tex);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, t.w, t.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, t.px.data());
  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
  glGenerateMipmap(GL_TEXTURE_2D);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glBindTexture(GL_TEXTURE_2D, (GLuint)was);
  t.ready = true;
  return true;
}
static void BoxBlur(std::vector<float>& a, int w, int h, int r) {
  std::vector<float> t(a.size());
  for (int y = 0; y < h; ++y) {                       // along a parallel: it wraps
    const float* s = &a[(size_t)y * w]; float* d = &t[(size_t)y * w];
    double acc = 0.0;
    for (int k = -r; k <= r; ++k) acc += s[((k % w) + w) % w];
    for (int x = 0; x < w; ++x) {
      d[x] = (float)(acc / (2 * r + 1));
      acc += s[(x + r + 1) % w] - s[((x - r) % w + w) % w];
    }
  }
  for (int x = 0; x < w; ++x) {
    double acc = 0.0;
    for (int k = -r; k <= r; ++k) acc += t[(size_t)std::clamp(k, 0, h - 1) * w + x];
    for (int y = 0; y < h; ++y) {
      a[(size_t)y * w + x] = (float)(acc / (2 * r + 1));
      acc += t[(size_t)std::min(y + r + 1, h - 1) * w + x] - t[(size_t)std::max(y - r, 0) * w + x];
    }
  }
}
PlanetRead* PlanetReading(GLuint tex, uint64_t stamp, bool air, const HeightFile* hf) {
  PerfCpu perfJob("job: land: planet reading");
  if (!tex) return nullptr;
  static PlanetRead slots[6];
  static int next = 0;
  GLint was = 0;
  glGetIntegerv(GL_TEXTURE_BINDING_2D, &was);
  glBindTexture(GL_TEXTURE_2D, tex);
  GLint w = 0, h = 0, level = 0;
  glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &w);
  glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &h);
  for (PlanetRead& t : slots)
    if (t.src == tex && t.stamp == stamp && t.w0 == w && t.h0 == h && t.air == air && t.hf == hf) { glBindTexture(GL_TEXTURE_2D, (GLuint)was); if (!ReadingFinish(t)) return nullptr; return t.tex ? &t : nullptr; }
  PlanetRead& t = slots[next];
  next = (next + 1) % 6;
  if (t.job && !t.ready) t.job->get();
  if (t.tex) glDeleteTextures(1, &t.tex);
  t = PlanetRead{};
  t.src = tex; t.stamp = stamp; t.w0 = w; t.h0 = h; t.air = air; t.hf = hf;
  while (w > 4096 && h > 1) { w /= 2; h /= 2; ++level; }
  GLint lw = 0, lh = 0;
  glGetTexLevelParameteriv(GL_TEXTURE_2D, level, GL_TEXTURE_WIDTH, &lw);
  glGetTexLevelParameteriv(GL_TEXTURE_2D, level, GL_TEXTURE_HEIGHT, &lh);
  if (lw < 16 || lh < 8) { glBindTexture(GL_TEXTURE_2D, (GLuint)was); t.ready = true; return nullptr; }
  t.w = lw; t.h = lh;
  t.px.resize((size_t)lw * lh * 4);
  glPixelStorei(GL_PACK_ALIGNMENT, 1);
  glGetTexImage(GL_TEXTURE_2D, level, GL_RGBA, GL_UNSIGNED_BYTE, t.px.data());
  glPixelStorei(GL_PACK_ALIGNMENT, 4);
  glBindTexture(GL_TEXTURE_2D, (GLuint)was);
  PlanetRead* tp = &t;
  t.job = std::make_shared<std::future<void>>(std::async(std::launch::async, [tp, lw, lh, air, hf]() {
  PlanetRead& t = *tp;
  const size_t n = (size_t)lw * lh;
  std::vector<float> A(n);
  if (air) {
    // Sea: blue for its brightness, or close to black and not red (deep water
    // in a picture is often nearly black and a little green). White is snow
    // and ice: land.
    size_t sea = 0;
    for (size_t i = 0; i < n; ++i) {
      const float r = t.px[i * 4] / 255.0f, g = t.px[i * 4 + 1] / 255.0f, b = t.px[i * 4 + 2] / 255.0f;
      const float lum = r * 0.299f + g * 0.587f + b * 0.114f;
      bool s = ((b - std::max(r, g)) / std::max(b, 0.02f) > 0.25f && lum < 0.5f) || (lum < 0.075f && r <= std::max(g, b) + 0.02f);
      // measured heights say it outright
      if (hf && hf->sea) s = hf->At(((double)(i % (size_t)lw) + 0.5) / lw, ((double)(i / (size_t)lw) + 0.5) / lh) < 0.0f;
      A[i] = s ? 1.0f : 0.0f;
      sea += s;
    }
    t.seaShare = (float)sea / (float)n;
    BoxBlur(A, lw, lh, 1);                             // a shore is a band a texel or two wide: noise places the line in it
    for (size_t i = 0; i < n; ++i) t.px[i * 4 + 3] = (unsigned char)std::lround(std::clamp(A[i], 0.0f, 1.0f) * 255.0f);
  } else {
    const int r = std::max(2, lw / 512);               // a few texels: a crater's shadow, not a dark plain
    std::vector<float> L(n), C[3];
    for (auto& c : C) c.resize(n);
    for (size_t i = 0; i < n; ++i) {
      for (int k = 0; k < 3; ++k) C[k][i] = t.px[i * 4 + k] / 255.0f;
      L[i] = C[0][i] * 0.299f + C[1][i] * 0.587f + C[2][i] * 0.114f;
    }
    std::vector<float> Lw = L;
    for (int p = 0; p < 3; ++p) { BoxBlur(Lw, lw, lh, r); for (auto& c : C) BoxBlur(c, lw, lh, r); }
    for (size_t i = 0; i < n; ++i) {
      const float ratio = L[i] / std::max(Lw[i], 0.02f);
      A[i] = ratio - 1.0f;
      if (ratio < 1.0f) {
        const float gain = std::min(1.0f / std::max(ratio, 1e-3f), 6.0f);
        const float k = std::clamp((0.75f - ratio) / 0.45f, 0.0f, 1.0f);    // deep in a shadow its own hue is noise
        for (int c = 0; c < 3; ++c) {
          const float v = (t.px[i * 4 + c] / 255.0f) * gain * (1.0f - k) + C[c][i] * k;
          t.px[i * 4 + c] = (unsigned char)std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f);
        }
      }
    }
    BoxBlur(A, lw, lh, 1);
    for (size_t i = 0; i < n; ++i) t.px[i * 4 + 3] = (unsigned char)std::lround(std::clamp(0.5f + 0.5f * A[i] / 0.6f, 0.0f, 1.0f) * 255.0f);
  }
  }));
  if (!ReadingFinish(t)) return nullptr;
  return &t;
}
static void ReadingAt(const PlanetRead& t, double u, double v, float out[4]) {
  const int x = std::clamp((int)(u * t.w), 0, t.w - 1), y = std::clamp((int)(v * t.h), 0, t.h - 1);
  const unsigned char* p = &t.px[((size_t)y * (size_t)t.w + (size_t)x) * 4];
  for (int k = 0; k < 4; ++k) out[k] = (float)p[k] / 255.0f;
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
// How mountainous the ground is, 20 x 20 over the widest level of a site and a
// little past it, on a lattice that belongs to the region and not to the site:
// two sites next to each other read the same cells. A normal map is rough where
// the planet has relief; with none, ranges are placed by the planet's seed.
std::vector<float> MountainMap(GLuint normalTex, LandInputs& in, double half, uint64_t stamp, const HeightFile* hf = nullptr) {
  const int N = kLandMtnN;
  std::vector<float> out((size_t)N * N, 0.0f);
  const TexRead* tr = normalTex ? &ReadTex(normalTex, 2048, stamp) : nullptr;
  const int lw = tr ? tr->lw : 0, lh = tr ? tr->lh : 0;
  auto hash3 = [&](double x, double y, double z) {
    const double v = std::sin(x * 127.1 + y * 311.7 + z * 74.7 + (double)(in.recipe.seed % 9973u)) * 43758.5453;
    return v - std::floor(v);
  };
  auto noise3 = [&](dvec3 p) {
    const double ix = std::floor(p.x), iy = std::floor(p.y), iz = std::floor(p.z);
    double f[3] = { p.x - ix, p.y - iy, p.z - iz };
    for (double& t : f) t = t * t * (3.0 - 2.0 * t);
    double acc = 0.0;
    for (int c = 0; c < 8; ++c) {
      const int a = c & 1, b = (c >> 1) & 1, d = (c >> 2) & 1;
      acc += hash3(ix + a, iy + b, iz + d) * (a ? f[0] : 1.0 - f[0]) * (b ? f[1] : 1.0 - f[1]) * (d ? f[2] : 1.0 - f[2]);
    }
    return acc;
  };
  // Cells as wide as when the widest level was a quarter of a kilometre a
  // texel: a wider level is covered by more of the same cells.
  const double cellM = 2.0 * std::min(half, 0.5 * 1024.0 * 256.0) / 16.0;
  const double i0x = std::floor(in.gO[0] / cellM) - N / 2, i0z = std::floor(in.gO[1] / cellM) - N / 2;
  in.mtnCell = cellM; in.mtnO[0] = i0x; in.mtnO[1] = i0z;
  for (int j = 0; j < N; ++j)
    for (int i = 0; i < N; ++i) {
      const double tx = (i0x + i + 0.5) * cellM / in.radiusM, tz = (i0z + j + 0.5) * cellM / in.radiusM;
      const double up = std::sqrt(std::max(1.0 - tx * tx - tz * tz, 0.0));
      const dvec3 d = Norm(dvec3{ in.anchor.x * up + in.aEast.x * tx + in.aSouth.x * tz,
                                  in.anchor.y * up + in.aEast.y * tx + in.aSouth.y * tz,
                                  in.anchor.z * up + in.aEast.z * tx + in.aSouth.z * tz });
      double rough;
      if (hf) {
        // measured: how much the ground in the cell stands above and below its own mean
        double s1 = 0.0, s2 = 0.0;
        for (int b = 0; b < 5; ++b)
          for (int a = 0; a < 5; ++a) {
            const double sx = tx + (a - 2) * 0.2 * cellM / in.radiusM, sz = tz + (b - 2) * 0.2 * cellM / in.radiusM;
            const double su = std::sqrt(std::max(1.0 - sx * sx - sz * sz, 0.0));
            const dvec3 e = Norm(dvec3{ in.anchor.x * su + in.aEast.x * sx + in.aSouth.x * sz,
                                        in.anchor.y * su + in.aEast.y * sx + in.aSouth.y * sz,
                                        in.anchor.z * su + in.aEast.z * sx + in.aSouth.z * sz });
            double eu = std::atan2(e.z, e.x) / 6.283185307179586;
            if (eu < 0.0) eu += 1.0;
            double hh = hf->At(eu, std::acos(std::clamp(e.y, -1.0, 1.0)) / 3.141592653589793);
            if (hf->sea) hh = std::max(hh, 0.0);
            s1 += hh; s2 += hh * hh;
          }
        rough = std::sqrt(std::max(s2 / 25.0 - (s1 / 25.0) * (s1 / 25.0), 0.0));
        out[(size_t)j * N + i] = (float)std::clamp((rough - 30.0) / 350.0, 0.0, 1.0);
        continue;
      }
      if (tr && !tr->px.empty()) {
        const std::vector<unsigned char>& px = tr->px;
        double u = std::atan2(d.z, d.x) / 6.283185307179586;
        if (u < 0.0) u += 1.0;
        const double v = std::acos(std::clamp(d.y, -1.0, 1.0)) / 3.141592653589793;
        const int win = std::clamp((int)std::lround(0.5 * cellM / (6.283185307179586 * in.radiusM / lw)), 2, 6);
        const int cx = (int)(u * lw), cy = (int)(v * lh);
        double acc = 0.0; int n = 0;
        for (int b = -win; b <= win; ++b)
          for (int a = -win; a <= win; ++a) {
            const int xx = ((cx + a) % lw + lw) % lw, yy = std::clamp(cy + b, 0, lh - 1);
            const unsigned char* p = &px[((size_t)yy * (size_t)lw + (size_t)xx) * 4];
            const double nx = p[0] / 127.5 - 1.0, ny = p[1] / 127.5 - 1.0;
            acc += std::sqrt(nx * nx + ny * ny); ++n;
          }
        rough = acc / n;
        out[(size_t)j * N + i] = (float)std::clamp((rough - 0.03) / 0.10, 0.0, 1.0);
      } else {
        rough = 0.6 * noise3(dvec3{ d.x * 5.0, d.y * 5.0, d.z * 5.0 }) + 0.4 * noise3(dvec3{ d.x * 13.0 + 7.0, d.y * 13.0, d.z * 13.0 });
        out[(size_t)j * N + i] = (float)std::clamp((rough - 0.50) / 0.20, 0.0, 1.0);
      }
    }
  return out;
}
// The ground view comes in by height: nothing of it at FadeHi of the radius
// up, all of it by FadeLo. Free flight hands over to the ground view there.
double FadeHi() { static const double v = std::getenv("LAND_FADE_HI") ? std::atof(std::getenv("LAND_FADE_HI")) : 0.11;  return v; }
// The ground is all there from this much of the radius up (about 450 km on an
// Earth: where a space station flies). FadeLo is where the ground VIEW takes
// the camera, and what the exposure and dusk dimming of that view go by.
double FadeFull() { static const double v = std::getenv("LAND_FADE_FULL") ? std::atof(std::getenv("LAND_FADE_FULL")) : 0.07; return v; }
double FadeLo() { static const double v = std::getenv("LAND_FADE_LO") ? std::atof(std::getenv("LAND_FADE_LO")) : 0.003; return v; }
double FreeLoM(double radiusM) { return std::max(FadeLo() * radiusM, 30.0); }
// Under this height above the ground its worked detail (valleys, erosion) is
// built; above it the ground is the quick kind that keeps up with any flight.
double DetailTopM(double radiusM) { const double lo = FreeLoM(radiusM); return std::max(0.2 * lo, std::min(2.0 * lo, 400.0)); }
bool   FreeOn() { static const bool v = !(std::getenv("LAND_FREE") && std::atoi(std::getenv("LAND_FREE")) == 0); return v; }
// A view in the site's frame (rows right, up, back; east, up, south) as the
// ground view's heading, tilt and sideways tilt. Exact: LandingView gives the
// same view back.
void ViewToAngles(const float v[9], float& yawOut, float& pitchOut, float& rollOut) {
  const double bx = v[6], by = v[7], bz = v[8], rx = v[0], ry = v[1], rz = v[2];
  const double pitch = -std::asin(std::clamp(by, -1.0, 1.0));
  const double yaw   = std::sqrt(bx * bx + bz * bz) > 1e-4 ? std::atan2(-bx, bz) : std::atan2(rz, rx);
  const double cyw = std::cos(yaw), syw = std::sin(yaw);
  const double ux = by * syw, uy = bz * cyw - bx * syw, uz = -by * cyw;      // level "up": back x right
  yawOut = (float)yaw; pitchOut = (float)pitch;
  rollOut = (float)std::atan2(rx * ux + ry * uy + rz * uz, rx * cyw + rz * syw);
}
// A vector turned about an axis (unit) by an angle.
dvec3 RotAxis(const dvec3& v, const dvec3& a, double ang) {
  const double c = std::cos(ang), sn = std::sin(ang), d = Dot(a, v) * (1.0 - c);
  const dvec3 x = Cross(a, v);
  return { v.x * c + x.x * sn + a.x * d, v.y * c + x.y * sn + a.y * d, v.z * c + x.z * sn + a.z * d };
}
// How much the camera turns with a world as it turns, by height above its
// sphere: all of it up to twice the height of its clouds (standing on it you
// are carried round; so is the air), none of it by the height the ground view
// has gone out at (from space you watch it turn). Evenly per factor of height.
double CoShare(double altM, double radiusM) {
  const double lo = FreeLoM(radiusM), h2 = lo * 0.08 / FadeLo();
  const double h1 = std::min(2.0 * 3.4 * std::max(1200.0, radiusM * 2.4e-4), 0.55 * lo);
  double t = std::clamp(std::log(std::max(altM, 1e-3) / h1) / std::log(h2 / h1), 0.0, 1.0);
  t = t * t * (3.0 - 2.0 * t);
  return 1.0 - t;
}
// The measured heights round a site, on the region's lattice: a square wide
// enough for the widest level wherever a following site may slide it. Its
// middle is a whole number of 64 cells, so going on a little reads nothing
// again, and two squares hold the same numbers where they overlap.
void HeightPatch(const HeightFile& hf, LandInputs& in) {
  PerfCpu perfJob("job: land: height patch");
  const int N = 1280, Q = 64;
  const double fileM = 6.283185307179586 * in.radiusM / hf.w;
  const double cell = LandingSite::TopHalfExtentM(in.radiusM) / 512.0;
  const double cell2 = fileM < 0.75 * cell ? 0.25 * cell : 0.0;
  const double cs[2] = { cell, cell2 > 0.0 ? cell2 : cell };
  double o[2][2];
  for (int k = 0; k < 2; ++k)
    for (int a = 0; a < 2; ++a) o[k][a] = std::round(in.gO[a] / cs[k] / Q) * Q - N / 2;
  struct Kept { const HeightFile* hf{nullptr}; dvec3 a{0, 0, 0}; double cell{0}, cell2{0}, o[2][2]{}; std::shared_ptr<const std::vector<float>> v; std::shared_ptr<std::future<void>> job; };
  static Kept kept[3];
  static int next = 0;
  in.hgtN = N; in.hgtCell = cell; in.hgtO[0] = o[0][0]; in.hgtO[1] = o[0][1];
  in.hgtCell2 = cell2; in.hgtO2[0] = o[1][0]; in.hgtO2[1] = o[1][1];
  in.hgtLam = (float)(2.0 * std::max(fileM, cell2 > 0.0 ? cell2 : cell));
  for (const Kept& k : kept)
    if (k.hf == &hf && k.cell == cell && k.cell2 == cell2 && k.o[0][0] == o[0][0] && k.o[0][1] == o[0][1] && k.o[1][0] == o[1][0] && k.o[1][1] == o[1][1] &&
        k.a.x == in.anchor.x && k.a.y == in.anchor.y && k.a.z == in.anchor.z) {
      if (gPrepNoWait && !JobDone(k.job)) { gPrepPending = true; in.hgt = nullptr; return; }
      if (k.job) k.job->wait();
      in.hgt = k.v; return;
    }
  auto v = std::make_shared<std::vector<float>>((size_t)N * N * 2, 0.0f);
  const HeightFile* hp = &hf;
  const dvec3 anchor = in.anchor, aEast = in.aEast, aSouth = in.aSouth;
  const double radiusM = in.radiusM, c0 = cs[0], c1 = cs[1], o00 = o[0][0], o01 = o[0][1], o10 = o[1][0], o11 = o[1][1];
  auto job = std::make_shared<std::future<void>>(std::async(std::launch::async, [v, hp, anchor, aEast, aSouth, radiusM, c0, c1, o00, o01, o10, o11, cell2]() {
  const HeightFile& hf = *hp;
  const int N = 1280;
  const double cs[2] = { c0, c1 }, o[2][2] = { { o00, o01 }, { o10, o11 } };
  struct { dvec3 anchor, aEast, aSouth; double radiusM; } in{ anchor, aEast, aSouth, radiusM };
  for (int c = 0; c < (cell2 > 0.0 ? 2 : 1); ++c)
    for (int j = 0; j < N; ++j) {
      const double tz = (o[c][1] + j + 0.5) * cs[c] / in.radiusM;
      for (int i = 0; i < N; ++i) {
        const double tx = (o[c][0] + i + 0.5) * cs[c] / in.radiusM;
        const double up = std::sqrt(std::max(1.0 - tx * tx - tz * tz, 0.0));
        const double dx = in.anchor.x * up + in.aEast.x * tx + in.aSouth.x * tz;
        const double dy = in.anchor.y * up + in.aEast.y * tx + in.aSouth.y * tz;
        const double dz = in.anchor.z * up + in.aEast.z * tx + in.aSouth.z * tz;
        const double l = std::max(std::sqrt(dx * dx + dy * dy + dz * dz), 1e-9);
        double u = std::atan2(dz, dx) / 6.283185307179586;
        if (u < 0.0) u += 1.0;
        (*v)[((size_t)j * N + i) * 2 + c] = hf.At(u, std::acos(std::clamp(dy / l, -1.0, 1.0)) / 3.141592653589793);
      }
    }
  }));
  Kept& k = kept[next];
  next = (next + 1) % 3;
  k.hf = &hf; k.a = in.anchor; k.cell = cell; k.cell2 = cell2; k.v = v; k.job = job;
  for (int c = 0; c < 2; ++c) for (int a = 0; a < 2; ++a) k.o[c][a] = o[c][a];
  if (gPrepNoWait && !JobDone(job)) { gPrepPending = true; in.hgt = nullptr; return; }
  job->wait();
  in.hgt = v;
}
bool CanLandOn(const PhysicsObject& o) {
  if (o.inertSlot()) return false;
  return o.shaderType == ObjectType::Planet || o.shaderType == ObjectType::SmallBody;
}
}  // namespace

bool Renderer::CanLand(const PhysicsObject& o) const {
  // A planet in pieces has no ground, and no sky round the sphere it was.
  return CanLandOn(o) && !InPieces(o.renderedObject) && o.surface.bands <= 0.5f && (double)o.renderRadius() * units::kKmPerAU * 1000.0 <= 1.5e7;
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
    if (Dot(c, c) > (r * 5.7 * 1.1) * (r * 5.7 * 1.1)) continue;      // only somewhere you have travelled to (the atlas's "arrived")
    const double t = b - std::sqrt(disc);
    if (t > 0.0 && t < bestT) {
      bestT = t; best = i;
      dirWorld = Norm(dvec3{ fwd.x * t - c.x, fwd.y * t - c.y, fwd.z * t - c.z });
    }
  }
  return best;
}

// Everything the site is made from: the place, its climate, what grows there.
bool Renderer::PrepareLanding(std::vector<PhysicsObject>& physicsObjects, int idx, const dvec3& dirWorld, LandInputs& in) {
  PerfCpu perfJob("job: land: prepare (whole)");
  gPrepPending = false;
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
  in = LandInputs{};
  in.p0 = Norm(MulT(R, dirWorld));
  const double radiusM0 = radiusM;
  {
    // The ground is laid out in a frame that belongs to a region of the
    // planet, a few hundred kilometres across on an Earth, and not to the
    // site: sites built one after another as you fly are then pieces of one
    // ground. The region is kept until the place is well outside it.
    static int regObj = -1;
    static std::string regName;
    static dvec3 regA{0, 1, 0};
    if (regObj != idx || regName != o.name || Dot(in.p0, regA) < std::cos(0.13)) {
      const double q = 12.0;
      regA = Norm(dvec3{ std::round(in.p0.x * q) / q, std::round(in.p0.y * q) / q, std::round(in.p0.z * q) / q });
      regObj = idx; regName = o.name;
    }
    in.anchor = regA;
    dvec3 ae = Cross(dvec3{0, 1, 0}, in.anchor);
    if (Dot(ae, ae) < 1e-10) ae = dvec3{1, 0, 0};
    in.aEast = Norm(ae);
    const dvec3 an = Norm(Cross(in.anchor, in.aEast));
    in.aSouth = dvec3{ -an.x, -an.y, -an.z };
    in.gO[0] = radiusM0 * Dot(in.p0, in.aEast);
    in.gO[1] = radiusM0 * Dot(in.p0, in.aSouth);
  }
  {
    // The same region always gives the same ground.
    auto hsh = [](double x, double y, double z, double k) { double v = std::sin(x * 127.1 + y * 311.7 + z * 74.7 + k) * 43758.5453; return (float)(v - std::floor(v)); };
    const double q = 1.0e4;
    const double qx = std::round(in.anchor.x * q), qy = std::round(in.anchor.y * q), qz = std::round(in.anchor.z * q);
    for (int k = 0; k < 3; ++k) in.siteSeed[k] = hsh(qx, qy, qz, 17.0 * k) * 61.0;
    if (std::getenv("LAND_SITESEED")) { const float v = (float)std::atof(std::getenv("LAND_SITESEED")); in.siteSeed[0] = v; in.siteSeed[1] = v * 1.7f; in.siteSeed[2] = v * 2.3f; }
  }
  dvec3 e = Cross(dvec3{0, 1, 0}, in.p0);
  if (Dot(e, e) < 1e-10) e = dvec3{1, 0, 0};
  in.east  = Norm(e);
  in.north = Norm(Cross(in.p0, in.east));
  in.recipe  = o.surface;
  in.radiusM = radiusM;
  in.hasAir  = o.atmosphereEnabled;
  landHasAir = in.hasAir;
  in.seed    = o.surface.seed * 2654435761u
             + (uint32_t)(std::fabs(in.anchor.x) * 9.1e5) + (uint32_t)(std::fabs(in.anchor.y) * 7.3e5) + (uint32_t)(std::fabs(in.anchor.z) * 5.7e5);
  RenderedObject& ro = o.renderedObject;
  in.planetTex   = ro.textureLoaded() ? ro.textureHandle() : 0;
  in.planetColor = ro.hasMeanColor() ? ro.meanColor : o.data.color;
  double u = std::atan2(in.p0.z, in.p0.x) / 6.283185307179586;
  if (u < 0.0) u += 1.0;
  const double v = std::acos(std::clamp(in.p0.y, -1.0, 1.0)) / 3.141592653589793;
  vec3 here{0.5f, 0.5f, 0.5f};
  bool gotHere = false;
  const uint64_t stamp = (uint64_t)o.surfaceBakedHash;
  if (TexelAt(in.planetTex, u, v, here, stamp)) {
    gotHere = true;
    in.planetColor = here;
    // A picture of a planet says where its seas are; the recipe does not know.
    const bool pictured = o.surfaceBakedHash == 0;
    const HeightFile* hf = pictured ? HeightsBeside(o.texturePath) : nullptr;
    const PlanetRead* rd = pictured ? PlanetReading(in.planetTex, stamp, o.atmosphereEnabled, hf) : nullptr;
    if (hf) HeightPatch(*hf, in);
    if (gPrepPending) return false;             // being worked out on another thread: ask again
    if (rd) {
      float q[4];
      ReadingAt(*rd, u, v, q);
      in.readTex = rd->tex;
      if (o.atmosphereEnabled) {
        if (q[3] > 0.5f) in.ocean = true;
        // A picture with seas in it says where each of them is: the ground reads
        // it place by place, and a site can hold a coast.
        in.picSea = rd->seaShare > 0.02f;
      } else {
        in.planetColor = vec3{ q[0], q[1], q[2] };       // without the shadow painted on it
        in.picRelief = hf ? 0.0f : 0.6f;                  // measured heights have the relief
      }
    }
  }
  const bool seaHere = in.ocean;
  if (in.picSea) in.ocean = false;
  if (o.surfaceBakedHash != 0 && o.surface.ice > 0.001f) {
    const float t = std::clamp(((float)std::fabs(in.p0.y) - (1.0f - o.surface.ice)) / 0.06f, 0.0f, 1.0f);
    in.ice = t * t * (3.0f - 2.0f * t);
  }
  if (o.atmosphereEnabled && o.surface.plants > 0.001f) {
    in.plants   = o.surface.plants;
    in.pictured = o.surfaceBakedHash == 0 && in.planetTex != 0;
    if (!in.pictured) {
      // wet and dry regions a fair fraction of the globe across, thinning toward the poles
      const double sd = (double)(o.surface.seed % 977u);
      const double wetness = std::sin(in.p0.x * 5.1 + sd) * std::sin(in.p0.y * 4.3 + 1.7 * sd) * std::sin(in.p0.z * 4.7 + 0.6 * sd);
      const double cold = std::max(std::fabs(in.p0.y) - 0.72, 0.0) * 3.5;
      in.climate = (float)std::clamp(0.62 + 0.75 * wetness - cold, 0.0, 1.0) * (1.0f - in.ice);
    }
  }
  double sunStops = 0.0;
  {
    // Warmth: the sunlight this planet gets, less toward its poles.
    double flux = 0.0;
    const dvec3 pc = CameraRelative(ro.coordinates, ro.localOffset);
    const int nL = (int)std::min(ro.litPositions.size(), ro.litColors.size());
    for (int i = 0; i < nL; ++i) {
      const vec3& p = ro.litPositions[(size_t)i]; const vec3& c = ro.litColors[(size_t)i];
      const dvec3 d{ p.x - pc.x, p.y - pc.y, p.z - pc.z };
      flux += std::max({ c.x, c.y, c.z }) / std::max(Dot(d, d), 1e-12);
    }
    const double kEarthFlux = 1.0;
    const double stops = flux > 0.0 ? std::log2(flux / kEarthFlux) : 0.0;
    sunStops = stops;
    in.warmth = (float)std::clamp(0.92 + 0.30 * stops - 0.90 * in.p0.y * in.p0.y, 0.0, 1.0);
  }
  if (const char* e = std::getenv("LAND_WARMTH")) in.warmth = (float)std::atof(e);
  // Mountains: a pictured planet's own relief map says where its ranges are.
  const bool picturedGlobe = o.surfaceBakedHash == 0;
  float mtnHere = o.surface.mountains * 0.5f;
  if (picturedGlobe) {
    in.mtnFromMap = true;
    in.mtnMap = MountainMap(ro.normalMapLoaded() ? ro.normalMapHandle() : 0, in, LandingSite::TopHalfExtentM(radiusM), stamp,
                            in.hgt ? HeightsBeside(o.texturePath) : nullptr);
    if (const char* e = std::getenv("LAND_MOUNTAINS")) in.mtnMap.assign((size_t)kLandMtnN * kLandMtnN, (float)std::atof(e));
    const int kx = std::clamp((int)(in.gO[0] / in.mtnCell - in.mtnO[0]), 0, 19), kz = std::clamp((int)(in.gO[1] / in.mtnCell - in.mtnO[1]), 0, 19);
    mtnHere = in.mtnMap[(size_t)kz * 20 + (size_t)kx];
  }
  // Snow lies above a height set by how cold the place is; trees climb a little way into it.
  {
    const double scale = radiusM / 6.371e6 * std::clamp((double)o.surface.relief, 0.3, 2.0);
    // Water snow needs a world warm enough for water to move at all: not Titan.
    in.snowOn = o.atmosphereEnabled && (o.surface.plants > 0.001f || o.surface.liquid) && 0.92 + 0.30 * sunStops > 0.25;
    const double base = (200.0 + 500.0 * mtnHere) * scale;          // how high the landing point itself is, roughly
    double line = ((double)in.warmth - 0.20) / 0.72 * 5200.0 * scale;
    // white in the picture, on a world with weather, is snow or ice
    const float mxc = std::max({ here.x, here.y, here.z }), mnc = std::min({ here.x, here.y, here.z });
    if (picturedGlobe && gotHere && mnc > 0.70f && mxc - mnc < 0.12f) line = std::min(line, base - 400.0 * scale);
    // heights are from the planet's own level now, and so is the line
    in.snowLine = (float)line;
    in.treeLine = in.snowLine + (float)(350.0 * scale);
    in.lapse    = (float)(0.72 / (5200.0 * scale));
    if (const char* e = std::getenv("LAND_SNOWLINE")) { in.snowOn = true; in.snowLine = (float)std::atof(e); in.treeLine = in.snowLine + (float)(350.0 * scale); }
    if (std::getenv("LAND_TREE_DEBUG")) std::cerr << "[land] mountains " << mtnHere << " warmth " << in.warmth << " snow " << (in.snowOn ? "on" : "off") << " line " << in.snowLine << " m, trees to " << in.treeLine << " m\n";
  }
  if (const char* e = std::getenv("LAND_PLANTS")) in.plants = (float)std::atof(e);
  if (in.plants > 0.0f) {
    // Trees follow the plants: thin cover is grass alone, more of it is wooded.
    float where = in.climate;
    if (in.pictured) {
      const float gr = std::max(in.planetColor.y, 1e-3f);
      auto ss = [](float a, float b, float x) { const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f); return t * t * (3.0f - 2.0f * t); };
      const float lum = in.planetColor.x * 0.3f + in.planetColor.y * 0.5f + in.planetColor.z * 0.2f;
      // dark green in the picture is forest, light green is open country
      where = ss(-0.10f, 0.03f, (in.planetColor.y - in.planetColor.x) / gr) * ss(0.98f, 0.88f, in.planetColor.z / gr)
            * (0.45f + 0.55f * ss(0.50f, 0.25f, lum));
    }
    const float t = std::clamp((in.plants * where - 0.25f) / 0.6f, 0.0f, 1.0f);
    in.forest = seaHere ? 0.0f : t * t * (3.0f - 2.0f * t);
    if (const char* e = std::getenv("LAND_FOREST")) in.forest = (float)std::atof(e);
    if (const char* e = std::getenv("LAND_WARMTH")) in.warmth = (float)std::atof(e);
    if (std::getenv("LAND_TREE_DEBUG")) std::cerr << "[land] plants " << in.plants << " forest " << in.forest << " warmth " << in.warmth << "\n";
  }
  return true;
}

bool Renderer::LandOn(std::vector<PhysicsObject>& physicsObjects, int idx, const dvec3& dirWorld, bool keepSaved) {
  if (idx < 0 || idx >= (int)physicsObjects.size()) return false;
  PhysicsObject& o = physicsObjects[(size_t)idx];
  // The descent may already have this place prepared, and most of it built.
  LandInputs in;
  if (landPreValid && landPreObj == idx && landPreName == o.name) in = landPreIn;
  else if (!PrepareLanding(physicsObjects, idx, dirWorld, in)) return false;
  landPreValid = false;
  landHasAir = in.hasAir;
  // LAND_STEPPED=<ms>: build in slices as a descent does, with the GL state
  // scrambled between them as a frame's drawing would leave it.
  if (const char* e = std::getenv("LAND_STEPPED")) {
    const double ms = std::atof(e);
    int n = 0; double worst = 0.0;
    if (gSite.Begin(in))
      for (;;) {
        const double t0 = glfwGetTime();
        const bool done = gSite.Step(ms);
        worst = std::max(worst, (glfwGetTime() - t0) * 1000.0); ++n;
        if ((glfwGetTime() - t0) * 1000.0 > 16.0) std::cerr << "[land] slice " << n << " took " << (glfwGetTime() - t0) * 1000.0 << " ms\n";
        if (done || !gSite.Building()) break;
        glUseProgram(0); glBindVertexArray(0); glViewport(3, 5, 77, 99);
        glEnable(GL_BLEND); glEnable(GL_DEPTH_TEST); glEnable(GL_SCISSOR_TEST); glScissor(0, 0, 4, 4);
        for (int u = 0; u < 12; ++u) { glActiveTexture(GL_TEXTURE0 + (GLenum)u); glBindTexture(GL_TEXTURE_2D, 0); }
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, 0);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
      }
    glDisable(GL_SCISSOR_TEST); glDisable(GL_BLEND);
    std::cerr << "[land] built in " << n << " slices of " << ms << " ms, longest " << worst << " ms\n";
  }
  if (std::getenv("LAND_CACHE_TEST")) {        // build, leave, come back: the second time is from memory
    gSite.Build(in); gSite.MarkUsed(); gSite.Destroy();
    const double t0 = glfwGetTime();
    gSite.Build(in); glFinish();
    std::cerr << "[land] back to a kept site in " << (glfwGetTime() - t0) * 1000.0 << " ms\n";
  }
  if (!gSite.Build(in)) {
    landMessage = "Could not build the landing site";
    landMessageAt = ImGui::GetTime();
    return false;
  }
  if (!landed && !keepSaved) {
    { const dvec3 r = CameraRelative(o.renderedObject.coordinates, o.renderedObject.localOffset); landSavedTranslate[0] = r.x; landSavedTranslate[1] = r.y; landSavedTranslate[2] = r.z; }
    std::memcpy(landSavedMatrix, camMatrix, sizeof(camMatrix));
    landSavedZoom = zoom;
  }
  EulerDegToMat3d(o.renderedObject.rotationDeg, landSpinRef);
  gSite.MarkUsed();
  landP0 = in.p0; landE = in.east; landN = in.north;
  landObj = idx; landed = true;
  landPos[0] = 0.0; landPos[2] = 0.0;
  landPos[1] = (double)gSite.Height(0.0, 0.0) + landEyeM;
  landFlying = landFlyCheck = false;
  landRoll = 0.0f;
  landYaw = 0.0f; landPitch = -0.04f;
  if (zoom < 20.0f || zoom > 90.0f) zoom = 60.0f;
  // The lowest ground within reach: the camera is kept above the planet's
  // sphere by at least this much, whatever hollow it walks into.
  ComputeLandDatum();
  landName = o.name;
  landMessageAt = -1.0;
  return true;
}

// The ground keeps up with a flying camera. A site is one piece of ground
// round one point; this builds the next piece ahead of the camera while the
// standing one is still drawn, and puts it in its place when it is whole.
// High up the pieces are the quick kind (no valleys or erosion: about a
// second each). Low down they are the worked kind, which take many seconds,
// so flight is slowed where it would leave the ground that is good enough for
// its height, and on first coming down it is held a little above the quick
// ground until the worked ground has taken its place.
//   subP: the point under the camera, in the world's own frame.
//   eyeM: the camera's height above the ground.
// True when the standing site was replaced this frame.
bool Renderer::LandFollow(std::vector<PhysicsObject>& physicsObjects, int idx, const dvec3& subP, double eyeM, bool landedMode, bool mayMove) {
  if (idx < 0 || idx >= (int)physicsObjects.size() || !gSite.Ready()) return false;
  PhysicsObject& o = physicsObjects[(size_t)idx];
  const double Rm  = gSite.Inputs().radiusM;
  const double now = ImGui::GetTime();
  const double dtS = (double)std::clamp(ImGui::GetIO().DeltaTime, 0.001f, 0.1f);
  LandFollowState& F = gFollow;
  if (F.obj != idx || F.prevAt < 0.0 || now - F.prevAt > 0.5) { F.vel = dvec3{0, 0, 0}; F.slow = 1.0; F.floorM = -1.0; F.nextValid = false; }
  else {
    const double k = 1.0 - std::exp(-dtS / 0.4);
    F.vel.x += ((subP.x - F.prevSub.x) * Rm / dtS - F.vel.x) * k;
    F.vel.y += ((subP.y - F.prevSub.y) * Rm / dtS - F.vel.y) * k;
    F.vel.z += ((subP.z - F.prevSub.z) * Rm / dtS - F.vel.z) * k;
  }
  F.obj = idx; F.prevSub = subP; F.prevAt = now;
  // how far off a site's middle the camera is, as the site's own map measures it
  auto boxOf = [&](const LandInputs& s) {
    const double c = Dot(subP, s.p0);
    if (c <= 0.05) return 1e30;
    return std::max(std::fabs(Dot(subP, s.east)), std::fabs(Dot(subP, s.north))) * Rm / c;
  };
  const bool   curQuick = gSite.Inputs().quick;
  const double wl   = gSite.WalkLimit();
  const double thr  = std::min(std::max(eyeM, 400.0), 0.45 * wl);          // further off the middle than this, a new site is wanted
  const double edge = std::min(std::max(3.4 * eyeM, 1200.0), 0.9 * wl);    // and past this the standing one is too coarse for this height
  const double hDet = DetailTopM(Rm);
  // With ground that follows the camera, flight never waits for the worked
  // kind: it is only begun once the camera is slow enough to still be over it
  // when it is done.
  const bool   folMode = gLandFast.follow;
  const double spd = std::sqrt(Dot(F.vel, F.vel));
  const bool   wantDetail = landedMode && (!mayMove || eyeM < (curQuick ? 1.0 : 1.5) * hDet) && (!folMode || !mayMove || spd * 12.0 < thr);
  double box = boxOf(gSite.Inputs());
  // following ground is under the camera wherever it goes, as far as its own map is good for
  auto boxF = [&]() { return (gSite.Following() && box < gSite.FollowReach()) ? 0.0 : box; };

  // some of the build, out of what the frame can spare
  if (gSite.Building()) {
    const double frameMs = std::max(dtS * 1000.0 - landBuildMs, 4.0);
    const double t0 = glfwGetTime();
    gSite.Step(now - landStillSince > 0.3 ? 33.0 : std::clamp(frameMs * 0.35, 4.0, 16.0));
    landBuildMs = (glfwGetTime() - t0) * 1000.0;
  } else landBuildMs = 0.0;
  if (gSite.Following()) {
    const LandInputs& s = gSite.Inputs();
    const double c = Dot(subP, s.p0);
    if (c > 0.05) {
      const double fx = Dot(subP, s.east) * Rm / c, fz = -Dot(subP, s.north) * Rm / c;
      // the mountain map is of the ground round one place: read again as the camera leaves it
      if (s.mtnFromMap && folMode) {
        if (F.mtnP0.x != s.p0.x || F.mtnP0.y != s.p0.y || F.mtnP0.z != s.p0.z) { F.mtnP0 = s.p0; F.mtnAt[0] = F.mtnAt[1] = 0.0; }
        else if (std::max(std::fabs(fx - F.mtnAt[0]), std::fabs(fz - F.mtnAt[1])) > 5000.0) {
          LandInputs t = s;
          double g2[2];
          gSite.RegionOf(fx, fz, g2);
          t.gO[0] = g2[0]; t.gO[1] = g2[1];
          const RenderedObject& ro = o.renderedObject;
          const std::vector<float> map = MountainMap(ro.normalMapLoaded() ? ro.normalMapHandle() : 0, t, LandingSite::TopHalfExtentM(Rm), (uint64_t)o.surfaceBakedHash,
                                                                 t.hgt ? HeightsBeside(o.texturePath) : nullptr);
          gSite.SetMountains(map, t.mtnCell, t.mtnO);
          F.mtnAt[0] = fx; F.mtnAt[1] = fz;
        }
      }
      // the place the view is aimed at, in the site's map, and how far off it is through the zoom
      double lx = fx, lz = fz, lookM = 1e30;
      {
        const dvec3 cb = CameraRelative(o.renderedObject.coordinates, o.renderedObject.localOffset);
        double R9[9];
        EulerDegToMat3d(o.renderedObject.rotationDeg, R9);
        const double au = (double)o.renderRadius() * (double)activeSizeExag();          // the radius, in scene units
        const dvec3 P = MulT(R9, dvec3{ -cb.x / au, -cb.y / au, -cb.z / au });           // the camera, in radii, in the world's own frame
        const dvec3 fw = Norm(MulT(R9, dvec3{ -(double)camMatrix[6], -(double)camMatrix[7], -(double)camMatrix[8] }));
        const double b = Dot(P, fw), cc = Dot(P, P) - 1.0, disc = b * b - cc;
        // past the edge of the world: the place on the limb nearest the line of sight
        const double tHit = disc > 0.0 ? -b - std::sqrt(disc) : -b;
        if (tHit > 0.0) {
          const dvec3 q = Norm(dvec3{ P.x + fw.x * tHit, P.y + fw.y * tHit, P.z + fw.z * tHit });
          const double cq = Dot(q, s.p0);
          if (cq > 0.3) {
            lx = Dot(q, s.east) * Rm / cq; lz = -Dot(q, s.north) * Rm / cq;
            lookM = tHit * Rm * std::min(1.0, std::tan((double)zoom * 3.14159265358979 / 360.0) / 0.3492);
          }
        }
      }
      gSite.Follow(fx, fz, eyeM, spd, dtS, folMode, lx, lz, lookM);
    }
  }

  bool swapped = false;
  if (F.nextValid && !gSite.NextIs(F.nextIn)) F.nextValid = false;           // given up somewhere else
  if (!F.nextValid && gSite.Building()) gSite.CancelNext();                  // not one of ours
  if (F.nextValid) {
    const double nb = boxOf(F.nextIn);
    if (gSite.NextReady()) {
      if (!mayMove || nb < boxF() || nb < thr) {
        const dvec3 p0 = gSite.Inputs().p0, e0 = gSite.Inputs().east, n0 = gSite.Inputs().north;
        if (gSite.Swap()) {
          const LandInputs& nw = gSite.Inputs();
          if (landedMode) {
            // the same place over the planet and the same way of looking, in the new site's own map
            auto toDir = [&](double x, double z) {
              return Norm(dvec3{ p0.x + (e0.x * x - n0.x * z) / Rm, p0.y + (e0.y * x - n0.y * z) / Rm, p0.z + (e0.z * x - n0.z * z) / Rm });
            };
            auto toXZ = [&](const dvec3& d, double& x, double& z) {
              const double k = Rm / std::max(Dot(d, nw.p0), 0.05);
              x = Dot(d, nw.east) * k; z = -Dot(d, nw.north) * k;
            };
            const double fx = std::sin((double)landYaw), fz = -std::cos((double)landYaw);
            double x0, z0, x1, z1;
            toXZ(toDir(landPos[0], landPos[2]), x0, z0);
            toXZ(toDir(landPos[0] + fx * 1000.0, landPos[2] + fz * 1000.0), x1, z1);
            landPos[0] = x0; landPos[2] = z0;
            float dy = (float)std::atan2(x1 - x0, -(z1 - z0)) - landYaw;
            dy -= 6.2831853f * std::round(dy / 6.2831853f);
            landYaw += dy;
          } else {
            landPreIn = nw;
            landPreValid = true; landPreObj = idx; landPreName = o.name; landPreSeenAt = now;
          }
          landP0 = nw.p0; landE = nw.east; landN = nw.north;
          swapped = true;
          box = boxOf(nw);
        }
      } else gSite.CancelNext();                    // the camera turned away from it: the standing one is the better
      F.nextValid = false;
    } else if (mayMove && nb > 1.3 * edge && nb > boxF()) {
      gSite.CancelNext(); F.nextValid = false;      // being built for where the camera is no longer going
    } else if (mayMove && F.nextIn.quick && wantDetail && box < 0.6 * edge) {
      gSite.CancelNext(); F.nextValid = false;      // low enough for the worked kind now
    }
  }
  const bool quickNow = gSite.Inputs().quick;
  if (!gSite.Building() && !gSite.NextReady() && now >= F.retryAt) {
    const bool upgrade = wantDetail && quickNow;
    const bool moved   = mayMove && boxF() > thr;
    const bool   quick = !wantDetail;
    // where the camera will be about when it is built, but never so far ahead that stopping would leave it behind
    const double T = quick ? 1.5 : 12.0;
    dvec3 lead{ F.vel.x * T, F.vel.y * T, F.vel.z * T };
    const double ll = std::sqrt(Dot(lead, lead)), cap = 0.9 * thr;
    // racing over at a speed no site would be built in time for: none is started
    if ((upgrade || moved) && !(quick && ll > 2.0 * edge && !gSite.Following())) {
      if (ll > cap) { lead.x *= cap / ll; lead.y *= cap / ll; lead.z *= cap / ll; }
      LandInputs ni;
      bool ok = true;
      if (!mayMove || (upgrade && box + std::min(ll, cap) < 0.5 * thr)) {
        ni = gSite.Inputs();                         // the same piece of ground, worked
      } else {
        double R9[9];
        EulerDegToMat3d(o.renderedObject.rotationDeg, R9);
        const dvec3 c = Norm(dvec3{ subP.x + lead.x / Rm, subP.y + lead.y / Rm, subP.z + lead.z / Rm });
        gPrepNoWait = true;
        ok = PrepareLanding(physicsObjects, idx, Mul(R9, c), ni);
        gPrepNoWait = false;
        ni.glade = false;
        // Worked ground coming in under ground already flown over: how wooded
        // the country is and where snow and trees stop are one reading a site,
        // so it keeps the standing one's. Woods and snow do not move as you land.
        const LandInputs& s = gSite.Inputs();
        if (ok && !quick && s.anchor.x == ni.anchor.x && s.anchor.y == ni.anchor.y && s.anchor.z == ni.anchor.z) {
          ni.forest = s.forest; ni.warmth = s.warmth; ni.climate = s.climate; ni.plants = s.plants;
          ni.snowOn = s.snowOn; ni.snowLine = s.snowLine; ni.treeLine = s.treeLine; ni.lapse = s.lapse;
        }
      }
      ni.quick = quick;
      ni.follow = quick && folMode;
      if (ok && !gSite.Is(ni) && gSite.BeginNext(ni)) { F.nextIn = ni; F.nextValid = true; F.retryAt = now + 0.2; }
      else F.retryAt = now + 3.0;
    }
  }

  // Slowed where flight would leave the ground that is good enough for this height.
  double want = 1.0;
  if (mayMove) {
    const double lo = FreeLoM(Rm);
    double w = landedMode ? 1.0 : 1.0 - std::clamp((eyeM - 2.0 * lo) / (2.0 * lo), 0.0, 1.0);
    if (now < F.retryAt - 1.0) w = 0.0;              // a site that cannot be made holds nobody back
    want = 1.0 - w * (1.0 - std::clamp((edge - boxF()) / (0.5 * edge), 0.1, 1.0));
  }
  // Coming down onto quick ground: slowed through the height its detail is
  // built at, and held above it by a little until the worked ground stands.
  if (landedMode && mayMove && quickNow && wantDetail && !folMode) {
    const double fl = std::max(0.08 * hDet, 25.0);
    if (F.floorM < 0.0) F.floorM = eyeM >= fl ? fl : 0.0;
    want = std::min(want, 0.25 + 0.75 * std::clamp((eyeM - 0.5 * hDet) / (0.5 * hDet), 0.0, 1.0));
    if (F.floorM > 0.0) {
      want = std::min(want, std::clamp((eyeM - F.floorM) / (0.6 * F.floorM), 0.08, 1.0));
      if (eyeM < 2.0 * F.floorM) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "Detail loading  %d%%", (int)((gSite.Building() ? gSite.Progress() : 0.0f) * 100.0f));
        landMessage = buf; landMessageAt = now - 0.3;
      }
    }
  } else F.floorM = -1.0;
  // down at once, back up over a second: a swap must not kick the speed
  F.slow += (want - F.slow) * (1.0 - std::exp(-dtS / (want < F.slow ? 0.15 : 1.0)));
  return swapped;
}

void Renderer::ComputeLandDatum() {
  double lo = 1e30;
  const double lim = std::min(gSite.WalkLimit(), 4000.0);
  for (int j = -8; j <= 8; ++j) for (int i = -8; i <= 8; ++i)
    lo = std::min(lo, (double)gSite.Height(lim * i / 8.0, lim * j / 8.0));
  landDatumM = lo;
  landDatumReady = true;
}

// Where the flying camera is in the site's own frame, and how much of the
// picture the ground view should be at that height. Exactly the inverse of
// what StepLanding does, so the ground view and the globe line up.
void Renderer::UpdateLandApproach(PhysicsObject& o, int idx, bool free) {
  landApproachFade = 0.0f; landApproachNear = 0.0f; landApproachObj = idx;
  if (!gSite.Ready()) return;
  if (!landDatumReady) ComputeLandDatum();
  dvec3 up, east, south;
  LandingAxes(o, up, east, south);
  const double exag  = (double)activeSizeExag();
  const double mToAU = exag / (units::kKmPerAU * 1000.0);
  const dvec3 c = CameraRelative(o.renderedObject.coordinates, o.renderedObject.localOffset);
  const dvec3 P{ -c.x, -c.y, -c.z };
  const double altM = (Dot(P, up) - (double)o.renderRadius() * exag) / mToAU;
  landApproachCam[0] = Dot(P, east) / mToAU;
  landApproachCam[1] = altM + landDatumM;
  landApproachCam[2] = Dot(P, south) / mToAU;
  const dvec3 ax[3] = { east, up, south };
  for (int r = 0; r < 3; ++r) for (int j = 0; j < 3; ++j)
    landApproachView[r * 3 + j] = (float)((double)camMatrix[r * 3] * ax[j].x + (double)camMatrix[r * 3 + 1] * ax[j].y + (double)camMatrix[r * 3 + 2] * ax[j].z);
  // In by height, evenly per factor of height: nothing at 3% of the radius up
  // (about 190 km on an Earth, where the flight down pauses), all of it by a tenth of that.
  const double R = gSite.Inputs().radiusM;
  const double kHi = FadeHi(), kLo = FadeLo();
  double f, nearF = 0.0;
  if (free) {
    // Free flight: by the height above the ground under the camera, so a
    // mountain does not start to fade while you are a metre over it; and a
    // site only just built comes in over a moment (landFreeIn).
    const double lim = gSite.WalkLimit();
    landFreeEyeM = landApproachCam[1] - (double)gSite.Height(std::clamp(landApproachCam[0], -lim, lim), std::clamp(landApproachCam[2], -lim, lim));
    const double lo = FreeLoM(R), hi = lo * kHi / kLo, full = std::max(lo * FadeFull() / kLo, lo);
    f = std::clamp(std::log(hi / std::max(landFreeEyeM, 1e-3)) / std::log(hi / full), 0.0, 1.0);
    f = f * f * (3.0 - 2.0 * f);
    const double in = std::clamp(landFreeIn, 0.0, 1.0);
    f *= in * in * (3.0 - 2.0 * in);
    nearF = std::clamp(std::log(lo * 0.08 / kLo / std::max(landFreeEyeM, 1e-3)) / std::log(0.08 / kLo), 0.0, 1.0);
  } else {
    f = std::clamp(std::log(kHi * R / std::max(altM, 1e-3)) / std::log(kHi / FadeFull()), 0.0, 1.0);
    f = f * f * (3.0 - 2.0 * f);
    nearF = std::clamp(std::log(0.08 * R / std::max(altM, 1e-3)) / std::log(0.08 / kLo), 0.0, 1.0);
    // not off to one side of the site either
    const double side = std::sqrt(landApproachCam[0] * landApproachCam[0] + landApproachCam[2] * landApproachCam[2]);
    if (side > 0.25 * LandingSite::TopHalfExtentM(R)) f = 0.0;
  }
  if (static const bool dbg = std::getenv("LAND_FADE_DBG") != nullptr; dbg) {
    static int n = 0;
    if (n++ % 60 == 0) std::cout << "[land] fade " << f << " eye " << landFreeEyeM << " alt " << altM << " in " << landFreeIn << " levels top half " << gSite.WalkLimit() << "\n";
  }
  landApproachFade = (float)f;
  landApproachNear = (float)(std::min(f, 1.0) * nearF * nearF * (3.0 - 2.0 * nearF));
  if (f >= 0.999) landApproachHide = &o.renderedObject;
}

void Renderer::LeaveLanding(std::vector<PhysicsObject>& physicsObjects, bool stayHere, bool keepSite) {
  if (!landed) return;
  const bool have = landObj >= 0 && landObj < (int)physicsObjects.size();
  if (have) physicsObjects[(size_t)landObj].renderedObject.landedHide = false;
  // Travelling on from the ground starts from where you stand, not from where you came.
  if (!stayHere) {
    // Back to where you came down from, measured from the world itself: it may
    // have moved a long way if the simulation played while you stood on it.
    if (have) {
      const RenderedObject& ro = physicsObjects[(size_t)landObj].renderedObject;
      const double c[3] = { ro.coordinates.x, ro.coordinates.y, ro.coordinates.z };
      const double l[3] = { ro.localOffset.x, ro.localOffset.y, ro.localOffset.z };
      for (int i = 0; i < 3; ++i) cameraTranslate[i] = landSavedTranslate[i] - (c[i] - gCamAnchor[i]) - l[i];
    }
    SetCameraMatrix(landSavedMatrix);
  }
  zoom = landSavedZoom;
  landed = false; landObj = -1;
  if (!keepSite) gSite.Destroy();
}

Renderer::LandMemo Renderer::CaptureLandMemo(const std::vector<PhysicsObject>& physicsObjects) const {
  LandMemo m;
  if (!landed || landObj < 0 || landObj >= (int)physicsObjects.size()) return m;
  m.valid = true; m.obj = landObj; m.name = physicsObjects[(size_t)landObj].name; m.p0 = landP0;
  for (int i = 0; i < 3; ++i) { m.pos[i] = landPos[i]; m.savedTranslate[i] = landSavedTranslate[i]; }
  m.yaw = landYaw; m.pitch = landPitch; m.zoom = zoom;
  std::memcpy(m.savedMatrix, landSavedMatrix, sizeof(landSavedMatrix));
  m.savedZoom = landSavedZoom;
  return m;
}

void Renderer::RestoreLanding(std::vector<PhysicsObject>& physicsObjects, const LandMemo& m) {
  if (!m.valid || landed || m.obj < 0 || m.obj >= (int)physicsObjects.size()) return;
  PhysicsObject& o = physicsObjects[(size_t)m.obj];
  if (o.name != m.name) return;
  double R[9];
  EulerDegToMat3d(o.renderedObject.rotationDeg, R);
  if (!LandOn(physicsObjects, m.obj, Mul(R, m.p0), true)) return;
  for (int i = 0; i < 3; ++i) { landPos[i] = m.pos[i]; landSavedTranslate[i] = m.savedTranslate[i]; }
  landFlyCheck = true;
  landYaw = m.yaw; landPitch = m.pitch; zoom = m.zoom;
  std::memcpy(landSavedMatrix, m.savedMatrix, sizeof(landSavedMatrix));
  landSavedZoom = m.savedZoom;
}

// l pressed: land on what is ahead, or leave.
// Where on a world the middle of the view rests, as latitude and longitude.
// North is the body's own pole (+Y of its frame) and longitude follows its
// map: the middle column is 0, the right half east. So on the Earth the
// numbers are the real ones. Any planet, moon or small body, landable or
// not, once it is more than a dot.
void Renderer::UpdateSurfaceCoords(std::vector<PhysicsObject>& physicsObjects) {
  surfCoordOn = false;
  if (!exploreFlying() || landed || exploreTripActive()) return;
  const dvec3 fwd{ -(double)camMatrix[6], -(double)camMatrix[7], -(double)camMatrix[8] };
  const double tanV = std::tan((double)zoom * 3.14159265358979 / 360.0);
  const double halfH = 0.5 * (double)ImGui::GetIO().DisplaySize.y;
  int best = -1; double bestT = 1e300;
  for (int i = 0; i < (int)physicsObjects.size(); ++i) {
    const PhysicsObject& o = physicsObjects[(size_t)i];
    if (o.renderedObject.inert) continue;
    if (o.shaderType != ObjectType::Planet && o.shaderType != ObjectType::SmallBody) continue;
    const dvec3 c = CameraRelative(o.renderedObject.coordinates, o.renderedObject.localOffset);
    const double r = (double)o.renderRadius() * (double)activeSizeExag();
    const double b = Dot(c, fwd), cc = Dot(c, c);
    if (!(b > 0.0) || !(r > 0.0)) continue;
    const double disc = b * b - (cc - r * r);
    if (disc < 0.0) continue;
    if (r / std::sqrt(cc) / tanV * halfH < 10.0) continue;          // a dot has no places on it to tell apart
    const double t = b - std::sqrt(disc);
    if (t > 0.0 && t < bestT) { bestT = t; best = i; }
  }
  if (best < 0) return;
  const PhysicsObject& o = physicsObjects[(size_t)best];
  const dvec3 c = CameraRelative(o.renderedObject.coordinates, o.renderedObject.localOffset);
  const dvec3 hit{ fwd.x * bestT, fwd.y * bestT, fwd.z * bestT };
  double Rm[9];
  EulerDegToMat3d(o.renderedObject.rotationDeg, Rm);
  const dvec3 p = Norm(MulT(Rm, dvec3{ hit.x - c.x, hit.y - c.y, hit.z - c.z }));
  const double lat = std::asin(std::clamp(p.y, -1.0, 1.0)) * 180.0 / 3.14159265358979;
  double u = std::atan2(p.z, p.x) / 6.283185307179586;
  if (u < 0.0) u += 1.0;
  const double lon = 180.0 - u * 360.0;      // the picture is loaded mirrored: its columns run east to west
  char buf[128];
  int nb = std::snprintf(buf, sizeof(buf), "%.2f\xC2\xB0 %c   %.2f\xC2\xB0 %c", std::fabs(lat), lat >= 0.0 ? 'N' : 'S', std::fabs(lon), lon >= 0.0 ? 'E' : 'W');
  // How high you are, and whether what you see is the globe or built ground.
  if (CanLand(o)) {
    const double upKm = (std::sqrt(Dot(c, c)) / ((double)o.renderRadius() * (double)activeSizeExag()) - 1.0) * (double)o.renderRadius() * units::kKmPerAU;
    const float  g = landFreeObj == best ? landApproachFade : 0.0f;
    if (upKm < 20000.0 && nb > 0 && nb < (int)sizeof(buf))
      std::snprintf(buf + nb, sizeof(buf) - (size_t)nb, upKm >= 10.0 ? "   %.0f km up   %s" : "   %.1f km up   %s", upKm,
                    g >= 0.999f ? "ground" : g > 0.0f ? "ground coming in" : "globe");
  }
  surfCoordText = buf;
  surfCoordRel = hit;
  surfCoordOn = true;
}

void Renderer::HandleLandRequest(std::vector<PhysicsObject>& physicsObjects) {
  if (landed && (landObj < 0 || landObj >= (int)physicsObjects.size() || !CanLandOn(physicsObjects[(size_t)landObj])))
    LeaveLanding(physicsObjects);
  // The editor works from space. Going there from the ground remembers where
  // you stood, and coming back to exploration puts you there again.
  if (landed && !exploring() && !landHeadless) {
    // With free flight on, the camera stays where it is and the ground stays in
    // the picture; coming back, the ground view takes it again where it then is.
    // The editor only goes along with the reference frame: the world you stood on.
    if (exploreLockObj != landObj && landObj >= 0 && landObj < (int)physicsObjects.size()) {
      ClearReferenceFrame();
      exploreLockObj = landObj; exploreLockName = physicsObjects[(size_t)landObj].name;
      exploreLockHasLast = false;
    }
    if (FreeOn()) LandFreeLeave(physicsObjects);
    else { landEditorMemo = CaptureLandMemo(physicsObjects); LeaveLanding(physicsObjects); }
  }
  // Camera keys are playing: they have the camera, from the ground too. The
  // ground stays in the picture where the path is low.
  if (exploring() && frameCamKeyed) {
    landRequest = 0;
    if (landed) { if (FreeOn()) LandFreeLeave(physicsObjects); else LeaveLanding(physicsObjects); }
  }
  landFreeCarryObj = -1; landFreeLive = false;
  if (!landed && exploring() && !frameCamKeyed && landEditorMemo.valid) {
    const LandMemo m = landEditorMemo;
    landEditorMemo.valid = false;
    RestoreLanding(physicsObjects, m);
  }
  // The world turned under you: where you came from in space turns with it, so
  // leaving takes you up from the spot you stand on, not from where it was.
  if (landed || landDescentActive || landAscentActive) {
    const int bi = landed ? landObj : landDescentObj;
    if (bi >= 0 && bi < (int)physicsObjects.size()) {
      double R[9], D[9];
      EulerDegToMat3d(physicsObjects[(size_t)bi].renderedObject.rotationDeg, R);
      bool same = true;
      for (int i = 0; i < 9; ++i) if (R[i] != landSpinRef[i]) same = false;
      if (!same) {
        for (int r = 0; r < 3; ++r) for (int c = 0; c < 3; ++c)      // D = R * ref^T
          D[r * 3 + c] = R[r * 3] * landSpinRef[c * 3] + R[r * 3 + 1] * landSpinRef[c * 3 + 1] + R[r * 3 + 2] * landSpinRef[c * 3 + 2];
        const dvec3 t = Mul(D, dvec3{ landSavedTranslate[0], landSavedTranslate[1], landSavedTranslate[2] });
        landSavedTranslate[0] = t.x; landSavedTranslate[1] = t.y; landSavedTranslate[2] = t.z;
        for (int r = 0; r < 3; ++r) {      // each camera axis turns too
          const dvec3 a = Mul(D, dvec3{ landSavedMatrix[r * 3], landSavedMatrix[r * 3 + 1], landSavedMatrix[r * 3 + 2] });
          landSavedMatrix[r * 3] = (float)a.x; landSavedMatrix[r * 3 + 1] = (float)a.y; landSavedMatrix[r * 3 + 2] = (float)a.z;
        }
        std::memcpy(landSpinRef, R, sizeof(R));
      }
    }
  }
  if (!exploring() && (landDescentActive || landAscentActive)) { std::cerr << "[land] flight dropped: not exploring\n"; landDescentActive = landAscentActive = false; }
  const int req = landRequest;
  landRequest = 0;
  landMarkCount = 0;
  UpdateSurfaceCoords(physicsObjects);
  if (landWarm > 0 && !std::getenv("LAND_WARM_HOLD")) --landWarm;
  if (exploring() && !landPrewarmed) { landPrewarmed = true; gSite.Prewarm(); }
  // How long the view has been still: a build may take most of a frame then, since nothing shows the frame rate.
  {
    bool same = true;
    for (int i = 0; i < 9; ++i) if (camMatrix[i] != landStillMat[i]) same = false;
    for (int i = 0; i < 3; ++i) if (cameraTranslate[i] - gCamAnchor[i] != landStillPos[i]) same = false;
    if (!same || ImGui::GetIO().MouseDelta.x != 0.0f || ImGui::GetIO().MouseDelta.y != 0.0f) landStillSince = ImGui::GetTime();
    std::memcpy(landStillMat, camMatrix, sizeof(landStillMat));
    for (int i = 0; i < 3; ++i) landStillPos[i] = cameraTranslate[i] - gCamAnchor[i];
  }
  landApproachHide = nullptr;
  if (!landDescentActive && !landAscentActive) landApproachFade = 0.0f;
  // A site nobody is using any more: a descent or a climb that ended or was given up.
  if (!landed && !landDescentActive && !landAscentActive && !landPreValid && (gSite.Ready() || gSite.Building())) gSite.Destroy();
  if (landDescentActive) {
    if (req == 3) {
      // Given up: back to where the way down began, as leaving the ground does.
      landDescentActive = false;
      if (landDescentObj >= 0 && landDescentObj < (int)physicsObjects.size()) {
        const RenderedObject& ro = physicsObjects[(size_t)landDescentObj].renderedObject;
        const double c[3] = { ro.coordinates.x, ro.coordinates.y, ro.coordinates.z };
        const double l[3] = { ro.localOffset.x, ro.localOffset.y, ro.localOffset.z };
        for (int i = 0; i < 3; ++i) cameraTranslate[i] = landSavedTranslate[i] - (c[i] - gCamAnchor[i]) - l[i];
        SetCameraMatrix(landSavedMatrix);
        zoom = landSavedZoom;
        invalidateZoomAnchor();
        rtDirty = true;
      }
      return;
    }
    if (req == 2) landDescentSkip = true;            // Enter: set down as soon as the ground is built
    if (req != 1) StepLandDescent(physicsObjects);
    return;
  }
  if (landAscentActive) {
    if (req == 2) landAscentT = 2.0;                 // Enter: back where you came from, now
    if (req != 1) StepLandAscent(physicsObjects);
    return;
  }
  if (req == 3) return;
  if (landed) {
    if (req == 1 && !landHeadless) StartLandAscent(physicsObjects);      // l: fly up
    else if (req != 0) LeaveLanding(physicsObjects);                     // L: at once
    return;
  }
  StepLandFree(physicsObjects);
  if (landed) return;                       // low enough: the ground view has the camera now
  dvec3 dir;
  bool preUnderRing = false;
  int idx = LandingPick(physicsObjects, dir);
  // The ring on the ground: where l would set you down.
  if (idx >= 0 && exploreFlying() && !landHeadless && !exploreTripActive() && CanLand(physicsObjects[(size_t)idx])) {
    const PhysicsObject& o = physicsObjects[(size_t)idx];
    const dvec3 c = CameraRelative(o.renderedObject.coordinates, o.renderedObject.localOffset);
    const double r = (double)o.renderRadius() * (double)activeSizeExag();
    const dvec3 hit{ c.x + dir.x * r, c.y + dir.y * r, c.z + dir.z * r };
    // about the same size on screen from any distance, but never a large part of the body
    const double want = std::sqrt(Dot(hit, hit)) * std::tan((double)zoom * 3.14159265358979 / 360.0) * 0.009;
    const double ang  = std::min(want / r, 0.30);
    dvec3 t1 = Cross(dir, std::fabs(dir.y) < 0.9 ? dvec3{0, 1, 0} : dvec3{1, 0, 0});
    t1 = Norm(t1);
    const dvec3 t2 = Cross(dir, t1);
    const double ca = std::cos(ang), sa = std::sin(ang);
    for (int i = 0; i < 49; ++i) {
      const double ph = 6.283185307179586 * (double)i / 48.0, cp = std::cos(ph), sp = std::sin(ph);
      const dvec3 n{ dir.x * ca + (t1.x * cp + t2.x * sp) * sa, dir.y * ca + (t1.y * cp + t2.y * sp) * sa,
                     dir.z * ca + (t1.z * cp + t2.z * sp) * sa };
      landMark[i] = dvec3{ c.x + n.x * r, c.y + n.y * r, c.z + n.z * r };
    }
    landMarkCount = 49;
  }
  // Nothing is built for where the ring rests: a site is begun by a landing
  // or by flying low over the world. One already there under the ring is used.
  {
    const double now = ImGui::GetTime();
    const bool ring = landMarkCount > 0;
    preUnderRing = false;
    auto bodyDir = [&](int i, const dvec3& d) { double R[9]; EulerDegToMat3d(physicsObjects[(size_t)i].renderedObject.rotationDeg, R); return Norm(MulT(R, d)); };
    auto near = [](const dvec3& a, const dvec3& b) { const dvec3 x = Cross(a, b); return Dot(x, x) < 1e-8 && Dot(a, b) > 0.0; };   // within about 600 m on an Earth
    const bool preHere = landPreValid && landPreObj >= 0 && landPreObj < (int)physicsObjects.size() &&
                         physicsObjects[(size_t)landPreObj].name == landPreName;
    if (landPreValid && !preHere) landPreValid = false;
    if (ring && landFreeObj < 0) {
      const dvec3 d = bodyDir(idx, dir);
      if (preHere && landPreObj == idx && near(d, landPreIn.p0)) {
        landPreSeenAt = now; preUnderRing = true;
        dir = [&] { double R[9]; EulerDegToMat3d(physicsObjects[(size_t)idx].renderedObject.rotationDeg, R); return Norm(Mul(R, landPreIn.p0)); }();   // l lands on the spot already built
      } else if (landCandObj != idx || !near(d, landCandDir)) {
        landCandObj = idx; landCandDir = d; landCandAt = now;
      }
    }
    if (landPreValid && now - landPreSeenAt > 20.0) landPreValid = false;      // looked away for good: let it go
    if (landPreValid && !gSite.Ready() && (exploreFlying() || (!exploring() && FreeOn()))) {
      const double frameMs = std::max((double)std::clamp(ImGui::GetIO().DeltaTime, 0.0f, 0.1f) * 1000.0 - landBuildMs, 4.0);
      const double t0 = glfwGetTime();
      gSite.Step(now - landStillSince > 0.3 ? 24.0 : std::clamp(frameMs * 0.35, 4.0, 16.0));
      landBuildMs = (glfwGetTime() - t0) * 1000.0;
      if (gSite.Ready()) {         // draw it unseen for a few frames: shadows, rocks and trees are then in place
        landP0 = landPreIn.p0; landE = landPreIn.east; landN = landPreIn.north;
        landWarm = 4;
      }
    } else if (!gSite.Building()) landBuildMs = 0.0;
  }
  if (req == 0) return;
  // Low over ground that is already in the picture: it is the ground you are set down on.
  if (landFreeOwns && landFreeObj >= 0 && landFreeObj < (int)physicsObjects.size() && landPreValid && landApproachFade > 0.0f) {
    double R[9];
    EulerDegToMat3d(physicsObjects[(size_t)landFreeObj].renderedObject.rotationDeg, R);
    idx = landFreeObj; dir = Norm(Mul(R, landPreIn.p0)); preUnderRing = true;
  }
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
  PhysicsObject& o = physicsObjects[(size_t)idx];
  const bool preReady = landPreValid && landPreObj == idx && landPreName == o.name && preUnderRing;   // dir was set to it above
  if (!preReady) landPreValid = false;
  if (req == 2 || landHeadless || !CanLand(o)) { LandOn(physicsObjects, idx, dir); return; }   // at once (or to say why not)
  StartLandDescent(physicsObjects, idx, dir);
}

// How fast flight goes at a height above the ground, metres a second: a walk
// at the ground, and by the height above it. Flight in space near a world and
// flight in the ground view both go by this.
double Renderer::LandFlySpeed(double heightM) const {
  const double zs = std::clamp(std::sqrt((double)zoom / 45.0), 0.1, 1.3);
  return std::max(6.0, 60.0 * (double)cameraSpeed * 1.2 * (double)cameraSpeedFactor * zs * std::max(heightM, 0.0) / 3.0);
}

// Free flight and the ground are one thing. Low over a world you can land on,
// its ground is built under the camera and comes into the picture by height,
// as on the flight down; low enough that it is the whole picture, the ground
// view takes the camera over where it is, looking where it looks (flying, not
// standing). Flying up out of the ground view hands it back (LandFreeLeave).
void Renderer::StepLandFree(std::vector<PhysicsObject>& physicsObjects) {
  landFreeHeightM = -1.0; landFreeSlow = 1.0f;
  const bool show  = FreeOn() && !landHeadless && !rayTracerView;
  // In exploration, all of it. In the editor the ground is built and shown and
  // is as solid, but the ground view does not take the camera.
  const bool act   = show && exploring() && exploreFlying() && !exploreTripActive() && !frameCamKeyed;
  const bool build = act || (show && (!exploring() || frameCamKeyed));
  const bool solid = act || (show && !exploring() && !frameCamKeyed);
  auto none = [&] { landFreeOwns = false; landFreeObj = -1; landFreeIn = 0.0; landFreeFloorM = -1.0; landFreeFailed = false; landSpinPrevObj = -1; };
  if (!show) { none(); return; }
  const double exag  = (double)activeSizeExag();
  const double mToAU = exag / (units::kKmPerAU * 1000.0);
  const double now   = ImGui::GetTime();
  // The world the camera is lowest over, by its own size.
  static const double kTrig = 0.15;
  int best = -1; double bestRel = kTrig; dvec3 bc{0, 0, 0};
  for (int i = 0; i < (int)physicsObjects.size(); ++i) {
    const PhysicsObject& b = physicsObjects[(size_t)i];
    if (!CanLand(b)) continue;
    const dvec3 c = CameraRelative(b.renderedObject.coordinates, b.renderedObject.localOffset);
    const double r = (double)b.renderRadius() * exag;
    if (!(r > 0.0)) continue;
    const double rel = (std::sqrt(Dot(c, c)) - r) / r;
    if (rel < bestRel) { bestRel = rel; best = i; bc = c; }
  }
  if (best < 0) { none(); return; }
  PhysicsObject& o = physicsObjects[(size_t)best];
  const double r  = (double)o.renderRadius() * exag;
  const double Rm = (double)o.renderRadius() * units::kKmPerAU * 1000.0;
  double R9[9];
  EulerDegToMat3d(o.renderedObject.rotationDeg, R9);
  dvec3 P{ -bc.x, -bc.y, -bc.z };
  // (in the editor only with the world you are over: there it is a choice)
  if ((act && !ExploreLockActive()) || (build && exploreLockObj == best)) landFreeCarryObj = best;
  double dist = std::sqrt(Dot(P, P));
  if (!(dist > 0.0)) return;
  const dvec3 Pn = Norm(P);
  // The sphere is a floor until the ground is there to be one (the ground can
  // lie below it, and in the editor the ground view never takes over).
  const bool onGround = !exploring() && cinematicViewEnabled && landFreeOwns && landFreeObj == best && landFreeIn >= 1.0 &&
                        gSite.Ready() && landWarm == 0;
  if (solid && !onGround && (dist - r) / mToAU < 2.0) {
    const double push = r + 2.0 * mToAU - dist;
    cameraTranslate[0] -= Pn.x * push; cameraTranslate[1] -= Pn.y * push; cameraTranslate[2] -= Pn.z * push;
    dist += push; P = dvec3{ Pn.x * dist, Pn.y * dist, Pn.z * dist };
    invalidateZoomAnchor();
  }
  double altM = (dist - r) / mToAU;
  landFreeObj = best;
  landFreeHeightM = altM;
  // Where you came from: the last place above the height the ground starts to show at.
  if (act && (dist - r) / r > FadeHi()) {
    landSavedTranslate[0] = -P.x; landSavedTranslate[1] = -P.y; landSavedTranslate[2] = -P.z;
    std::memcpy(landSavedMatrix, camMatrix, sizeof(camMatrix));
    landSavedZoom = zoom;
    landFreeSavedObj = best;
  }
  const dvec3 subP = Norm(MulT(R9, P));                       // the point under the camera, in the world's own frame
  const double T  = LandingSite::TopHalfExtentM(Rm);
  const bool mine  = landPreValid && landPreObj == best && landPreName == o.name && (gSite.Ready() || gSite.Building());
  const bool ready = mine && gSite.Ready();
  const double wall = ready ? gSite.WalkLimit() : 0.5 * T;
  // The ground follows the camera: the next piece is built ahead and takes over.
  double followSlow = 1.0;
  if (ready && landWarm == 0 && build) {
    LandFollow(physicsObjects, best, subP, altM, false, true);
    followSlow = gFollow.slow;
  }
  // How far off the middle of the site the camera is, as the ground view's own limit measures it.
  double box = 1e30;
  if (mine && Dot(subP, landPreIn.p0) > 0.0)
    box = std::max(std::fabs(Dot(subP, landPreIn.east)), std::fabs(Dot(subP, landPreIn.north))) * dist / mToAU;
  landFreeOwns = mine;
  if (!mine) landFreeIn = 0.0;
  else landPreSeenAt = now;
  if (ready && landWarm == 0) {
    landP0 = landPreIn.p0; landE = landPreIn.east; landN = landPreIn.north;
    landHasAir = landPreIn.hasAir;
    const double dtS = (double)std::clamp(ImGui::GetIO().DeltaTime, 0.0f, 0.1f);
    // Over the site it comes in; past its edge it goes out, and a new one is built further on.
    if (box <= wall) landFreeIn = std::min(landFreeIn + dtS / 1.2, 1.0);
    else             landFreeIn = std::max(landFreeIn - dtS / 0.8, 0.0);
    UpdateLandApproach(o, best, true);
    landFreeLive = true;
    // The ground stops you here as it does in the ground view.
    if (solid && box <= wall) {
      const double gy = (double)gSite.Height(std::clamp(landApproachCam[0], -wall, wall), std::clamp(landApproachCam[2], -wall, wall)) + landEyeM;
      if (landApproachCam[1] < gy) {
        dvec3 up, east, south;
        LandingAxes(o, up, east, south);
        const double push = (gy - landApproachCam[1]) * mToAU;
        cameraTranslate[0] -= up.x * push; cameraTranslate[1] -= up.y * push; cameraTranslate[2] -= up.z * push;
        invalidateZoomAnchor();
        UpdateLandApproach(o, best, true);
      }
    }
    landFreeHeightM = std::max(landFreeEyeM - landEyeM, 0.0);
    // Low enough that the ground is the whole picture: the ground view takes over.
    if (act && landFreeIn >= 1.0 && box < 0.96 * wall && landFreeEyeM <= 0.9 * FreeLoM(Rm)) {
      const float  z0 = zoom;
      const double cam3[3] = { landApproachCam[0], landApproachCam[1], landApproachCam[2] };
      float v[9];
      std::memcpy(v, landApproachView, sizeof(v));
      if (landFreeSavedObj != best) {            // nothing noted on the way in: straight up from here
        const double d = r * (1.0 + 1.5 * FadeHi());
        landSavedTranslate[0] = -Pn.x * d; landSavedTranslate[1] = -Pn.y * d; landSavedTranslate[2] = -Pn.z * d;
        std::memcpy(landSavedMatrix, camMatrix, sizeof(camMatrix));
        landSavedZoom = zoom;
        landFreeSavedObj = best;
      }
      const double datum0 = landDatumM;
      if (LandOn(physicsObjects, best, Norm(Mul(R9, landPreIn.p0)), true)) {
        landDatumM = datum0; landDatumReady = true;             // heights are the planet's own: nothing moves at the handover
        gSite.MarkUsed(false);                                  // ground flown over is not ground to keep
        landPos[0] = std::clamp(cam3[0], -gSite.WalkLimit(), gSite.WalkLimit());
        landPos[2] = std::clamp(cam3[2], -gSite.WalkLimit(), gSite.WalkLimit());
        landPos[1] = std::max(cam3[1], (double)gSite.Height(landPos[0], landPos[2]) + landEyeM);
        ViewToAngles(v, landYaw, landPitch, landRoll);          // the same view
        landFlying = false; landFlyCheck = true;                // flying or standing, by the height it finds itself at
        zoom = z0;
        landFreeOwns = false; landFreeObj = -1; landFreeIn = 1.0; landFreeHeightM = -1.0; landFreeFloorM = -1.0;
        landApproachFade = 0.0f; landApproachHide = nullptr;
        landFreeCarryObj = -1; landFreeLive = false;
      }
      return;
    }
  } else if (solid && mine && !ready && altM < FreeLoM(Rm) * FadeHi() / FadeLo()) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "Preparing the ground  %d%%", (int)(gSite.Progress() * 100.0f));
    landMessage = buf; landMessageAt = now - 0.3;
  }
  // Ground for where you are now: when there is none, or it has been left
  // behind and nothing of it shows. Not while passing over at speed: the
  // point under the camera has to hold for a moment first.
  const bool unseen = !ready || landFreeIn <= 0.0 || landApproachFade <= 0.0f;
  if (build && unseen && (!mine || box > 0.7 * wall) && !(ready && gSite.Building())) {
    const dvec3 x = Cross(subP, landFreeCand);
    if (landFreeCandObj != best || Dot(subP, landFreeCand) < 0.0 || std::sqrt(Dot(x, x)) * Rm > 0.1 * T) {
      landFreeCandObj = best; landFreeCand = subP; landFreeCandAt = now;
    } else if (now - landFreeCandAt > 0.15) {
      gPrepNoWait = true;
      landPreValid = PrepareLanding(physicsObjects, best, Pn, landPreIn);
      gPrepNoWait = false;
      // the planet's reading or its heights are still being worked out: nothing has failed, ask again shortly
      if (!landPreValid && gPrepPending) landFreeCandAt = now - 0.10;
      else {
      landPreIn.quick = true;                          // the kind that is there in a second: its detail comes when you are low
      landPreIn.follow = gLandFast.follow;
      landPreIn.folEyeM = altM;
      landPreIn.glade = false;
      landPreObj = best; landPreName = o.name; landPreSeenAt = now;
      landFreeIn = 0.0; landDatumReady = false; landApproachFade = 0.0f; landApproachHide = nullptr;
      if (landPreValid) {
        if (!gSite.Begin(landPreIn)) landPreValid = false;
        else if (gSite.Ready()) landWarm = 4;          // one kept in memory: there at once
      }
      landFreeOwns = landPreValid;
      landFreeFailed = !landPreValid;
      landFreeCandAt = now + 3.0;                      // one that could not be made is not tried again at once
      }
    }
  }
  // Coming down with no ground to show yet, you are slowed and then held
  // above the height it would show from, so it is never seen arriving.
  // Already under that height (its edge was crossed down here), you are not.
  const bool usable = ready && landWarm == 0 && box <= wall && landFreeIn >= 1.0;
  if (!solid || usable || landFreeFailed) landFreeFloorM = -1.0;
  else {
    const double holdM = 1.3 * FreeLoM(Rm) * FadeHi() / FadeLo();
    if (landFreeFloorM < 0.0) landFreeFloorM = altM >= holdM ? holdM : 0.0;
    if (landFreeFloorM > 0.0) {
      if (altM < landFreeFloorM) {
        const double push = (landFreeFloorM - altM) * mToAU;
        cameraTranslate[0] -= Pn.x * push; cameraTranslate[1] -= Pn.y * push; cameraTranslate[2] -= Pn.z * push;
        altM = landFreeFloorM;
        invalidateZoomAnchor();
      }
      landFreeSlow = (float)std::clamp((altM - landFreeFloorM) / (0.6 * landFreeFloorM), 0.08, 1.0);
      followSlow = 1.0;
      if (altM < 1.25 * landFreeFloorM) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "Preparing the ground  %d%%", (int)((mine ? gSite.Progress() : 0.0f) * 100.0f));
        landMessage = buf; landMessageAt = now - 0.3;
      }
    }
  }
  if (solid) landFreeSlow = std::min(landFreeSlow, (float)followSlow);
  LandFreeNoteCam();
}

// Low over a world in space flight, after the bodies have been stepped: the
// camera goes with the world as it moves, and round with it as it turns by
// the share its height gives (CoShare): all of it low down, where the ground
// view is the picture, none by the height that picture has gone out at.
void Renderer::LandFreeCarry(std::vector<PhysicsObject>& physicsObjects) {
  if (landed) return;
  if (frameCamKeyed) {                                 // its keys have put it where it belongs
    landCarryObj = -1;
    if (landFreeLive && gSite.Ready() && landFreeCarryObj >= 0 && landFreeCarryObj < (int)physicsObjects.size())
      UpdateLandApproach(physicsObjects[(size_t)landFreeCarryObj], landFreeCarryObj, true);
    LandFreeNoteCam();
    return;
  }
  const int idx = landFreeCarryObj;
  if (idx < 0 || idx >= (int)physicsObjects.size()) { landCarryObj = -1; return; }
  PhysicsObject& o = physicsObjects[(size_t)idx];
  const int fc = ImGui::GetFrameCount();
  // with a lock on this world the lock has already moved the camera
  const bool locked = ExploreLockActive() && exploreLockObj == idx;
  if (!locked && landCarryObj == idx && landCarryName == o.name && landCarryFrame >= fc - 1) {
    cameraTranslate[0] -= (o.data.position.x - landCarryLast.x) + (o.localOffset.x - landCarryLastOff.x);
    cameraTranslate[1] -= (o.data.position.y - landCarryLast.y) + (o.localOffset.y - landCarryLastOff.y);
    cameraTranslate[2] -= (o.data.position.z - landCarryLast.z) + (o.localOffset.z - landCarryLastOff.z);
  }
  landCarryObj = idx; landCarryName = o.name; landCarryFrame = fc;
  landCarryLast = o.data.position; landCarryLastOff = o.localOffset;
  double R9[9];
  EulerDegToMat3d(o.renderedObject.rotationDeg, R9);
  dvec3 ax; double ang = 0.0;
  if (LandSpinStep(o, idx, R9, ax, ang) && (exploring() || !paused || playheadMoved || timeJump)) {      // (paused in the editor, it was turned by hand)
    const double exag  = (double)activeSizeExag();
    const double mToAU = exag / (units::kKmPerAU * 1000.0);
    const dvec3 c = CameraRelative(o.renderedObject.coordinates, o.renderedObject.localOffset);
    const dvec3 P{ -c.x, -c.y, -c.z };
    const double sh = CoShare((std::sqrt(Dot(P, P)) - (double)o.renderRadius() * exag) / mToAU,
                              (double)o.renderRadius() * units::kKmPerAU * 1000.0);
    if (sh > 0.0) {
      const dvec3 P2 = RotAxis(P, ax, sh * ang);
      cameraTranslate[0] -= P2.x - P.x; cameraTranslate[1] -= P2.y - P.y; cameraTranslate[2] -= P2.z - P.z;
      double m[9];
      for (int rr = 0; rr < 3; ++rr) {
        const dvec3 a = RotAxis(dvec3{ gViewRotD[rr * 3], gViewRotD[rr * 3 + 1], gViewRotD[rr * 3 + 2] }, ax, sh * ang);
        m[rr * 3] = a.x; m[rr * 3 + 1] = a.y; m[rr * 3 + 2] = a.z;
      }
      SetCameraMatrixD(m);
    }
  }
  invalidateZoomAnchor();
  // the ground's place in the picture, for the camera and the world as they now are
  if (landFreeLive && gSite.Ready()) UpdateLandApproach(o, idx, true);
  LandFreeNoteCam();
}

// Everything was just put to another moment of the recording: the camera goes
// along at once. Left for the next frame, the world would already be thousands
// of kilometres off when that frame asks what the camera is low over.
void Renderer::CarryCameraOverJump(std::vector<PhysicsObject>& physicsObjects, std::vector<std::unique_ptr<CloudObject>>& clouds) {
  for (auto& o : physicsObjects) if (!o.inertSlot()) o.poseSpin();
  const bool keyed = frameCamKeyed;
  frameCamKeyed = false; timeJump = true;
  ApplyExploreLock(physicsObjects, clouds);
  LandFreeCarry(physicsObjects);
  frameCamKeyed = keyed; timeJump = false;
}

double Renderer::GroundShare(const PhysicsObject& o, const dvec3& d) const {
  if (o.shaderType != ObjectType::Planet && o.shaderType != ObjectType::SmallBody) return 0.0;
  const double exag = (double)activeSizeExag(), auToM = units::kKmPerAU * 1000.0;
  return CoShare((std::sqrt(Dot(d, d)) - (double)o.renderRadius() * exag) * auToM / exag, (double)o.renderRadius() * auToM);
}

// How a world has turned since it was last asked about: the axis and the
// angle, false when it has not.
bool Renderer::LandSpinStep(const PhysicsObject& o, int idx, const double R[9], dvec3& axis, double& angle) {
  bool ok = false;
  const int fc = ImGui::GetFrameCount();
  const bool next = landSpinFrame >= fc - 1;
  landSpinFrame = fc;
  if (idx == landSpinPrevObj && next) {
    double D[9];
    for (int r = 0; r < 3; ++r) for (int c = 0; c < 3; ++c)      // D = R * prev^T
      D[r * 3 + c] = R[r * 3] * landSpinPrev[c * 3] + R[r * 3 + 1] * landSpinPrev[c * 3 + 1] + R[r * 3 + 2] * landSpinPrev[c * 3 + 2];
    const dvec3 v{ 0.5 * (D[7] - D[5]), 0.5 * (D[2] - D[6]), 0.5 * (D[3] - D[1]) };
    const double sn = std::sqrt(Dot(v, v));
    const double an = std::atan2(sn, 0.5 * (D[0] + D[4] + D[8] - 1.0));
    if (sn > 1e-14) { axis = dvec3{ v.x / sn, v.y / sn, v.z / sn }; angle = an; ok = true; }
    // Only turned about its pole: by as much as it did, whole turns counted, so
    // a jump along the timeline undoes exactly what playing there added up to.
    const dvec3 pole{ R[1], R[4], R[7] }, was{ landSpinPrev[1], landSpinPrev[4], landSpinPrev[7] };
    const dvec3 dp{ pole.x - was.x, pole.y - was.y, pole.z - was.z };
    if (o.rotationPeriodH != 0.0f && o.spinRad != landSpinPrevRad && Dot(dp, dp) < 1e-11) { axis = pole; angle = o.spinRad - landSpinPrevRad; ok = true; }
  }
  landSpinPrevRad = o.spinRad;
  landSpinPrevObj = idx;
  std::memcpy(landSpinPrev, R, sizeof(landSpinPrev));
  return ok;
}

// The free flight's numbers are for one camera. Another pass with another
// camera (a recording camera in the editor) is not drawn the ground from them.
void Renderer::LandFreeNoteCam() {
  for (int i = 0; i < 3; ++i) landFreeCamT[i] = cameraTranslate[i] - gCamAnchor[i];
  std::memcpy(landFreeCamM, camMatrix, sizeof(landFreeCamM));
}
bool Renderer::LandPassIsFree() const {
  for (int i = 0; i < 3; ++i) {
    const double v = cameraTranslate[i] - gCamAnchor[i];
    if (std::fabs(v - landFreeCamT[i]) > 1e-12 + 1e-13 * std::fabs(v)) return false;
  }
  for (int i = 0; i < 9; ++i) if (std::fabs(camMatrix[i] - landFreeCamM[i]) > 1e-6f) return false;
  return true;
}
// Is this body left out of the picture because the ground view has replaced it?
// Only in a pass that draws the ground: the editor's own viewport does not.
bool Renderer::LandHides(const RenderedObject& ro) const {
  if (&ro != landApproachHide) return false;
  return landDescentActive || landAscentActive || (LandPassIsFree() && (exploring() || realisticRasterView));
}

// Flown up out of the ground view, or past the edge of its ground: the camera
// stays where it is and flight in space has it again, with the ground still in
// the picture and going out by height.
void Renderer::LandFreeLeave(std::vector<PhysicsObject>& physicsObjects) {
  if (!landed || landObj < 0 || landObj >= (int)physicsObjects.size()) return;
  const int idx = landObj;
  PhysicsObject& o = physicsObjects[(size_t)idx];
  const float z0 = zoom;
  LeaveLanding(physicsObjects, true, true);
  zoom = z0;
  landPreIn = gSite.Inputs();
  landPreValid = true; landPreObj = idx; landPreName = o.name; landPreSeenAt = ImGui::GetTime();
  landFreeObj = idx; landFreeOwns = true; landFreeIn = 1.0; landWarm = 0;
  landFlying = false; landRoll = 0.0f;
  UpdateLandApproach(o, idx, true);
  landFreeHeightM = std::max(landFreeEyeM - landEyeM, 0.0);
  invalidateZoomAnchor();
  rtDirty = true;
}

// Fly down to it first. Leaving later comes back to where this began.
void Renderer::StartLandDescent(std::vector<PhysicsObject>& physicsObjects, int idx, const dvec3& dir) {
  PhysicsObject& o = physicsObjects[(size_t)idx];
  { const dvec3 r = CameraRelative(o.renderedObject.coordinates, o.renderedObject.localOffset); landSavedTranslate[0] = r.x; landSavedTranslate[1] = r.y; landSavedTranslate[2] = r.z; }
  std::memcpy(landSavedMatrix, camMatrix, sizeof(camMatrix));
  landSavedZoom = zoom;
  EulerDegToMat3d(o.renderedObject.rotationDeg, landSpinRef);
  double R[9];
  EulerDegToMat3d(o.renderedObject.rotationDeg, R);
  const dvec3 c = CameraRelative(o.renderedObject.coordinates, o.renderedObject.localOffset);
  const double r = (double)o.renderRadius() * (double)activeSizeExag();
  const dvec3 from{ -c.x, -c.y, -c.z };
  landDescentSpot = Norm(MulT(R, dir));
  landDescentFrom = Norm(from);
  landDescentH0   = std::max(std::sqrt(Dot(from, from)) - r, r * 1e-9);
  landDescentT    = 0.0;
  landDescentSkip = false;
  landDescentWall = 0.0;
  std::memcpy(landDescentRot0, camMatrix, sizeof(camMatrix));
  landDescentZoom0 = zoom;
  landDescentObj = idx; landDescentName = o.name;
  landDescentActive = true;
  // What was built ahead is used only if it is this spot.
  if (landPreValid) {
    const dvec3 x = Cross(landDescentSpot, landPreIn.p0);
    if (landPreObj != idx || landPreName != o.name || Dot(x, x) > 1e-8 || Dot(landDescentSpot, landPreIn.p0) < 0.0) landPreValid = false;
  }
  if (!landPreValid) {
    landPreValid = PrepareLanding(physicsObjects, idx, dir, landPreIn);
    landPreObj = idx; landPreName = o.name;
  }
  if (landPreValid) {
    gSite.Begin(landPreIn);
    landP0 = landPreIn.p0; landE = landPreIn.east; landN = landPreIn.north;     // the site's frame, for drawing it on the way
    landHasAir = landPreIn.hasAir;
  }
  landDatumReady = false;
  landDescentH1 = 40.0 * (double)activeSizeExag() / (units::kKmPerAU * 1000.0);
  landBuildMs = 0.0;
  landMarkCount = 0;
  invalidateZoomAnchor();
}

// Harness: put the camera that many radii above a body's sunlit side, looking at it.
void Renderer::HarnessParkAt(std::vector<PhysicsObject>& physicsObjects, const std::string& name, double radii) {
  for (PhysicsObject& o : physicsObjects) {
    if (o.name != name) continue;
    const RenderedObject& ro = o.renderedObject;
    dvec3 n{0, 0, 1};
    double best = 1e300;
    for (const PhysicsObject& st : physicsObjects) {
      if (st.shaderType != ObjectType::Star || st.inertSlot()) continue;
      const dvec3 v{ st.renderedObject.coordinates.x - ro.coordinates.x, st.renderedObject.coordinates.y - ro.coordinates.y, st.renderedObject.coordinates.z - ro.coordinates.z };
      const double d2 = Dot(v, v);
      if (d2 > 0.0 && d2 < best) { best = d2; n = Norm(v); }
    }
    double d = (double)o.renderRadius() * (double)activeSizeExag() * radii;
    // LAND_HOVER_AT=lat,lon,km: over that place of the body, that high, looking straight down
    if (const char* e = std::getenv("LAND_HOVER_AT")) {
      double lat = 0, lon = 0, km = 100;
      if (std::sscanf(e, "%lf,%lf,%lf", &lat, &lon, &km) == 3) {
        const double la = lat * M_PI / 180.0, a = (180.0 - lon) * M_PI / 180.0;
        double R9[9];
        EulerDegToMat3d(o.renderedObject.rotationDeg, R9);
        n = Norm(Mul(R9, dvec3{ std::cos(la) * std::cos(a), std::sin(la), std::cos(la) * std::sin(a) }));
        const double rKm = (double)o.renderRadius() * units::kKmPerAU;
        d = (double)o.renderRadius() * (double)activeSizeExag() * (1.0 + km / rKm);
      }
    }
    cameraTranslate[0] = -((ro.coordinates.x - gCamAnchor[0]) + ro.localOffset.x + n.x * d);
    cameraTranslate[1] = -((ro.coordinates.y - gCamAnchor[1]) + ro.localOffset.y + n.y * d);
    cameraTranslate[2] = -((ro.coordinates.z - gCamAnchor[2]) + ro.localOffset.z + n.z * d);
    dvec3 right = Cross(std::fabs(n.y) < 0.9 ? dvec3{0, 1, 0} : dvec3{1, 0, 0}, n);
    right = Norm(right);
    dvec3 up = Cross(n, right);
    dvec3 back = n;
    // LAND_HOVER_TILT=<deg>: the view lifted that far from straight down
    if (const char* t = std::getenv("LAND_HOVER_TILT")) {
      const double a = std::atof(t) * M_PI / 180.0, ca = std::cos(a), sa = std::sin(a);
      const dvec3 u2{ up.x * ca + n.x * sa, up.y * ca + n.y * sa, up.z * ca + n.z * sa };
      back = dvec3{ n.x * ca - up.x * sa, n.y * ca - up.y * sa, n.z * ca - up.z * sa };
      up = u2;
    }
    const double m[9] = { right.x, right.y, right.z, up.x, up.y, up.z, back.x, back.y, back.z };
    SetCameraMatrixD(m);
    if (const char* z = std::getenv("LAND_HOVER_FOV")) zoom = std::clamp((float)std::atof(z), 1.0f, 120.0f);
    invalidateZoomAnchor();
    return;
  }
}

void Renderer::StartLandAscent(std::vector<PhysicsObject>& physicsObjects) {
  if (!landed || landObj < 0 || landObj >= (int)physicsObjects.size()) { LeaveLanding(physicsObjects); return; }
  const int idx = landObj;
  const PhysicsObject& o = physicsObjects[(size_t)idx];
  const double r = (double)o.renderRadius() * (double)activeSizeExag();
  const dvec3 c = CameraRelative(o.renderedObject.coordinates, o.renderedObject.localOffset);
  const dvec3 from{ -c.x, -c.y, -c.z };
  const dvec3 to{ -landSavedTranslate[0], -landSavedTranslate[1], -landSavedTranslate[2] };
  const double lf = std::sqrt(Dot(from, from)), lt = std::sqrt(Dot(to, to));
  if (!(lf > 0.0) || !(lt > r)) { LeaveLanding(physicsObjects); return; }       // nowhere sensible to go back to
  landAscentN0 = Norm(from); landAscentN1 = Norm(to);
  landAscentH0 = std::max(lf - r, r * 1e-9); landAscentH1 = std::max(lt - r, r * 1e-9);
  std::memcpy(landAscentRot0, camMatrix, sizeof(camMatrix));
  std::memcpy(landAscentRot1, landSavedMatrix, sizeof(landSavedMatrix));
  landAscentZoom0 = zoom; landAscentZoom1 = landSavedZoom;
  landAscentObj = idx; landAscentName = o.name; landAscentT = 0.0;
  LeaveLanding(physicsObjects, true, true);      // from where you stand; the ground stays in the picture on the way up
  zoom = landAscentZoom0;
  landAscentActive = true;
  invalidateZoomAnchor();
}

void Renderer::StepLandAscent(std::vector<PhysicsObject>& physicsObjects) {
  if (landAscentObj < 0 || landAscentObj >= (int)physicsObjects.size() ||
      physicsObjects[(size_t)landAscentObj].name != landAscentName || !exploreFlying()) { landAscentActive = false; return; }
  const PhysicsObject& o = physicsObjects[(size_t)landAscentObj];
  const double dtS = (double)std::clamp(ImGui::GetIO().DeltaTime, 0.0f, 0.1f);
  const double r = (double)o.renderRadius() * (double)activeSizeExag();
  // The way down, backwards: up through the height where the globe takes over
  // again, then across to where you came from.
  landAscentT = std::min(landAscentT + 2.0 * dtS / std::max((double)travelSeconds * 1.25, 4.5), 2.0);
  auto ease = [](double x) { return x * x * x * (x * (6.0 * x - 15.0) + 10.0); };
  const double t = 0.5 * landAscentT;          // one move, ground to where you came from
  const double e = ease(t);
  const double h = std::exp(std::log(landAscentH0) + (std::log(std::max(landAscentH1, landAscentH0)) - std::log(landAscentH0)) * e);
  // straight up first, then across
  double u = std::clamp((t - 0.6) / 0.4, 0.0, 1.0);
  u = u * u * (3.0 - 2.0 * u);
  const double cosw = std::clamp(Dot(landAscentN0, landAscentN1), -1.0, 1.0), w = std::acos(cosw);
  dvec3 n = (u < 0.5) ? landAscentN0 : landAscentN1;
  if (w > 1e-6 && w < 3.14) {
    const double sw = std::sin(w), a = std::sin((1.0 - u) * w) / sw, b = std::sin(u * w) / sw;
    n = Norm(dvec3{ landAscentN0.x * a + landAscentN1.x * b, landAscentN0.y * a + landAscentN1.y * b, landAscentN0.z * a + landAscentN1.z * b });
  }
  const dvec3& C = o.renderedObject.coordinates;
  const dvec3& Lo = o.renderedObject.localOffset;
  const double d = r + h;
  cameraTranslate[0] = -((C.x - gCamAnchor[0]) + Lo.x + n.x * d);
  cameraTranslate[1] = -((C.y - gCamAnchor[1]) + Lo.y + n.y * d);
  cameraTranslate[2] = -((C.z - gCamAnchor[2]) + Lo.z + n.z * d);

  double v = std::clamp(t / 0.14, 0.0, 1.0);               // the way down, backwards: turn to the old view first, then watch the ground fall away
  v = v * v * (3.0 - 2.0 * v);
  double m[9];
  for (int i = 0; i < 9; ++i) m[i] = (double)landAscentRot0[i] * (1.0 - v) + (double)landAscentRot1[i] * v;
  dvec3 back = Norm(dvec3{ m[6], m[7], m[8] });
  dvec3 right{ m[0], m[1], m[2] };
  const double rb = Dot(right, back);
  right = Norm(dvec3{ right.x - back.x * rb, right.y - back.y * rb, right.z - back.z * rb });
  const dvec3 upv = Cross(back, right);
  const double mo[9] = { right.x, right.y, right.z, upv.x, upv.y, upv.z, back.x, back.y, back.z };
  SetCameraMatrixD(mo);
  zoom = (float)std::exp(std::log((double)landAscentZoom0) + (std::log((double)landAscentZoom1) - std::log((double)landAscentZoom0)) * e);
  UpdateLandApproach(physicsObjects[(size_t)landAscentObj], landAscentObj);
  rtDirty = true;
  if (landAscentT >= 2.0) { landAscentActive = false; SetCameraMatrix(landAscentRot1); zoom = landAscentZoom1; invalidateZoomAnchor(); }
}

// One frame of the way down: the camera swings over the spot while its height
// above the ground shrinks by a constant factor a second, turns to face the
// horizon, and at the bottom the ground takes over.
void Renderer::StepLandDescent(std::vector<PhysicsObject>& physicsObjects) {
  if (landDescentObj < 0 || landDescentObj >= (int)physicsObjects.size() ||
      physicsObjects[(size_t)landDescentObj].name != landDescentName ||
      !CanLand(physicsObjects[(size_t)landDescentObj]) || !exploreFlying()) {
    std::cerr << "[land] descent dropped: obj " << landDescentObj << " exploring " << exploring() << " menu " << exploreMenuOpen
              << " search " << exploreSearchOpen << " quit " << showQuitDialog << " launch " << LaunchBusy() << "\n";
    landDescentActive = false; return; }
  PhysicsObject& o = physicsObjects[(size_t)landDescentObj];
  const double dtS = (double)std::clamp(ImGui::GetIO().DeltaTime, 0.0f, 0.1f);
  landPreSeenAt = ImGui::GetTime();          // steering out of the flight keeps what is built so far
  // A build that was lost on the way starts again; one that cannot start does not hold the landing up.
  if (landPreValid && !gSite.Ready() && !gSite.Building() && !gSite.Begin(landPreIn)) landPreValid = false;
  if (landPreValid && !gSite.Ready()) {
    // You stay where you are until the ground is built, so the build can have
    // most of each frame: large slices cost less in total than small ones.
    static const double fixedMs = std::getenv("LAND_STEP_MS") ? std::atof(std::getenv("LAND_STEP_MS")) : 120.0;
    const double t0 = glfwGetTime();
    gSite.Step(fixedMs);
    if (gSite.Ready()) landWarm = 4;
    char buf[64];
    std::snprintf(buf, sizeof(buf), "Preparing the ground  %d%%", (int)(gSite.Progress() * 100.0f));
    landMessage = buf; landMessageAt = ImGui::GetTime() - 0.3;
    landBuildMs = (glfwGetTime() - t0) * 1000.0;
    if (std::getenv("LAND_STEP_LOG")) {
      static double first = 0.0, sum = 0.0; static int n = 0; static bool was = false;
      if (!was || n == 0) first = t0;
      was = true; sum += landBuildMs; ++n;
      if (n % 20 == 0 || gSite.Ready())
        std::cerr << "[landstep] steps " << n << " wall " << glfwGetTime() - first << " s, in build " << sum / 1000.0 << " s, last " << landBuildMs
                  << " ms, dt " << dtS * 1000.0 << " ms, progress " << gSite.Progress() << " t " << landDescentT << "\n";
      if (gSite.Ready()) { n = 0; sum = 0.0; }
    }
  } else landBuildMs = 0.0;
  const double exag = (double)activeSizeExag();
  const double mToAU0 = exag / (units::kKmPerAU * 1000.0);
  const double r  = (double)o.renderRadius() * exag;
  const bool siteReady = (!landPreValid || gSite.Ready()) && landWarm == 0;
  // The flight ends standing on the real ground, once that is known.
  if (landPreValid && gSite.Ready()) {
    if (!landDatumReady) ComputeLandDatum();
    landDescentH1 = std::max((double)gSite.Height(0.0, 0.0) + landEyeM - landDatumM, 1.0) * mToAU0;
  }
  // The flight starts once the ground is built, and is one move from where you are to the ground.
  const double total = std::max((double)travelSeconds * 1.25, 4.5);
  if (siteReady) landDescentT = landDescentSkip ? 2.0 : std::min(landDescentT + 2.0 * dtS / total, 2.0);
  auto ease = [](double x) { return x * x * x * (x * (6.0 * x - 15.0) + 10.0); };
  const double t = 0.5 * landDescentT;         // one move, start to ground
  const double e = ease(t);
  double R[9];
  EulerDegToMat3d(o.renderedObject.rotationDeg, R);
  const dvec3 up = Norm(Mul(R, landDescentSpot));
  const double h1 = std::min(landDescentH1, landDescentH0);
  const double h  = std::exp(std::log(landDescentH0) + (std::log(h1) - std::log(landDescentH0)) * e);
  // over the spot before the height where the ground view comes in
  double u = std::min(t / 0.4, 1.0);
  u = u * u * (3.0 - 2.0 * u);
  const double cosw = std::clamp(Dot(landDescentFrom, up), -1.0, 1.0), w = std::acos(cosw);
  dvec3 n = up;
  if (w > 1e-6 && w < 3.14) {
    const double sw = std::sin(w), a = std::sin((1.0 - u) * w) / sw, b = std::sin(u * w) / sw;
    n = Norm(dvec3{ landDescentFrom.x * a + up.x * b, landDescentFrom.y * a + up.y * b, landDescentFrom.z * a + up.z * b });
  }
  const dvec3& C = o.renderedObject.coordinates;
  const dvec3& Lo = o.renderedObject.localOffset;
  const double d = r + h;
  cameraTranslate[0] = -((C.x - gCamAnchor[0]) + Lo.x + n.x * d);
  cameraTranslate[1] = -((C.y - gCamAnchor[1]) + Lo.y + n.y * d);
  cameraTranslate[2] = -((C.z - gCamAnchor[2]) + Lo.z + n.z * d);

  // The view LandOn will start with: level, facing north.
  dvec3 el = Cross(dvec3{0, 1, 0}, landDescentSpot);
  if (Dot(el, el) < 1e-10) el = dvec3{1, 0, 0};
  el = Norm(el);
  const dvec3 east = Mul(R, el), north = Mul(R, Norm(Cross(landDescentSpot, el)));
  const dvec3 south{ -north.x, -north.y, -north.z };
  const double cp = std::cos(-0.04), sp = std::sin(-0.04);
  const double to[9] = { east.x, east.y, east.z,
                         up.x * cp + south.x * sp, up.y * cp + south.y * sp, up.z * cp + south.z * sp,
                         -up.x * sp + south.x * cp, -up.y * sp + south.y * cp, -up.z * sp + south.z * cp };
  // Keep looking at the ground coming up, then lift the eyes to the horizon.
  // Keep looking where you were looking; turn to the horizon only as you arrive.
  double v = std::clamp((t - 0.86) / 0.14, 0.0, 1.0);
  v = v * v * (3.0 - 2.0 * v);
  double m[9];
  for (int i = 0; i < 9; ++i) m[i] = (double)landDescentRot0[i] * (1.0 - v) + to[i] * v;
  dvec3 back = Norm(dvec3{ m[6], m[7], m[8] });
  dvec3 right{ m[0], m[1], m[2] };
  const double rb = Dot(right, back);
  right = Norm(dvec3{ right.x - back.x * rb, right.y - back.y * rb, right.z - back.z * rb });
  const dvec3 upv = Cross(back, right);
  const double mo[9] = { right.x, right.y, right.z, upv.x, upv.y, upv.z, back.x, back.y, back.z };
  SetCameraMatrixD(mo);
  const float toZoom = (landDescentZoom0 < 20.0f || landDescentZoom0 > 90.0f) ? 60.0f : landDescentZoom0;
  zoom = (float)std::exp(std::log((double)landDescentZoom0) + (std::log((double)toZoom) - std::log((double)landDescentZoom0)) * e);
  rtDirty = true;

  if (landPreValid) UpdateLandApproach(o, landDescentObj);
  if (landDescentT >= 2.0 && siteReady) {
    landDescentActive = false;
    LandOn(physicsObjects, landDescentObj, up, true);
  }
}

// Walk, then put the space camera where the walker stands.
void Renderer::StepLanding(std::vector<PhysicsObject>& physicsObjects) {
  if (!landed) LandFreeNoteCam();          // the lock on a moving world has just moved the camera with it
  if (!landed || landObj < 0 || landObj >= (int)physicsObjects.size()) return;
  PhysicsObject& o = physicsObjects[(size_t)landObj];
  // The world under you is coming apart: you stay on the ground until the
  // shock running out from where it was struck reaches you, then you are
  // thrown off it, into space where you were.
  // A planet coming apart has no ground: you are thrown back to where you came down from.
  if (InPieces(o.renderedObject)) { LeaveLanding(physicsObjects, false, false); return; }
  o.renderedObject.landedHide = !std::getenv("LAND_NODRAW");
  ImGuiIO& io = ImGui::GetIO();
  const float dt = std::clamp(io.DeltaTime, 0.0f, 0.1f);
  bool leaveFree = false;
  // The ground follows a flying camera, and ground stood on gets its detail.
  if (FreeOn() && !landHeadless) {
    const double Rm = gSite.Inputs().radiusM;
    const dvec3 sub = Norm(dvec3{ landP0.x + (landE.x * landPos[0] - landN.x * landPos[2]) / Rm,
                                  landP0.y + (landE.y * landPos[0] - landN.y * landPos[2]) / Rm,
                                  landP0.z + (landE.z * landPos[0] - landN.z * landPos[2]) / Rm });
    const double lim0 = gSite.WalkLimit();
    const double eye = landPos[1] - (double)gSite.Height(std::clamp(landPos[0], -lim0, lim0), std::clamp(landPos[2], -lim0, lim0));
    LandFollow(physicsObjects, landObj, sub, std::max(eye, 0.0), true, landFlying || landFlyCheck);
    if (!landFlying && !gSite.Inputs().quick) gSite.MarkUsed();
  }
  const double topM = FreeLoM(gSite.Inputs().radiusM);      // the top of the ground view, above the ground under you
  // In the air the view is as free as in space, all the way down. Space and
  // Shift go straight up and down near the ground, and by the view's own up by
  // the top: how much of that there is at this height.
  float freeW = 0.0f;
  if (landFlying && FreeOn()) {
    freeW = std::clamp(((float)(landPos[1] - (double)gSite.Height(landPos[0], landPos[2])) / (float)topM - 0.1f) / 0.8f, 0.0f, 1.0f);
    freeW = freeW * freeW * (3.0f - 2.0f * freeW);
  }

  if (exploreFlying() && !io.WantTextInput) {
    if (flightCaptured) {
      double x, y;
      glfwGetCursorPos(window, &x, &y);
      const double dx = x - flightLastX, dy = y - flightLastY;
      flightLastX = x; flightLastY = y;
      // Standing, the mouse turns the heading and the tilt. In the air it turns
      // the view about its own axes, as in space and at space's pace.
      const float sens = 0.0026f * std::clamp(zoom / 60.0f, 1e-7f, 1.5f);
      aimLookX += dx * sens; aimLookY += dy * sens;
      if (!landFlying) {
        landYaw   += (float)dx * sens;
        landPitch -= (float)dy * sens;
      } else if (dx != 0.0 || dy != 0.0) {
        const float sensS = 0.0035f * std::clamp(zoom / 45.0f, 0.00001f / 45.0f, 1.5f);
        const float dyaw = (float)dx * sensS, dpitch = (float)dy * sensS;
        const float cyd = std::cos(dyaw), syd = std::sin(dyaw), cpd = std::cos(dpitch), spd = std::sin(dpitch);
        // D = Rx(dpitch) * Ry(dyaw), as Renderer::rotateCamera builds it
        const float D[9] = { cyd, syd * spd, syd * cpd,   0.0f, cpd, -spd,   -syd, cyd * spd, cyd * cpd };
        float M[9], N[9];
        LandingView(M);
        for (int r = 0; r < 3; ++r) for (int c = 0; c < 3; ++c)
          N[r * 3 + c] = D[r * 3] * M[c] + D[r * 3 + 1] * M[3 + c] + D[r * 3 + 2] * M[6 + c];
        ViewToAngles(N, landYaw, landPitch, landRoll);
      }
    }
    if (landFlying) {                // and tilts sideways as in space ( , and . )
      const float rs = cameraRotationSpeed * dt * 60.0f;
      if (glfwGetKey(window, GLFW_KEY_COMMA)  == GLFW_PRESS) landRoll += rs;
      if (glfwGetKey(window, GLFW_KEY_PERIOD) == GLFW_PRESS) landRoll -= rs;
    } else {
      // On the ground you stand upright: a sideways tilt brought down levels out.
      landPitch = std::clamp(landPitch, -1.56f, 1.56f);
      if (landRoll != 0.0f) {
        landRoll = std::remainder(landRoll, 6.2831853f) * std::exp(-dt * 4.0f);
        if (std::fabs(landRoll) < 1e-4f) landRoll = 0.0f;
      }
    }
    double fwd = 0.0, side = 0.0;
    if (glfwGetKey(window, GLFW_KEY_W) == GLFW_PRESS) fwd  += 1.0;
    if (glfwGetKey(window, GLFW_KEY_S) == GLFW_PRESS) fwd  -= 1.0;
    if (glfwGetKey(window, GLFW_KEY_D) == GLFW_PRESS) side += 1.0;
    if (glfwGetKey(window, GLFW_KEY_A) == GLFW_PRESS) side -= 1.0;
    const bool keyUp   = glfwGetKey(window, GLFW_KEY_SPACE) == GLFW_PRESS;
    const bool keyDown = glfwGetKey(window, GLFW_KEY_LEFT_SHIFT) == GLFW_PRESS;
    const bool keyFast = glfwGetKey(window, GLFW_KEY_LEFT_CONTROL) == GLFW_PRESS;
    const double cy = std::cos((double)landYaw), sy = std::sin((double)landYaw);
    const double feet0 = (double)gSite.Height(landPos[0], landPos[2]) + landEyeM;
    // A landing put back from memory (the editor and back, a trip back):
    // standing or flying, by where it was left.
    if (landFlyCheck) { landFlyCheck = false; landFlying = landPos[1] > feet0 + 0.5; }
    // Space lifts off. In the air the keys are the ones flight in space has:
    // W and S go where you look, Space up, Shift down.
    if (!landFlying && keyUp) landFlying = true;
    if (!landFlying) {
      double speed = 6.0;                                                   // a walk
      if (keyDown) speed = 36.0;
      if (keyFast) speed = 240.0;
      landPos[0] += (sy * fwd + cy * side) * speed * dt;
      landPos[2] += (-cy * fwd + sy * side) * speed * dt;
    } else {
      // As in space, the speed goes by how far the nearest ground is: a walk
      // just above it, kilometres a second from kilometres up.
      const double h = std::max(landPos[1] - feet0, 0.0);
      double speed = LandFlySpeed(h);
      if (keyFast) speed *= (double)kFlyBoost;
      if (FreeOn() && !landHeadless) speed = std::max(speed * gFollow.slow, std::min(speed, 2.0));
      const double cp = std::cos((double)landPitch), sp = std::sin((double)landPitch);
      const double vert = (keyUp ? 1.0 : 0.0) - (keyDown ? 1.0 : 0.0);
      // Space and Shift: straight up and down near the ground, and the
      // view's own up and down by the top, where flight in space takes over
      // and has them so.
      const double wv = (double)freeW;
      float lv[9];
      LandingView(lv);
      double ax = (double)lv[3] * wv, ay = 1.0 - wv + (double)lv[4] * wv, az = (double)lv[5] * wv;
      const double al = std::sqrt(ax * ax + ay * ay + az * az);
      if (al > 1e-6) { ax /= al; ay /= al; az /= al; } else { ax = 0.0; ay = 1.0; az = 0.0; }
      const double dy = (sp * fwd + ay * vert) * speed * dt;
      landPos[0] += (sy * cp * fwd + cy * side + ax * vert) * speed * dt;
      landPos[2] += (-cy * cp * fwd + sy * side + az * vert) * speed * dt;
      landPos[1] += dy;
      // The top of the ground view, and the edge of its ground: flight in
      // space takes over from there (LandFreeLeave, once the camera is set).
      if (FreeOn()) {
        const double wl = gSite.WalkLimit();
        if (std::fabs(landPos[0]) > wl || std::fabs(landPos[2]) > wl) leaveFree = true;
      } else {
        const double top = landDatumM + 0.003 * gSite.Inputs().radiusM;
        if (landPos[1] > top) landPos[1] = top;
      }
      // The ground stops you. Coming down onto it is standing on it again;
      // ground that only rises under a level flight is flown over.
      const double feet = (double)gSite.Height(std::clamp(landPos[0], -gSite.WalkLimit(), gSite.WalkLimit()),
                                               std::clamp(landPos[2], -gSite.WalkLimit(), gSite.WalkLimit())) + landEyeM;
      if (FreeOn() && !landHeadless && gFollow.floorM > 0.0 && gSite.Inputs().quick)
        landPos[1] = std::max(landPos[1], feet - landEyeM + gFollow.floorM);       // its detail is still loading
      if (landPos[1] <= feet) {
        landPos[1] = feet;
        if (dy < 0.0 && !keyUp) landFlying = false;
      }
      if (FreeOn() && landFlying && landPos[1] - (feet - landEyeM) > topM) leaveFree = true;
    }
    const double lim = gSite.WalkLimit();
    landPos[0] = std::clamp(landPos[0], -lim, lim);
    landPos[2] = std::clamp(landPos[2], -lim, lim);
    if (std::abs(zoomScrollAccum) > 1e-4) {
      zoom = std::clamp(zoom * (float)std::exp(-zoomScrollAccum * 0.08), 0.00001f, 120.0f);
      zoomScrollAccum = 0.0;
    }
  }
  // The world turns. Standing on it you go round with it; flying, less of
  // that the higher you are (CoShare), so the ground begins to slide under
  // you well below the height space flight takes over at, where it has the
  // same share. The camera here is fixed to the ground, so the rest is taken off.
  {
    double R9[9];
    EulerDegToMat3d(o.renderedObject.rotationDeg, R9);
    dvec3 ax; double ang = 0.0;
    if (LandSpinStep(o, landObj, R9, ax, ang) && landFlying && FreeOn() && !landHeadless) {
      const double Rm = gSite.Inputs().radiusM;
      const double sh = CoShare(landPos[1] - landDatumM, Rm);
      if (sh < 1.0) {
        dvec3 up, east, south;
        LandingAxes(o, up, east, south);
        const dvec3 as{ Dot(ax, east), Dot(ax, up), Dot(ax, south) };
        const double back = -(1.0 - sh) * ang;
        const dvec3 Q = RotAxis(dvec3{ landPos[0], Rm + std::max(landPos[1] - landDatumM, 1.0), landPos[2] }, as, back);
        landPos[0] = Q.x; landPos[2] = Q.z; landPos[1] = Q.y - Rm + landDatumM;
        float M[9], N[9];
        LandingView(M);
        for (int rr = 0; rr < 3; ++rr) {
          const dvec3 a = RotAxis(dvec3{ M[rr * 3], M[rr * 3 + 1], M[rr * 3 + 2] }, as, back);
          N[rr * 3] = (float)a.x; N[rr * 3 + 1] = (float)a.y; N[rr * 3 + 2] = (float)a.z;
        }
        ViewToAngles(N, landYaw, landPitch, landRoll);
        const double wl = gSite.WalkLimit();
        if (std::fabs(landPos[0]) > wl || std::fabs(landPos[2]) > wl) leaveFree = true;
      }
    }
  }
  // Feet follow the ground; the eye eases to it so small bumps do not jolt.
  // In the air the ground is only a floor.
  const double want = (double)gSite.Height(landPos[0], landPos[2]) + landEyeM;
  if (!landFlying && !landFlyCheck) {
    const double k = landHeadless ? 1.0 : 1.0 - std::exp(-(double)dt * 14.0);
    landPos[1] += (want - landPos[1]) * k;
  } else if (landPos[1] < want) landPos[1] = want;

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
  if (leaveFree && landFlying && !landHeadless) LandFreeLeave(physicsObjects);
}

// Local (east, up, south) -> view, rows right / up / back.
void Renderer::LandingView(float out[9]) const {
  const float cy = std::cos(landYaw), sy = std::sin(landYaw), cp = std::cos(landPitch), sp = std::sin(landPitch);
  float right[3] = { cy, 0.0f, sy };
  const float back[3]  = { -sy * cp, -sp, cy * cp };
  float up[3]    = { back[1] * right[2] - back[2] * right[1], back[2] * right[0] - back[0] * right[2],
                     back[0] * right[1] - back[1] * right[0] };
  if (landRoll != 0.0f) {          // tilted about the line of sight
    const float cr = std::cos(landRoll), sr = std::sin(landRoll);
    for (int i = 0; i < 3; ++i) right[i] = right[i] * cr + up[i] * sr;
    up[0] = back[1] * right[2] - back[2] * right[1]; up[1] = back[2] * right[0] - back[0] * right[2];
    up[2] = back[0] * right[1] - back[1] * right[0];
  }
  for (int i = 0; i < 3; ++i) { out[i] = right[i]; out[3 + i] = up[i]; out[6 + i] = back[i]; }
}

// How much of a world's air and clouds is the ground view's own sky from where
// the camera is: none from far off, where the globe draws its own, all of it
// from about the height of a low orbit down. The globe's flat cloud layer and
// its shell of air go out by as much (DrawPhysicsObject, DrawAtmosphere).
float Renderer::LandSkyShare(const RenderedObject& ro) const {
  static const bool off = std::getenv("LAND_HIGHSKY") && std::atoi(std::getenv("LAND_HIGHSKY")) == 0;
  if (off || ro.skyBand <= 0.0f || rayTracerView || !realisticRasterView || !FreeOn()) return 0.0f;
  const dvec3 c = CameraRelative(ro.coordinates, ro.localOffset);
  const double r = (double)ro.skyBand, rel = (std::sqrt(Dot(c, c)) - r) / r;
  static const double kHi = 0.25, kLo = 0.10;
  const double t = std::clamp(std::log(kHi / std::max(rel, 1e-9)) / std::log(kHi / kLo), 0.0, 1.0);
  return (float)(t * t * (3.0 - 2.0 * t));
}

void Renderer::DrawLanding(std::vector<PhysicsObject>& physicsObjects) {
  const bool inner = landSkyInner;
  if (!inner) {
    landAeDim = 1.0f;
    landCoverTex = landSkyCoverTex = 0; landCoverFade = 0.0f;
  }
  if (rayTracerView || !realisticRasterView) return;
  const bool approach = !inner && !landed && (landDescentActive || landAscentActive || (landFreeOwns && LandPassIsFree())) && landApproachFade > 0.0f
                     && gSite.Ready() && landApproachObj >= 0 && landApproachObj < (int)physicsObjects.size();
  // A site that has just been built is drawn a few times with nothing of it shown.
  // (Not a site made for free flight: this draws from a camera standing at the site's middle, which from
  // hundreds of kilometres up is four long frames of stones, grass and shadow maps nobody is near.)
  const bool warm = !inner && !landed && !approach && landWarm > 0 && landPreValid && gSite.Ready() && !landFreeOwns;
  // High over a world its air and clouds are drawn here, over the globe.
  int skyObj = -1; float skyShare = 0.0f;
  if (!landed) {
    if (approach) { skyObj = landApproachObj; skyShare = LandSkyShare(physicsObjects[(size_t)landApproachObj].renderedObject); }
    else for (int i = 0; i < (int)physicsObjects.size(); ++i) {
      const float sh = LandSkyShare(physicsObjects[(size_t)i].renderedObject);
      if (sh > skyShare) { skyShare = sh; skyObj = i; }
    }
  }
  const bool skyOnly = !landed && !approach && !warm && skyShare > 0.0f;
  if (!landed && !approach && !warm && !skyOnly) return;
  if (landed && !gSite.Ready()) return;
  if (std::getenv("LAND_NODRAW")) return;      // the planet as space draws it, from the landing point
  const int drawObj = landed ? landObj : warm ? landPreObj : approach ? landApproachObj : skyObj;
  if (drawObj < 0 || drawObj >= (int)physicsObjects.size()) return;
  PhysicsObject& o = physicsObjects[(size_t)drawObj];
  RenderedObject& ro = o.renderedObject;
  if (!warm) NoteLitBodyForExposure(ro);
  const double radiusM = (double)o.renderRadius() * units::kKmPerAU * 1000.0;

  LandFrame f;
  if (warm) {
    f.camSite[1] = (double)gSite.Height(0.0, 0.0) + landEyeM;
    f.fade = 0.0f; f.groundFade = 0.0f;
  } else if (skyOnly) {
    f.skyOnly = true;
    f.fade = skyShare; f.groundFade = 0.0f;
    f.radiusM = radiusM; f.hasAir = o.atmosphereEnabled;
  } else if (approach) {
    for (int i = 0; i < 3; ++i) f.camSite[i] = landApproachCam[i];
    std::memcpy(f.view, landApproachView, sizeof(f.view));
    f.groundFade = landApproachFade;
    f.fade = std::max(landApproachFade, skyShare);
  } else {
    f.camSite[0] = landPos[0]; f.camSite[1] = landPos[1]; f.camSite[2] = landPos[2];
    LandingView(f.view);
  }
  f.fovYRad = zoom * 3.14159265f / 180.0f;
  GLint fbo = 0, vp[4];
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &fbo);
  glGetIntegerv(GL_VIEWPORT, vp);
  f.targetFbo = (unsigned)fbo; f.targetW = std::max(vp[2], 1); f.targetH = std::max(vp[3], 1);
  f.camAltM = (float)std::max(f.camSite[1] - landDatumM, 1.0);
  f.debug = landDebug;
  if (static const char* e = std::getenv("LAND_DEBUG"); e) f.debug = std::atoi(e);

  dvec3 up, east, south;
  if (!skyOnly) LandingAxes(o, up, east, south);
  // The sky's own frame, about the point under the camera: over the globe it
  // has to sit exactly where the globe is. A site's frame is about its own
  // middle, which the camera is rarely over; the sky goes from the one to the
  // other as the ground comes in.
  dvec3 axW[3];
  if (skyOnly || approach) {
    const double mToAU = (double)activeSizeExag() / (units::kKmPerAU * 1000.0);
    const dvec3 pc = CameraRelative(ro.coordinates, ro.localOffset);
    const dvec3 Pw{ -pc.x, -pc.y, -pc.z };
    const double dist = std::sqrt(Dot(Pw, Pw));
    const dvec3 upC = dist > 0.0 ? dvec3{ Pw.x / dist, Pw.y / dist, Pw.z / dist } : dvec3{0, 1, 0};
    const double altTrue = (dist - (double)o.renderRadius() * (double)activeSizeExag()) / mToAU;
    double R9[9];
    EulerDegToMat3d(ro.rotationDeg, R9);
    dvec3 axC[3];
    float w = 1.0f;
    if (skyOnly) {
      dvec3 e = Cross(Mul(R9, dvec3{0, 1, 0}), upC);
      if (Dot(e, e) < 1e-12) e = Cross(Mul(R9, dvec3{1, 0, 0}), upC);
      e = Norm(e);
      axC[0] = e; axC[1] = upC; axC[2] = Cross(e, upC);
      for (int j = 0; j < 3; ++j) axW[j] = axC[j];
      east = axC[0]; up = axC[1]; south = axC[2];
      f.camSite[0] = 0.0; f.camSite[1] = altTrue; f.camSite[2] = 0.0;
      f.camAltM = (float)std::max(altTrue, 1.0);
    } else {
      const dvec3 axS[3] = { east, up, south };
      dvec3 axis = Cross(up, upC);
      const double sl = std::sqrt(Dot(axis, axis)), ang = std::atan2(sl, Dot(up, upC));
      w = 1.0f - landApproachFade;
      for (int j = 0; j < 3; ++j) {
        if (sl > 1e-12) {
          const dvec3 a{ axis.x / sl, axis.y / sl, axis.z / sl };
          axC[j] = RotAxis(axS[j], a, ang);
          axW[j] = RotAxis(axS[j], a, ang * (double)w);
        } else axC[j] = axW[j] = axS[j];
      }
    }
    f.hasSky = true;
    for (int r = 0; r < 3; ++r) for (int j = 0; j < 3; ++j)
      f.skyView[r * 3 + j] = (float)((double)camMatrix[r * 3] * axW[j].x + (double)camMatrix[r * 3 + 1] * axW[j].y + (double)camMatrix[r * 3 + 2] * axW[j].z);
    for (int j = 0; j < 3; ++j) {
      const dvec3 p = MulT(R9, axC[j]);
      f.fr[j][0] = p.x; f.fr[j][1] = p.y; f.fr[j][2] = p.z;
    }
    f.skyAltM = (float)std::max((double)f.camAltM + (altTrue - (double)f.camAltM) * (double)w, 1.0);
    if (skyOnly) std::memcpy(f.view, f.skyView, sizeof(f.view));
  }
  dvec3 sunW{0, 1, 0};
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
      f.sunDir = dl; f.sunCol = rad; sunW = dw;
      // Dusk is dark. Left alone, the exposure lifts a setting sun's light back to noon's.
      if (landHasAir && !std::getenv("LAND_NODIM")) {
        float t = std::clamp((0.22f - dl.y) / 0.45f, 0.0f, 1.0f); t = t * t * (3.0f - 2.0f * t);
        landAeDim = std::exp2(-2.5f * std::pow(t, 1.3f));
        float n = std::clamp((0.08f - dl.y) / 0.36f, 0.0f, 1.0f); n = n * n * (3.0f - 2.0f * n);
        f.dim = std::exp2(-9.0f * n);
        landAeDim += (1.0f - landAeDim) * n * n;      // full night: the exposure the stars get in space
      }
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
  if (f.hasSky) {
    f.skySun = vec3{ (float)Dot(sunW, axW[0]), (float)Dot(sunW, axW[1]), (float)Dot(sunW, axW[2]) };
    // dusk's dimming belongs to the ground view: from space the globe is not dimmed, and neither is its sky
    f.dim = std::pow(f.dim, skyOnly ? 0.0f : landApproachNear);
  }
  f.thickM    = (float)((double)o.atmosphereHeight * radiusM);
  f.falloff   = o.atmosphereFalloff;
  f.intensity = o.atmosphereIntensity;
  f.scatter   = o.atmosphereScatter;
  if (o.cloudsEnabled && o.atmosphereEnabled) {
    f.cloudCover = o.cloudCoverage; f.cloudWhite = o.cloudWhiteness;
    f.cloudDrift = (o.cloudDrift != 0.0f) ? (float)o.cloudPhase : 0.0f;    f.cloudSoft  = o.cloudSoftness;
    f.cloudTint  = skyOnly ? (ro.hasMeanColor() ? ro.meanColor : o.data.color) : gSite.Inputs().planetColor;
    f.cloudGlobe = true;
    f.cloudScale = o.cloudScale; f.cloudBanded = o.cloudBanded; f.cloudTurb = o.cloudTurbulence;
    f.blastN = std::min(ro.blastN, 4);
    for (int i = 0; i < 16; ++i) { f.blastA[i] = ro.blastA[i]; f.blastB[i] = ro.blastB[i]; }
  }
  // Waves, plants and wind run on the world's own time: still while it is
  // paused, backwards when it plays backwards, and faster with the pace of time
  // up to what can still be read (waves four times, the wind a hundred: past
  // that they would only flicker).
  // Moved along the timeline, they go by as much as playing there would have.
  const double scrubbed = paused ? (simClockYears - landClockSeen) * 3.15576e7 / std::max(exploreRate, 1e-9) : 0.0;
  landClockSeen = simClockYears;
  if (!landHeadless && scrubbed != 0.0) {
    auto moved = [](double at, double by, double len) { const double x = std::fmod(at + by, len); return x < 0.0 ? x + len : x; };
    landGroundClock = moved(landGroundClock, scrubbed * std::clamp(exploreRate, 1.0, 4.0), 3600.0);
    landCloudClock  = moved(landCloudClock, scrubbed * std::clamp(exploreRate, 1.0, 100.0), 86400.0);
  }
  if (!landHeadless && !paused) {
    const double dt = (double)std::clamp(ImGui::GetIO().DeltaTime, 0.0f, 0.1f) * (playingForward ? 1.0 : -1.0);
    landGroundClock = std::fmod(landGroundClock + dt * std::clamp(exploreRate, 1.0, 4.0) + 3600.0, 3600.0);
    landCloudClock  = std::fmod(landCloudClock + dt * std::clamp(exploreRate, 1.0, 100.0) + 86400.0, 86400.0);
  }
  f.timeS      = landHeadless ? 0.0f : (float)landGroundClock;
  f.cloudTimeS = landHeadless ? 0.0f : (float)landCloudClock;
  // Moons and planets bright enough to lay a path of light on water: what each
  // sends here is its sunlit face times how much sky it covers.
  {
    struct G { vec3 dir, col; float e; };
    G best[3]; int nb = 0;
    for (int i = 0; i < (int)physicsObjects.size(); ++i) {
      const PhysicsObject& b = physicsObjects[(size_t)i];
      if (i == drawObj || b.inertSlot() || (b.shaderType != ObjectType::Planet && b.shaderType != ObjectType::SmallBody)) continue;
      const RenderedObject& br = b.renderedObject;
      if (br.litPositions.empty() || br.litColors.empty()) continue;
      const dvec3 w = CameraRelative(br.coordinates, br.localOffset);
      const double d2 = std::max(Dot(w, w), 1e-30), rr = (double)b.renderRadius() * (double)activeSizeExag();
      const double cover = rr * rr / d2;                       // solid angle / pi
      if (cover < 1e-9) continue;
      const vec3& lp = br.litPositions[0]; const vec3& lc = br.litColors[0];
      const dvec3 toSun = Norm(dvec3{ lp.x, lp.y, lp.z }), toEye = Norm(dvec3{ -w.x, -w.y, -w.z });
      const double sd2 = std::max((double)lp.x * lp.x + (double)lp.y * lp.y + (double)lp.z * lp.z, 1e-12);
      const double lit = 0.5 * (1.0 + Dot(toSun, toEye));       // how much of the face turned this way is in sunlight
      const vec3 alb = br.hasMeanColor() ? br.meanColor : b.data.color;
      const double k = cover * lit * (2.0 / 3.0) / sd2;
      G g;
      const dvec3 dw = Norm(w);
      g.dir = vec3{ (float)Dot(dw, east), (float)Dot(dw, up), (float)Dot(dw, south) };
      g.col = vec3{ (float)(lc.x * alb.x * k), (float)(lc.y * alb.y * k), (float)(lc.z * alb.z * k) };
      g.e = std::max({ g.col.x, g.col.y, g.col.z });
      if (g.dir.y < -0.02 || g.e <= 0.0f) continue;
      int at = nb < 3 ? nb++ : -1;
      if (at < 0) { int lo = 0; for (int q = 1; q < 3; ++q) if (best[q].e < best[lo].e) lo = q; if (best[lo].e < g.e) at = lo; }
      if (at >= 0) best[at] = g;
    }
    f.glintCount = nb;
    for (int q = 0; q < nb; ++q) { f.glintDir[q] = best[q].dir; f.glintCol[q] = best[q].col; }
  }
  if (approach) landAeDim = 1.0f + (landAeDim - 1.0f) * landApproachNear;
  if (skyOnly) landAeDim = 1.0f;
  if (std::getenv("LAND_NOSITE")) return;      // everything but the ground, for timing
  f.live = landMainPass;
  gSite.Render(f);
  if (!warm && !inner && landMainPass && gSite.HidesSpace()) landHideStamp = aeFrameCounter;
  if (!warm && f.fade > 0.0f) { landCoverTex = gSite.CoverTex(); landSkyCoverTex = gSite.SkyCoverTex(); landCoverFade = f.fade; }
  if (warm) {
    landAeDim = 1.0f;
    // the sky over the globe is still to be drawn on these frames
    if (skyShare > 0.0f) { landSkyInner = true; DrawLanding(physicsObjects); landSkyInner = false; }
  }

  // A line of text, briefly: where you are, or why you could not land.
}

void Renderer::DrawLandingHud() {
  const float A = atlasFade;                 // M hides this with everything else over the view
  if (A <= 0.001f) return;
  ImDrawList* dl = ImGui::GetForegroundDrawList();
  const ImVec2 ds = ImGui::GetIO().DisplaySize;
  auto line = [&](const std::string& t, float a) {
    const ImVec2 ts = ImGui::CalcTextSize(t.c_str());
    const float y = explorePanelTop > 0.0f ? std::min(ds.y * 0.82f, explorePanelTop - ts.y * 1.6f) : ds.y * 0.82f;
    dl->AddText(ImVec2((ds.x - ts.x) * 0.5f, y), IM_COL32(235, 235, 235, (int)(a * A * 235.0f)), t.c_str());
  };
  // Where t would set you down.
  if (landMarkCount > 1 && !landed) {
    ImVec2 prev; bool havePrev = false;
    for (int i = 0; i < landMarkCount; ++i) {
      float sx, sy;
      const bool ok = RelToScreen(landMark[i], sx, sy);
      if (ok && havePrev) dl->AddLine(prev, ImVec2(sx, sy), IM_COL32(255, 255, 255, (int)(210.0f * A)), 1.6f);
      prev = ImVec2(sx, sy); havePrev = ok;
    }
  }
  // The place under the cursor, beside it.
  if (surfCoordOn && !landed) {
    float sx, sy;
    if (RelToScreen(surfCoordRel, sx, sy)) {
      const ImVec2 ts = ImGui::CalcTextSize(surfCoordText.c_str());
      const ImVec2 tp(std::floor(sx + 22.0f), std::floor(sy - ts.y * 0.5f));
      dl->AddText(ImVec2(tp.x + 1.0f, tp.y + 1.0f), IM_COL32(0, 0, 0, (int)(150.0f * A)), surfCoordText.c_str());
      dl->AddText(tp, IM_COL32(235, 235, 235, (int)(225.0f * A)), surfCoordText.c_str());
    }
  }
  // Standing on a body: the way back stays on screen.
  if (landed && !landHeadless && exploreFlying()) {
    if (!landFlying) line("Info [i]   Leave [right click]   Fly [Space]", 1.0f);
    else {
      const double h = std::max(landPos[1] - ((double)gSite.Height(landPos[0], landPos[2]) + landEyeM), 0.0);
      char b[160];
      if (h >= 1000.0) std::snprintf(b, sizeof(b), "Info [i]   Leave [right click]   Up [Space]   Down [Shift]   %.2f km above the ground", h / 1000.0);
      else             std::snprintf(b, sizeof(b), "Info [i]   Leave [right click]   Up [Space]   Down [Shift]   %.0f m above the ground", h);
      line(b, 1.0f);
    }
    return;
  }
  if (landMessageAt < 0.0) return;
  const double age = ImGui::GetTime() - landMessageAt;
  if (age > 4.0) return;
  line(landMessage, (float)std::clamp(std::min(age / 0.25, (4.0 - age) / 0.8), 0.0, 1.0));
}
