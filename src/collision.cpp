#include "collision.h"
#include "physicsObject.h"
#include "renderer.h"
#include "octree.h"
#include "frameStore.h"
#include "units.h"
#include "cloudObject.h"
#include <immintrin.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <functional>
#include <future>
#include <iostream>
#include <memory>
#include <mutex>
#include <thread>

GLuint compileShaderFromFile(const std::string& path, GLenum type);   // renderer.cpp

// Everything in the simulation is in units of the larger planet: its radius,
// its mass, G = 1. So speeds are in sqrt(GM/R) (7.9 km/s for the Earth) and a
// unit of time is sqrt(R^3/GM) (13 minutes for it).
namespace {

constexpr float kGammaCold = 4.0f;     // how fast rock stiffens when squeezed
constexpr float kGruneisen = 0.5f;     // pressure per heat
constexpr float kSpacingH  = 1.25f;    // smoothing length in particle spacings
constexpr float kTheta     = 0.7f;     // Barnes-Hut opening angle
constexpr float kCoreR     = 0.5f;     // iron inside this share of the radius...
constexpr float kCoreDense = 2.0f;     // ...and so many times as dense as the rock
constexpr int   kLeaf      = 24;
constexpr int   kAhead     = 4;        // recorded frames worked out ahead of the one shown
constexpr double kPi       = 3.14159265358979323846;

// ── Threads ─────────────────────────────────────────────────────────────────
class Pool {
  std::vector<std::thread> th;
  std::mutex m;
  std::condition_variable go, done;
  const std::function<void(int)>* fn{nullptr};
  std::atomic<int> next{0};
  int total{0}, busy{0};
  unsigned long long gen{0};
  bool quit{false};
  void drain() { for (int i; (i = next.fetch_add(1)) < total; ) (*fn)(i); }
public:
  explicit Pool(int n) {
    for (int k = 0; k < n; ++k) th.emplace_back([this]{
      unsigned long long seen = 0;
      for (;;) {
        { std::unique_lock<std::mutex> l(m); go.wait(l, [&]{ return quit || gen != seen; }); if (quit) return; seen = gen; }
        drain();
        { std::lock_guard<std::mutex> l(m); if (--busy == 0) done.notify_one(); }
      }
    });
  }
  ~Pool() { { std::lock_guard<std::mutex> l(m); quit = true; } go.notify_all(); for (auto& t : th) t.join(); }
  void run(int n, const std::function<void(int)>& f) {
    if (th.empty()) { for (int i = 0; i < n; ++i) f(i); return; }
    { std::lock_guard<std::mutex> l(m); fn = &f; total = n; next = 0; busy = (int)th.size(); ++gen; }
    go.notify_all();
    drain();
    std::unique_lock<std::mutex> l(m);
    done.wait(l, [&]{ return busy == 0; });
  }
};

// ── Inner loops ─────────────────────────────────────────────────────────────
#pragma GCC push_options
#pragma GCC optimize("O3", "fast-math")
#define COL_FAST __attribute__((noinline))
}
namespace collision_kernel {
struct Sum { float n, div, cx, cy, cz, mom, strain, gx, gy, gz; };

COL_FAST void density(int n, const float* __restrict X, const float* __restrict Y, const float* __restrict Z,
                      const float* __restrict VX, const float* __restrict VY, const float* __restrict VZ,
                      float x, float y, float z, float vx, float vy, float vz, float h, Sum* out)
{
  const float ih = 1.0f / h;
  float n_ = 0, div = 0, cx = 0, cy = 0, cz = 0, mom = 0, st = 0, gx = 0, gy = 0, gz = 0;
  for (int j = 0; j < n; ++j) {
    const float dx = x - X[j], dy = y - Y[j], dz = z - Z[j];
    const float r2 = dx*dx + dy*dy + dz*dz;
    const float q = sqrtf(r2) * ih;
    const float a = 1.0f - 0.5f * q, t = a > 0.0f ? a : 0.0f;
    const float t3 = t * t * t;
    const float W = t3 * t * (2.0f * q + 1.0f);      // Wendland C2, without its constant
    const float ux = vx - VX[j], uy = vy - VY[j], uz = vz - VZ[j];
    const float vr = ux*dx + uy*dy + uz*dz;
    n_ += W;
    div += vr * t3;
    cx += (uy*dz - uz*dy) * t3; cy += (uz*dx - ux*dz) * t3; cz += (ux*dy - uy*dx) * t3;
    mom += r2 * t3;
    st += vr * vr * t3 / (r2 + 1e-4f * h * h);
    gx += dx * W; gy += dy * W; gz += dz * W;
  }
  *out = Sum{n_, div, cx, cy, cz, mom, st, gx, gy, gz};
}

COL_FAST void force(int n, const float* __restrict X, const float* __restrict Y, const float* __restrict Z,
                    const float* __restrict VX, const float* __restrict VY, const float* __restrict VZ,
                    const float* __restrict M, const float* __restrict A, const float* __restrict C,
                    const float* __restrict D, const float* __restrict B,
                    float x, float y, float z, float vx, float vy, float vz,
                    float a, float c, float d, float b, float h, float* out)
{
  const float ih = 1.0f / h, eps = 0.01f * h * h;
  float px = 0, py = 0, pz = 0, qx = 0, qy = 0, qz = 0, work = 0, heat = 0, mu = 0;
  for (int j = 0; j < n; ++j) {
    const float dx = x - X[j], dy = y - Y[j], dz = z - Z[j];
    const float r2 = dx*dx + dy*dy + dz*dz;
    const float tt = 1.0f - 0.5f * sqrtf(r2) * ih, t = tt > 0.0f ? tt : 0.0f;
    const float F = t * t * t;                       // -(dW/dr)/r, without its constant
    const float vr = (vx - VX[j])*dx + (vy - VY[j])*dy + (vz - VZ[j])*dz;
    const float P = (a + A[j]) * F;
    px += P * dx; py += P * dy; pz += P * dz;
    const float m0 = vr < 0.0f ? -h * vr / (r2 + eps) : 0.0f;                    // closing speed
    const float mq = F > 0.0f ? m0 : 0.0f;
    const float bal = 0.5f * (b + B[j]);
    const float visc = M[j] * bal * mq * (0.5f * (c + C[j]) + 2.0f * mq) / (0.5f * (d + D[j])) * F;
    qx += visc * dx; qy += visc * dy; qz += visc * dz;
    work += F * vr; heat -= visc * vr;
    mu = mu > mq ? mu : mq;
  }
  out[0] = px; out[1] = py; out[2] = pz; out[3] = qx; out[4] = qy; out[5] = qz; out[6] = work; out[7] = heat; out[8] = mu;
}

COL_FAST void gravity(int n, const float* __restrict X, const float* __restrict Y, const float* __restrict Z,
                      const float* __restrict M, float x, float y, float z, float e2, float* out)
{
  float gx = 0, gy = 0, gz = 0;
  for (int j = 0; j < n; ++j) {
    const float dx = X[j] - x, dy = Y[j] - y, dz = Z[j] - z;
    const float d2 = dx*dx + dy*dy + dz*dz + e2;     // Plummer, as in barnesHutForce.glsl
    const float k = M[j] / (d2 * sqrtf(d2));
    gx += k * dx; gy += k * dy; gz += k * dz;
  }
  out[0] = gx; out[1] = gy; out[2] = gz;
}

// The same three, eight at a time. Lists are padded to a multiple of eight with
// entries that add nothing.
#define COL_AVX __attribute__((noinline, target("avx2,fma")))
COL_AVX inline float hsum(__m256 v) {
  __m128 a = _mm_add_ps(_mm256_castps256_ps128(v), _mm256_extractf128_ps(v, 1));
  a = _mm_add_ps(a, _mm_movehl_ps(a, a));
  return _mm_cvtss_f32(_mm_add_ss(a, _mm_shuffle_ps(a, a, 1)));
}
#define L8(p) _mm256_loadu_ps((p) + j)
#define S8(f) _mm256_set1_ps(f)

COL_AVX void density8(int n, const float* const* c, const float* p, float h, Sum* out)
{
  const __m256 x = S8(p[0]), y = S8(p[1]), z = S8(p[2]), vx = S8(p[3]), vy = S8(p[4]), vz = S8(p[5]);
  const __m256 one = S8(1.0f), zero = _mm256_setzero_ps(), k = S8(-0.5f / h), tih = S8(2.0f / h), e = S8(1e-4f * h * h);
  __m256 a[10]; for (auto& v : a) v = zero;
  for (int j = 0; j < n; j += 8) {
    const __m256 dx = x - L8(c[0]), dy = y - L8(c[1]), dz = z - L8(c[2]);
    const __m256 r2 = dx*dx + dy*dy + dz*dz, r = _mm256_sqrt_ps(r2);
    const __m256 t = _mm256_max_ps(_mm256_fmadd_ps(r, k, one), zero);
    if (_mm256_testz_ps(_mm256_cmp_ps(t, zero, _CMP_GT_OQ), _mm256_cmp_ps(t, zero, _CMP_GT_OQ))) continue;
    const __m256 t3 = t*t*t, W = t3*t*(tih*r + one);
    const __m256 ux = vx - L8(c[3]), uy = vy - L8(c[4]), uz = vz - L8(c[5]);
    const __m256 vr = ux*dx + uy*dy + uz*dz;
    a[0] += W; a[1] += vr*t3;
    a[2] += (uy*dz - uz*dy)*t3; a[3] += (uz*dx - ux*dz)*t3; a[4] += (ux*dy - uy*dx)*t3;
    a[5] += r2*t3; a[6] += vr*vr*t3*_mm256_rcp_ps(r2 + e);
    a[7] += dx*W; a[8] += dy*W; a[9] += dz*W;
  }
  float* o = &out->n;
  for (int i = 0; i < 10; ++i) o[i] = hsum(a[i]);
}

COL_AVX void force8(int n, const float* const* c, const float* p, float A, float C, float D, float B, float h, float* out)
{
  const __m256 x = S8(p[0]), y = S8(p[1]), z = S8(p[2]), vx = S8(p[3]), vy = S8(p[4]), vz = S8(p[5]);
  const __m256 one = S8(1.0f), zero = _mm256_setzero_ps(), k = S8(-0.5f / h), eps = S8(0.01f * h * h), mh = S8(-h);
  const __m256 a = S8(A), cc = S8(C), d = S8(D), b = S8(B), half = S8(0.5f), two = S8(2.0f);
  __m256 s[9]; for (auto& v : s) v = zero;
  for (int j = 0; j < n; j += 8) {
    const __m256 dx = x - L8(c[0]), dy = y - L8(c[1]), dz = z - L8(c[2]);
    const __m256 r2 = dx*dx + dy*dy + dz*dz;
    const __m256 t = _mm256_max_ps(_mm256_fmadd_ps(_mm256_sqrt_ps(r2), k, one), zero);
    const __m256 in = _mm256_cmp_ps(t, zero, _CMP_GT_OQ);
    if (_mm256_testz_ps(in, in)) continue;
    const __m256 F = t*t*t;
    const __m256 vr = (vx - L8(c[3]))*dx + (vy - L8(c[4]))*dy + (vz - L8(c[5]))*dz;
    const __m256 P = (a + L8(c[7]))*F;
    s[0] += P*dx; s[1] += P*dy; s[2] += P*dz;
    const __m256 mq = _mm256_and_ps(in, _mm256_max_ps(mh*vr*_mm256_rcp_ps(r2 + eps), zero));
    const __m256 visc = L8(c[6])*half*(b + L8(c[10]))*mq*(half*(cc + L8(c[8])) + two*mq)*_mm256_rcp_ps(half*(d + L8(c[9])))*F;
    s[3] += visc*dx; s[4] += visc*dy; s[5] += visc*dz;
    s[6] += F*vr; s[7] -= visc*vr;
    s[8] = _mm256_max_ps(s[8], mq);
  }
  for (int i = 0; i < 8; ++i) out[i] = hsum(s[i]);
  float m[8]; _mm256_storeu_ps(m, s[8]);
  out[8] = *std::max_element(m, m + 8);
}

COL_AVX void gravity8(int n, const float* const* c, const float* p, float e2, float* out)
{
  const __m256 x = S8(p[0]), y = S8(p[1]), z = S8(p[2]), e = S8(e2), h = S8(0.5f), th = S8(1.5f);
  __m256 gx = _mm256_setzero_ps(), gy = gx, gz = gx;
  for (int j = 0; j < n; j += 8) {
    const __m256 dx = L8(c[0]) - x, dy = L8(c[1]) - y, dz = L8(c[2]) - z;
    const __m256 d2 = dx*dx + dy*dy + dz*dz + e;
    __m256 i = _mm256_rsqrt_ps(d2);
    i = i*(th - h*d2*i*i);
    const __m256 k = L8(c[3])*i*i*i;
    gx += k*dx; gy += k*dy; gz += k*dz;
  }
  out[0] = hsum(gx); out[1] = hsum(gy); out[2] = hsum(gz);
}
#undef L8
#undef S8
const bool kWide = __builtin_cpu_supports("avx2") && __builtin_cpu_supports("fma");
}
#pragma GCC pop_options
namespace {
using collision_kernel::Sum;

inline bool finite(float f) { uint32_t b; std::memcpy(&b, &f, 4); return (b & 0x7f800000u) != 0x7f800000u; }

// ── The simulation ──────────────────────────────────────────────────────────
struct Particle {
  vec3  p{}, v{}, a{};
  float m{}, rho0{}, K{};      // mass, density and stiffness of its material unsqueezed
  float u{}, du{};             // heat
  float broken{};              // how much it has been pulled about (0 = still part of the planet)
  float q[4]{1, 0, 0, 0};      // how it has turned since it was part of its planet
  vec3  n{};                   // out of the matter; its length is how exposed it is
  float x{1};                  // how squeezed
  uint8_t body{};
};
struct Origin { vec3 p; float seed; float body; };      // where in its planet it came from: the planet's own axes, radius 1

struct Sph {
  std::vector<Particle> pt;
  float spacing{0.1f}, h{0.12f}, cal{1.0f};     // cal: what the kernel sums to at normal density
  bool  settle{false};                          // making a planet, not colliding: motion is damped
  float lastDt{0.005f};

  Octree tree;
  std::vector<int> order, leaves;
  std::vector<vec3> pos; std::vector<float> mass;
  std::array<std::vector<float>, 11> s;         // the same in tree order: X Y Z VX VY VZ M A C D B
  std::vector<std::vector<int>> near;           // per leaf: what its particles can touch, in tree order

  static void calibrate(float spacing, float& h, float& cal) {
    h = kSpacingH * spacing;
    double sum = 0;
    for (int i = -3; i <= 3; ++i) for (int j = -3; j <= 3; ++j) for (int k = -3; k <= 3; ++k) {
      const double q = std::sqrt((double)(i*i + j*j + k*k)) / kSpacingH, t = std::max(0.0, 1.0 - 0.5 * q);
      sum += t*t*t*t * (2*q + 1);
    }
    cal = (float)sum;
  }

  // Forces where things stand; returns the longest step they allow.
  float forces(Pool& pool) {
    const int N = (int)pt.size();
    pos.resize(N); mass.resize(N);
    for (int i = 0; i < N; ++i) { pos[i] = pt[i].p; mass[i] = pt[i].m; }
    tree.buildBuckets(pos.data(), mass.data(), N, kLeaf, order);
    const auto& nd = tree.nodes();
    leaves.clear();
    for (int i = 0; i < (int)nd.size(); ++i) {
      bool leaf = true;
      for (int c : nd[i].children) if (c >= 0) { leaf = false; break; }
      if (leaf) leaves.push_back(i);
    }
    for (auto& v : s) v.resize(N);
    for (int k = 0; k < N; ++k) {
      const Particle& p = pt[order[k]];
      s[0][k] = p.p.x; s[1][k] = p.p.y; s[2][k] = p.p.z; s[3][k] = p.v.x; s[4][k] = p.v.y; s[5][k] = p.v.z; s[6][k] = p.m;
    }
    if (near.size() < leaves.size()) near.resize(leaves.size());
    const float H = 2.0f * h;

    auto box = [&](const OctreeNodeGPU& n, float lo[3], float hi[3]) {
      for (int a = 0; a < 3; ++a) { lo[a] = 1e30f; hi[a] = -1e30f; }
      for (int k = n.pad[0]; k < n.pad[0] + n.particleCount; ++k)
        for (int a = 0; a < 3; ++a) { lo[a] = std::min(lo[a], s[a][k]); hi[a] = std::max(hi[a], s[a][k]); }
    };
    // What can touch a leaf's particles, as indices in tree order, then the
    // values of it side by side.
    auto gather = [&](int L, int from, int to, std::array<std::vector<float>, 11>& c) {
      const auto& nb = near[L];
      const int n = (int)nb.size(), full = (n + 7) & ~7;
      for (int a = from; a < to; ++a) {
        if ((int)c[a].size() < full) c[a].resize(full * 2);
        const float* src = s[a].data(); float* dst = c[a].data();
        for (int j = 0; j < n; ++j) dst[j] = src[nb[j]];
        for (int j = n; j < full; ++j) dst[j] = a < 3 ? 1e6f : a == 9 ? 1.0f : 0.0f;
      }
      return full;
    };

    // How crowded each particle is, and how the matter round it moves.
    pool.run((int)leaves.size(), [&](int L) {
      thread_local std::array<std::vector<float>, 11> c;
      const OctreeNodeGPU& g = nd[leaves[L]];
      float lo[3], hi[3]; box(g, lo, hi);
      auto& nb = near[L]; nb.clear();
      int st[256], top = 0; st[top++] = 0;
      while (top > 0) {
        const OctreeNodeGPU& n = nd[st[--top]];
        const float b[3] = {n.bndX, n.bndY, n.bndZ};
        bool out = false;
        for (int a = 0; a < 3; ++a) if (b[a] + n.halfSize < lo[a] - H || b[a] - n.halfSize > hi[a] + H) { out = true; break; }
        if (out) continue;
        bool leaf = true;
        for (int ch : n.children) if (ch >= 0) { leaf = false; if (top < 256) st[top++] = ch; }
        if (leaf)
          for (int k = n.pad[0]; k < n.pad[0] + n.particleCount; ++k) {
            float d2 = 0;
            for (int a = 0; a < 3; ++a) { const float d = std::max({lo[a] - s[a][k], s[a][k] - hi[a], 0.0f}); d2 += d * d; }
            if (d2 < H * H) nb.push_back(k);
          }
      }
      const int n = gather(L, 0, 6, c);
      const float* cp[11]; for (int a = 0; a < 11; ++a) cp[a] = c[a].data();
      const float V0 = spacing * spacing * spacing;
      for (int k = g.pad[0]; k < g.pad[0] + g.particleCount; ++k) {
        Particle& p = pt[order[k]];
        Sum o;
        const float me[6] = {p.p.x, p.p.y, p.p.z, p.v.x, p.v.y, p.v.z};
        if (collision_kernel::kWide) collision_kernel::density8(n, cp, me, h, &o);
        else collision_kernel::density(n, c[0].data(), c[1].data(), c[2].data(), c[3].data(), c[4].data(), c[5].data(),
                                  p.p.x, p.p.y, p.p.z, p.v.x, p.v.y, p.v.z, h, &o);
        p.x = o.n / cal;
        const float im = 1.0f / std::max(o.mom, 1e-12f);
        const float div = 3.0f * o.div * im;
        const vec3 w{1.5f * o.cx * im, 1.5f * o.cy * im, 1.5f * o.cz * im};       // turning: half the curl, dr x dv
        const vec3 spin{-w.x, -w.y, -w.z};
        const float curl = 2.0f * std::sqrt(w.x*w.x + w.y*w.y + w.z*w.z);
        const float rate = std::sqrt(std::max(0.0f, o.strain * im));
        const float ig = 1.0f / std::max(o.n * h, 1e-12f);
        p.n = vec3{o.gx * ig, o.gy * ig, o.gz * ig};
        if (o.n < 1.6f) { p.n = normalize(p.n + vec3{1e-6f, 0, 0}) * 0.6f; }       // next to alone
        const float cs2 = p.K / p.rho0 * std::pow(std::max(p.x, 0.3f), kGammaCold - 1.0f) + kGruneisen * (kGruneisen + 1.0f) * p.u;
        const float cs = std::sqrt(cs2);
        const float cold = p.x > 1.0f ? p.K / kGammaCold * (p.x*p.x*p.x*p.x - 1.0f) : 0.0f;
        const float hot  = kGruneisen * p.rho0 * p.x * p.u;
        // number density n = x / V0; pressure enters as P / n^2
        const float in2 = V0 * V0 / std::max(p.x * p.x, 1e-6f);
        s[7][k] = (cold + hot) * in2;
        s[8][k] = cs;
        s[9][k] = p.rho0 * p.x;
        s[10][k] = settle ? 1.0f : std::abs(div) / (std::abs(div) + curl + 1e-3f * cs / h);
        if (!settle) {
          p.broken = std::min(1.0f, p.broken + (std::max(0.0f, rate - 0.9f) * 0.55f + std::max(0.0f, 0.75f - p.x) * 1.5f) * lastDt);
          const float ax = spin.x * lastDt * 0.5f, ay = spin.y * lastDt * 0.5f, az = spin.z * lastDt * 0.5f;
          const float w0 = p.q[0], x0 = p.q[1], y0 = p.q[2], z0 = p.q[3];
          float q1[4] = {w0 - ax*x0 - ay*y0 - az*z0, x0 + ax*w0 + ay*z0 - az*y0, y0 + ay*w0 + az*x0 - ax*z0, z0 + az*w0 + ax*y0 - ay*x0};
          const float il = 1.0f / std::sqrt(q1[0]*q1[0] + q1[1]*q1[1] + q1[2]*q1[2] + q1[3]*q1[3]);
          if (finite(il)) for (int a = 0; a < 4; ++a) p.q[a] = q1[a] * il;
        }
      }
    });

    // Pressure, shocks and gravity.
    std::atomic<float> dtMin{0.02f};
    const float V0 = spacing * spacing * spacing;
    const float Kf = 5.0f / (cal * V0 * h * h);       // the kernel's constant, for its slope
    const float e2 = 0.25f * spacing * spacing;
    pool.run((int)leaves.size(), [&](int L) {
      thread_local std::array<std::vector<float>, 11> c;
      thread_local std::array<std::vector<float>, 4> gl;
      const OctreeNodeGPU& g = nd[leaves[L]];
      const int n = gather(L, 0, 11, c);
      const float* cp[11]; for (int a = 0; a < 11; ++a) cp[a] = c[a].data();
      float lo[3], hi[3]; box(g, lo, hi);
      for (auto& v : gl) v.clear();
      int st[256], top = 0; st[top++] = 0;
      while (top > 0) {
        const OctreeNodeGPU& nn = nd[st[--top]];
        if (nn.totalMass <= 0.0f) continue;
        const float com[3] = {nn.comX, nn.comY, nn.comZ};
        float d2 = 0;
        for (int a = 0; a < 3; ++a) { const float d = std::max({lo[a] - com[a], com[a] - hi[a], 0.0f}); d2 += d * d; }
        const float size = 2.0f * nn.halfSize;
        if (size * size < kTheta * kTheta * d2) {
          gl[0].push_back(com[0]); gl[1].push_back(com[1]); gl[2].push_back(com[2]); gl[3].push_back(nn.totalMass);
          continue;
        }
        bool leaf = true;
        for (int ch : nn.children) if (ch >= 0) { leaf = false; if (top < 256) st[top++] = ch; }
        if (leaf)
          for (int a = 0; a < 4; ++a) { const auto& src = s[a == 3 ? 6 : a]; gl[a].insert(gl[a].end(), src.begin() + nn.pad[0], src.begin() + nn.pad[0] + nn.particleCount); }
      }
      while (gl[0].size() & 7) for (int a = 0; a < 4; ++a) gl[a].push_back(0.0f);
      const float* gp[4] = {gl[0].data(), gl[1].data(), gl[2].data(), gl[3].data()};
      float dtL = 1.0f;
      for (int k = g.pad[0]; k < g.pad[0] + g.particleCount; ++k) {
        Particle& p = pt[order[k]];
        float f[9], gr[3];
        const float me[6] = {p.p.x, p.p.y, p.p.z, p.v.x, p.v.y, p.v.z};
        if (collision_kernel::kWide) {
          collision_kernel::force8(n, cp, me, s[7][k], s[8][k], s[9][k], s[10][k], h, f);
          collision_kernel::gravity8((int)gl[0].size(), gp, me, e2, gr);
        } else {
        collision_kernel::force(n, c[0].data(), c[1].data(), c[2].data(), c[3].data(), c[4].data(), c[5].data(), c[6].data(),
                                c[7].data(), c[8].data(), c[9].data(), c[10].data(),
                                p.p.x, p.p.y, p.p.z, p.v.x, p.v.y, p.v.z, s[7][k], s[8][k], s[9][k], s[10][k], h, f);
        collision_kernel::gravity((int)gl[0].size(), gl[0].data(), gl[1].data(), gl[2].data(), gl[3].data(), p.p.x, p.p.y, p.p.z, e2, gr);
        }
        const float ip = Kf / p.m;
        vec3 a{gr[0] + f[0] * ip + f[3] * Kf, gr[1] + f[1] * ip + f[4] * Kf, gr[2] + f[2] * ip + f[5] * Kf};
        const float hotA = kGruneisen * p.rho0 * p.u * V0 * V0 / std::max(p.x, 1e-3f);
        p.du = -hotA * ip * f[6] + 0.5f * Kf * f[7];
        const float al = std::sqrt(a.x*a.x + a.y*a.y + a.z*a.z);
        if (!finite(al)) { a = vec3{0, 0, 0}; p.du = 0; }
        p.a = a;
        if (finite(al)) dtL = std::min({dtL, 0.3f * h / (1.6f * s[8][k] + 1.2f * f[8]), 0.25f * std::sqrt(h / std::max(al, 1e-6f))});
      }
      float cur = dtMin.load();
      while (dtL < cur && !dtMin.compare_exchange_weak(cur, dtL)) {}
    });
    return std::max(dtMin.load(), 2e-4f);
  }

  // One step of at most `left`; returns what it took.
  float step(Pool& pool, float left) {
    const float most = forces(pool);
    const int   cut = (int)std::ceil(left / most);
    const float dt = left / (float)std::max(cut, 1);
    const float kick = 0.5f * (dt + lastDt);          // velocities live half a step behind positions
    for (Particle& p : pt) {
      p.v += p.a * kick;
      if (settle) p.v *= 0.92f;
      else {
        p.u += p.du * dt;
        if (p.x < 0.7f) p.u -= p.u * dt / 80.0f;      // spread thin, it shines its heat away
      }
      p.u = std::clamp(p.u, 0.0f, 50.0f);
      p.p += p.v * dt;
    }
    lastDt = dt;
    return dt;
  }
};

// ── Making a planet ─────────────────────────────────────────────────────────
struct BodyIn { float R, M; float volt; };     // radius and mass in sim units; volt: J/kg per unit of heat

struct Profile { float rhoS{1}; std::vector<float> r, x; double volume{0}; };

float roomTemp(float depth) {                  // a planet's warmth by depth (K)
  return 300.0f + 1700.0f * std::min(depth / 0.12f, 1.0f) + 3000.0f * std::clamp((depth - 0.12f) / 0.88f, 0.0f, 1.0f);
}
constexpr float kHeatCap = 1000.0f;            // J/kg/K

float stiffness(const BodyIn& b) { return std::max(b.M / b.R, 0.3f); }      // c^2: each planet can carry itself

// Squeezed by its own weight: from the surface in, the density that uses up
// exactly its mass at the centre.
Profile solve(const BodyIn& b) {
  Profile best;
  const int S = 400;
  const double c2 = stiffness(b), dr = b.R / S;
  double lo = 0.05 * b.M / (4.189 * b.R*b.R*b.R), hi = 2.0 * b.M / (4.189 * b.R*b.R*b.R);
  for (int it = 0; it < 50; ++it) {
    const double rs = 0.5 * (lo + hi);
    Profile p; p.rhoS = (float)rs; p.r.assign(S, 0); p.x.assign(S, 1);
    double m = b.M, P = 0;
    bool ran = false;
    for (int i = S - 1; i >= 0; --i) {
      const double r = (i + 0.5) * dr, r0 = rs * (r < kCoreR * b.R ? kCoreDense : 1.0);
      const double x = std::pow(1.0 + kGammaCold * P / (r0 * c2), 1.0 / kGammaCold), rho = r0 * x;
      p.r[i] = (float)r; p.x[i] = (float)x; p.volume += 4.0 * kPi * r * r * x * dr;
      P += std::max(m, 0.0) * rho / (r * r) * dr;
      m -= 4.0 * kPi * r * r * rho * dr;
      if (m < 0.0) ran = true;
    }
    if (ran) hi = rs; else lo = rs;
    best = std::move(p);
  }
  return best;
}

struct Made { std::vector<Particle> pt; std::vector<Origin> from; };

Made makePlanet(const BodyIn& b, const Profile& pr, float spacing, int body, Pool& pool) {
  Made out;
  const int S = (int)pr.r.size();
  const double dr = b.R / S, V0 = (double)spacing * spacing * spacing;
  unsigned rng = 12345u + 977u * (unsigned)body;
  auto uni = [&]{ rng = rng * 1664525u + 1013904223u; return (float)(rng >> 8) / 16777216.0f; };
  // Shells from the outside in, each a spacing thick and evenly covered.
  double rOut = b.R;
  while (rOut > 0.35 * spacing) {
    const int at = std::clamp((int)(rOut / dr) - 1, 0, S - 1);
    const double rIn = std::max(0.0, rOut - spacing / std::cbrt((double)pr.x[at]) * 0.9);
    double n = 0;
    for (int i = 0; i < S; ++i) if (pr.r[i] >= rIn && pr.r[i] < rOut) n += 4.0 * kPi * pr.r[i] * pr.r[i] * pr.x[i] * dr / V0;
    const int cnt = std::max(1, (int)std::lround(n));
    const double rm = cnt == 1 ? 0.0 : 0.5 * (rIn + rOut);
    const float spinA = uni() * 6.2831853f, tilt = uni() * 3.14159f;
    for (int k = 0; k < cnt; ++k) {
      const double z = 1.0 - 2.0 * (k + 0.5) / cnt, s = std::sqrt(std::max(0.0, 1.0 - z * z)), ph = k * 2.39996322972865 + spinA;
      const vec3 d{(float)(s * std::cos(ph)), (float)(s * std::sin(ph)), (float)z};
      Particle p;
      p.p = vec3{d.x, d.y * std::cos(tilt) - d.z * std::sin(tilt), d.y * std::sin(tilt) + d.z * std::cos(tilt)} * (float)rm;
      p.rho0 = pr.rhoS * (rm < kCoreR * b.R ? kCoreDense : 1.0f);
      p.m = p.rho0 * (float)V0;
      p.K = p.rho0 * stiffness(b);
      const float T = roomTemp(1.0f - (float)rm / b.R);
      p.u = std::min(T * kHeatCap / b.volt, 0.08f * stiffness(b));
      p.body = (uint8_t)body;
      out.pt.push_back(p);
    }
    rOut = rIn;
  }
  double m = 0;
  for (auto& p : out.pt) m += p.m;
  for (auto& p : out.pt) { p.m *= (float)(b.M / m); p.rho0 *= (float)(b.M / m); p.K *= (float)(b.M / m); }
  // Let it settle into place.
  Sph s; s.pt = std::move(out.pt); s.spacing = spacing; s.settle = true;
  Sph::calibrate(spacing, s.h, s.cal);
  for (int i = 0; i < 160; ++i) s.step(pool, 1.0f);
  vec3 c{0, 0, 0};
  for (auto& p : s.pt) c += p.p * (p.m / b.M);
  std::vector<float> rr;
  for (auto& p : s.pt) { p.p -= c; p.v = p.a = vec3{0, 0, 0}; rr.push_back(getLength(p.p)); }
  std::vector<float> sorted = rr;
  std::sort(sorted.begin(), sorted.end());
  // The outermost layer sits half a spacing under the planet's surface.
  const float edge = std::max(sorted[(size_t)(sorted.size() * 0.985)] + 0.5f * spacing, 0.5f * b.R);
  for (size_t i = 0; i < s.pt.size(); ++i) {
    Origin o; o.p = s.pt[i].p / edge; o.seed = uni(); o.body = (float)body;
    const float l = getLength(o.p);
    if (l > 0.995f) o.p = o.p * (0.995f / l);
    s.pt[i].p = o.p * b.R;
    out.from.push_back(o);
  }
  out.pt = std::move(s.pt);
  return out;
}

// ── One recorded frame ──────────────────────────────────────────────────────
struct Rec {                     // 32 bytes a particle
  float    p[3];
  uint16_t q[3], x;             // turn, squeeze
  int16_t  v[3];
  uint16_t u;
  int8_t   n[3];
  uint8_t  broken;
};
static_assert(sizeof(Rec) == 32);

// A turn: the three smaller parts in 15 bits, and which one was left out.
void packQ(const float* q, uint16_t* o) {
  int big = 0;
  for (int a = 1; a < 4; ++a) if (std::abs(q[a]) > std::abs(q[big])) big = a;
  const float sg = q[big] < 0.0f ? -1.0f : 1.0f;
  for (int k = 0; k < 3; ++k) {
    const float v = std::clamp(q[(big + 1 + k) & 3] * sg * 1.41421356f, -1.0f, 1.0f);
    o[k] = (uint16_t)((unsigned)std::lround((v * 0.5f + 0.5f) * 32766.0f) << 1 | (k < 2 ? (unsigned)(big >> k) & 1u : 0u));
  }
}
void unpackQ(const uint16_t* o, float* q) {
  const int big = (o[0] & 1) | (o[1] & 1) << 1;
  float s = 0;
  for (int k = 0; k < 3; ++k) { const float v = ((float)(o[k] >> 1) / 32766.0f * 2.0f - 1.0f) * 0.70710678f; q[(big + 1 + k) & 3] = v; s += v * v; }
  q[big] = std::sqrt(std::max(0.0f, 1.0f - s));
}
constexpr float kVMax = 24.0f, kUMax = 16.0f, kXMax = 8.0f;

struct Meta { dvec3 off[2], vel[2]; };        // each planet's matter, from the common centre of mass (sim units)
struct Frame { std::vector<Rec> rec; Meta meta; };

Frame record(const Sph& s, vec3 at[2], const float R[2]) {
  Frame f; f.rec.resize(s.pt.size());
  double m[2]{}; dvec3 v[2]{}, p[2]{};
  for (size_t i = 0; i < s.pt.size(); ++i) {
    const Particle& a = s.pt[i]; Rec& r = f.rec[i];
    r.p[0] = a.p.x; r.p[1] = a.p.y; r.p[2] = a.p.z;
    packQ(a.q, r.q);
    const float vv[3] = {a.v.x, a.v.y, a.v.z}, nn[3] = {a.n.x, a.n.y, a.n.z};
    for (int k = 0; k < 3; ++k) {
      r.v[k] = (int16_t)(std::clamp(vv[k] / kVMax, -1.0f, 1.0f) * 32767.0f);
      r.n[k] = (int8_t)(std::clamp(nn[k], -1.0f, 1.0f) * 127.0f);
    }
    r.u = (uint16_t)(std::sqrt(std::clamp(a.u / kUMax, 0.0f, 1.0f)) * 65535.0f);
    r.broken = (uint8_t)(std::clamp(a.broken, 0.0f, 1.0f) * 255.0f);
    r.x = (uint16_t)(std::clamp(a.x / kXMax, 0.0f, 1.0f) * 65535.0f);
    const int b = a.body;
    m[b] += a.m; v[b] += dvec3(a.v) * a.m;
  }
  // A planet is where the bulk of its matter is: the mean of what lies within a
  // radius or so of where it was last, not of everything thrown out.
  for (int b = 0; b < 2; ++b) {
    for (int it = 0; it < 3; ++it) {
      double w = 0; dvec3 c{};
      const float reach2 = 2.25f * R[b] * R[b];
      for (const Particle& a : s.pt) {
        if (a.body != b) continue;
        const vec3 d = a.p - at[b];
        const float t = std::max(0.0f, 1.0f - (d.x*d.x + d.y*d.y + d.z*d.z) / reach2);
        w += a.m * t; c += dvec3(a.p) * (a.m * t);
      }
      if (w > 0.02 * m[b]) at[b] = c * (1.0 / w);
    }
    f.meta.off[b] = at[b];
    f.meta.vel[b] = m[b] > 0 ? v[b] * (1.0 / m[b]) : dvec3{};
  }
  return f;
}

// ── The pair ────────────────────────────────────────────────────────────────
Pool& pool() {
  static Pool* p = new Pool(std::clamp((int)std::thread::hardware_concurrency() / 2 - 1, 1, 7));     // never freed: a collision's thread may still use it at exit
  return *p;
}

struct Ready { Made made[2]; float spacing{0}; };

struct Pair {
  bool   active{false};
  int    obj[2]{-1, -1};
  unsigned start[2]{0, 0};
  double L{1}, M{1}, T{1};                     // AU, solar masses, years per unit
  float  R[2]{1, 1};
  float  volt{1};
  float  spacing{0.1f};
  std::vector<Origin> from;
  std::vector<uint8_t> body;
  std::vector<float>   mass, rho0, K;
  std::unique_ptr<FrameStore> recs;
  std::vector<Meta> metas;
  // the worker's
  Sph    sim;
  vec3   at[2]{};
  double frameT{0.02};
  std::thread th;
  std::mutex mx;
  std::condition_variable cv;
  std::deque<Frame> queue;
  bool   quit{false};
  // what is shown
  struct Skin { GLuint tex{0}, normal{0}; float strength{1}; vec3 color{}; } skin[2];
  long   uploaded{-1};
  int    haze{0}, pieces{0};
  unsigned gen{0}, uploadedGen{~0u};

  void stop() {
    if (th.joinable()) { { std::lock_guard<std::mutex> l(mx); quit = true; } cv.notify_all(); th.join(); }
    quit = false; queue.clear();
  }
  void run() {
    th = std::thread([this]{
      for (;;) {
        { std::unique_lock<std::mutex> l(mx); cv.wait(l, [&]{ return quit || (int)queue.size() < kAhead; }); if (quit) return; }
        double left = frameT;
        int guard = 0;
        while (left > 1e-9 && guard++ < 20000) {
          left -= sim.step(pool(), (float)left);
          std::lock_guard<std::mutex> l(mx);
          if (quit) return;
        }
        Frame f = record(sim, at, R);
        { std::lock_guard<std::mutex> l(mx); queue.push_back(std::move(f)); }
      }
    });
  }
  void keep(const Frame& f) { recs->push(f.rec.data()); metas.push_back(f.meta); }
  int  waiting() { std::lock_guard<std::mutex> l(mx); return (int)queue.size(); }
  bool take() {
    Frame f;
    { std::lock_guard<std::mutex> l(mx); if (queue.empty()) return false; f = std::move(queue.front()); queue.pop_front(); }
    cv.notify_all();
    keep(f);
    return true;
  }
  ~Pair() { stop(); }
} gPair;

std::future<Ready> gJob;
int   gJobObj[2]{-1, -1};
bool  gJobOn{false};

bool usable(const PhysicsObject& o) {
  return o.simulateCollision && o.simulatePhysics && !o.inertSlot() && !o.playHold && o.visualRadius > 0.0f && o.data.mass > 0.0 &&
         (o.shaderType == ObjectType::Planet || o.shaderType == ObjectType::SmallBody);
}

struct Units { double L, M, T; float volt; BodyIn b[2]; };
Units unitsFor(const PhysicsObject& a, const PhysicsObject& b) {
  Units u;
  u.L = std::max(a.visualRadius, b.visualRadius);
  u.M = std::max(a.data.mass, b.data.mass);
  u.T = std::sqrt(u.L * u.L * u.L / (units::kG * u.M));
  const double ms = u.L / u.T * 4740.47;
  u.volt = (float)(ms * ms);
  const PhysicsObject* o[2] = {&a, &b};
  for (int k = 0; k < 2; ++k) u.b[k] = BodyIn{(float)(o[k]->visualRadius / u.L), (float)(o[k]->data.mass / u.M), u.volt};
  return u;
}

Ready prepare(Units u, int count) {
  Ready r;
  Profile p[2] = {solve(u.b[0]), solve(u.b[1])};
  r.spacing = (float)std::cbrt((p[0].volume + p[1].volume) / std::max(count, 500));
  for (int k = 0; k < 2; ++k) r.made[k] = makePlanet(u.b[k], p[k], r.spacing, k, pool());
  return r;
}

void rotToQuat(const double m[9], float q[4]) {
  const double t = m[0] + m[4] + m[8];
  double w, x, y, z;
  if (t > 0) { const double s = std::sqrt(t + 1) * 2; w = 0.25 * s; x = (m[7] - m[5]) / s; y = (m[2] - m[6]) / s; z = (m[3] - m[1]) / s; }
  else if (m[0] > m[4] && m[0] > m[8]) { const double s = std::sqrt(1 + m[0] - m[4] - m[8]) * 2; w = (m[7] - m[5]) / s; x = 0.25 * s; y = (m[1] + m[3]) / s; z = (m[2] + m[6]) / s; }
  else if (m[4] > m[8]) { const double s = std::sqrt(1 + m[4] - m[0] - m[8]) * 2; w = (m[2] - m[6]) / s; x = (m[1] + m[3]) / s; y = 0.25 * s; z = (m[5] + m[7]) / s; }
  else { const double s = std::sqrt(1 + m[8] - m[0] - m[4]) * 2; w = (m[3] - m[1]) / s; x = (m[2] + m[6]) / s; y = (m[5] + m[7]) / s; z = 0.25 * s; }
  q[0] = (float)w; q[1] = (float)x; q[2] = (float)y; q[3] = (float)z;
}

void begin(std::vector<PhysicsObject>& objs, Ready&& r, const Units& u, double frameYears) {
  Pair& g = gPair;
  g.stop();
  g.L = u.L; g.M = u.M; g.T = u.T; g.volt = u.volt; g.spacing = r.spacing;
  g.from.clear(); g.body.clear(); g.mass.clear(); g.rho0.clear(); g.K.clear(); g.metas.clear();
  g.sim = Sph{};
  g.sim.spacing = r.spacing;
  Sph::calibrate(r.spacing, g.sim.h, g.sim.cal);
  for (auto& x : objs) x.renderedObject.collisionPart = -1;
  PhysicsObject* o[2] = {&objs[(size_t)g.obj[0]], &objs[(size_t)g.obj[1]]};
  const double m0 = o[0]->data.mass, m1 = o[1]->data.mass, mt = m0 + m1;
  const dvec3 rel = o[1]->physPos() - o[0]->physPos(), relV = o[1]->data.velocity - o[0]->data.velocity;
  const dvec3 com = o[0]->physPos() + rel * (m1 / mt), comV = o[0]->data.velocity + relV * (m1 / mt);
  for (int k = 0; k < 2; ++k) {
    const double f = (k == 0) ? -m1 / mt : m0 / mt;
    const vec3 p0 = rel * (f / g.L), v0 = relV * (f * g.T / g.L);
    double E[9]; EulerDegToMat3d(o[k]->renderedObject.rotationDeg, E);
    float q[4]; rotToQuat(E, q);
    // its day: about its own pole, eastward being a turn about -Y
    const double w = o[k]->rotationPeriodH != 0.0f ? -6.283185307179586 * 8765.82 / (double)o[k]->rotationPeriodH * g.T : 0.0;
    const vec3 om{(float)(E[1] * w), (float)(E[4] * w), (float)(E[7] * w)};
    for (size_t i = 0; i < r.made[k].pt.size(); ++i) {
      Particle p = r.made[k].pt[i];
      Origin   s = r.made[k].from[i];
      const vec3 d = p.p;
      s.p = vec3{(float)(E[0]*s.p.x + E[3]*s.p.y + E[6]*s.p.z), (float)(E[1]*s.p.x + E[4]*s.p.y + E[7]*s.p.z), (float)(E[2]*s.p.x + E[5]*s.p.y + E[8]*s.p.z)};
      p.v = v0 + vec3{om.y*d.z - om.z*d.y, om.z*d.x - om.x*d.z, om.x*d.y - om.y*d.x};
      p.p = p0 + d;
      std::memcpy(p.q, q, sizeof q);
      g.sim.pt.push_back(p); g.from.push_back(s);
      g.body.push_back((uint8_t)k); g.mass.push_back(p.m); g.rho0.push_back(p.rho0); g.K.push_back(p.K);
    }
    g.R[k] = u.b[k].R;
    g.at[k] = p0;
    g.start[k] = o[k]->shownSteps;
    o[k]->collCom = com; o[k]->collComVel = comV;
    o[k]->renderedObject.collisionPart = k;
  }
  g.recs = std::make_unique<FrameStore>(sizeof(Rec) * g.from.size());
  g.keep(record(g.sim, g.at, g.R));
  g.frameT = frameYears / g.T;
  g.active = true;
  ++g.gen; g.uploaded = -1;
  g.run();
}

unsigned shownIndex(const PhysicsObject& o, int k) { return o.shownSteps - gPair.start[k]; }
bool holds(const std::vector<PhysicsObject>& objs, int k) {
  const int i = gPair.obj[k];
  return i >= 0 && i < (int)objs.size() && objs[(size_t)i].renderedObject.collisionPart == k && objs[(size_t)i].simulateCollision;
}

}  // namespace

namespace collision {

void Cancel() {
  gPair.stop();
  gPair.active = false;
  gPair.recs.reset();
  if (gJobOn) { gJob.wait(); gJobOn = false; }
}

bool Partners(const PhysicsObject& a, const PhysicsObject& b) {
  return gPair.active && a.renderedObject.collisionPart >= 0 && b.renderedObject.collisionPart >= 0;
}

bool MatterAt(const PhysicsObject& o, unsigned int steps, dvec3& off, dvec3& vel) {
  Pair& g = gPair;
  const int k = o.renderedObject.collisionPart;
  if (!g.active || k < 0 || steps < g.start[k]) return false;
  const size_t at = steps - g.start[k];
  while (at >= g.metas.size()) if (!g.take()) break;
  if (g.metas.empty()) return false;
  const Meta& m = g.metas[std::min(at, g.metas.size() - 1)];
  off = m.off[k] * g.L; vel = m.vel[k] * (g.L / g.T);
  return true;
}

void CarryOn(std::vector<PhysicsObject>& objs) {
  Pair& g = gPair;
  if (!g.active) return;
  if (!holds(objs, 0) || !holds(objs, 1) || objs[(size_t)g.obj[0]].shownSteps < g.start[0]) {
    for (auto& o : objs) o.renderedObject.collisionPart = -1;
    Cancel();
    return;
  }
  g.stop();
  const size_t at = std::min((size_t)shownIndex(objs[(size_t)g.obj[0]], 0), g.metas.size() - 1);
  const Rec* r = (const Rec*)g.recs->get(at);
  std::vector<Rec> now(r, r + g.from.size());
  Frame f; f.meta = g.metas[at];
  for (size_t i = 0; i < now.size(); ++i) {
    Particle& p = g.sim.pt[i]; const Rec& c = now[i];
    p.p = vec3{c.p[0], c.p[1], c.p[2]};
    p.v = vec3{c.v[0] / 32767.0f * kVMax, c.v[1] / 32767.0f * kVMax, c.v[2] / 32767.0f * kVMax};
    const float s = c.u / 65535.0f;
    p.u = s * s * kUMax; p.broken = c.broken / 255.0f; unpackQ(c.q, p.q);
  }
  f.rec = std::move(now);
  g.recs->clear(); g.metas.clear();
  g.keep(f);
  for (int k = 0; k < 2; ++k) {
    PhysicsObject& o = objs[(size_t)g.obj[k]];
    g.at[k] = f.meta.off[k];
    g.start[k] = 0;
    o.collCom = o.physPos() - f.meta.off[k] * g.L;
    o.collComVel = o.data.velocity - f.meta.vel[k] * (g.L / g.T);
  }
  g.uploaded = -1; ++g.gen;
  g.frameT = -1.0;          // Pace gives it the step there is now
}

int Pace(std::vector<PhysicsObject>& objs, std::vector<std::unique_ptr<CloudObject>>& clouds, Renderer& r, int wanted) {
  Pair& g = gPair;
  const double dt = units::kDtYears * (double)r.simSpeed;
  if (g.active) {
    if (!holds(objs, 0) || !holds(objs, 1)) {
      for (auto& o : objs) o.renderedObject.collisionPart = -1;
      Cancel();
      return wanted;
    }
    for (int k = 0; k < 2; ++k) {
      const PhysicsObject& o = objs[(size_t)g.obj[k]];
      g.skin[k] = {o.renderedObject.textureLoaded() ? o.renderedObject.textureHandle() : 0,
                   o.renderedObject.normalMapHandle(), o.normalMapStrength, o.data.color};
    }
    if (g.frameT != dt / g.T) {                // a new step: the recording went with the old one
      g.stop();
      g.frameT = dt / g.T;
      g.run();
    }
    if (r.paused || !r.playingForward || wanted <= 0) return wanted;
    const PhysicsObject& o = objs[(size_t)g.obj[0]];
    const long have = (long)g.metas.size() - 1 + g.waiting();
    return (int)std::clamp(have - ((long)o.getTimeframe() - (long)g.start[0]), 0l, (long)wanted);
  }

  if (r.paused || !r.playingForward || wanted <= 0) return wanted;
  // The closest ticked pair that is going to meet.
  int at[2]{-1, -1}; double bestD = 1e300, bestV = 0, bestS = 0;
  for (int i = 0; i < (int)objs.size(); ++i) {
    if (!usable(objs[(size_t)i])) continue;
    for (int j = i + 1; j < (int)objs.size(); ++j) {
      const PhysicsObject &a = objs[(size_t)i], &b = objs[(size_t)j];
      if (!usable(b) || a.physGroup() != b.physGroup()) continue;
      const dvec3 d = b.physPos() - a.physPos(), v = b.data.velocity - a.data.velocity;
      const double D = getLength(d), V = getLength(v), S = (double)a.visualRadius + (double)b.visualRadius;
      const double mu = units::kG * (a.data.mass + b.data.mass);
      const dvec3 hv{d.y*v.z - d.z*v.y, d.z*v.x - d.x*v.z, d.x*v.y - d.y*v.x};
      const double h2 = hv.x*hv.x + hv.y*hv.y + hv.z*hv.z, E = 0.5 * V * V - mu / std::max(D, 1e-30);
      const double near = h2 / (mu * (1.0 + std::sqrt(std::max(0.0, 1.0 + 2.0 * E * h2 / (mu * mu)))));      // how close they will pass
      const bool closing = d.x*v.x + d.y*v.y + d.z*v.z < 0.0;
      if (D < 0.7 * S || !closing || near > 1.1 * S || D >= bestD) continue;
      if (D - S > std::max(40.0 * S, 4.0 * V * dt * wanted)) continue;
      at[0] = i; at[1] = j; bestD = D; bestV = V; bestS = S;
    }
  }
  if (at[0] < 0) return wanted;
  if (objs[(size_t)at[0]].data.mass < objs[(size_t)at[1]].data.mass) std::swap(at[0], at[1]);
  const Units u = unitsFor(objs[(size_t)at[0]], objs[(size_t)at[1]]);
  if (gJobOn && (gJobObj[0] != at[0] || gJobObj[1] != at[1])) { gJob.wait(); gJobOn = false; }
  if (!gJobOn) {
    gJobOn = true; gJobObj[0] = at[0]; gJobObj[1] = at[1];
    gJob = std::async(std::launch::async, prepare, u, r.collisionParticles);
  }
  // A collision is over in hours: at a step of days they would pass through
  // each other, so the pace comes down to one it can be seen at.
  const double fine = 0.025 * u.T;
  if (dt > 1.5 * fine && bestD - bestS < std::max(6.0 * bestS, 3.0 * bestV * dt * wanted)) {
    r.ForgetRecording(objs, clouds, true);
    if (r.stepBeforeCollision <= 0.0f) r.stepBeforeCollision = r.simSpeed;
    r.simSpeed = r.pendingSimSpeed = r.stepForCollision = (float)(fine / units::kDtYears);
    return 0;
  }
  if (bestD > 1.25 * bestS) {
    const double room = (bestD - 1.15 * bestS) / std::max(bestV * dt, 1e-30);
    return std::clamp(wanted, 1, std::max(1, (int)room));
  }
  if (gJob.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return 0;
  g.obj[0] = at[0]; g.obj[1] = at[1];
  gJobOn = false;
  begin(objs, gJob.get(), u, dt);
  return 0;
}

}  // namespace collision

// ── Drawing ─────────────────────────────────────────────────────────────────
bool Renderer::DrawCollision(RenderedObject& ro) {
  Pair& g = gPair;
  const int k = ro.collisionPart;
  if (!g.active || k < 0 || g.metas.empty() || ro.collisionSteps < g.start[k]) return false;      // still whole at this frame
  if (k != 0 || rayTracerView) return true;        // the first of the two draws them both

  static GLuint prog = 0, vao = 0, bufFrom = 0, bufNow = 0, bufList = 0;
  static bool failed = false;
  if (failed) return false;
  if (!prog) {
    GLuint vs = compileShaderFromFile("src/shaders/collisionVert.glsl", GL_VERTEX_SHADER);
    GLuint fs = compileShaderFromFile("src/shaders/collisionFrag.glsl", GL_FRAGMENT_SHADER);
    GLint ok = 0;
    if (vs && fs) {
      prog = glCreateProgram();
      glAttachShader(prog, vs); glAttachShader(prog, fs); glLinkProgram(prog);
      glGetProgramiv(prog, GL_LINK_STATUS, &ok);
      if (!ok) { char log[2048]; glGetProgramInfoLog(prog, sizeof log, nullptr, log); std::cerr << "[collision] " << log << "\n"; }
    }
    if (vs) glDeleteShader(vs);
    if (fs) glDeleteShader(fs);
    if (!ok) { failed = true; return false; }
    glGenVertexArrays(1, &vao); glGenBuffers(1, &bufFrom); glGenBuffers(1, &bufNow); glGenBuffers(1, &bufList);
  }
  const size_t at = std::min((size_t)(ro.collisionSteps - g.start[0]), g.metas.size() - 1);
  const size_t N = g.from.size();
  if (g.uploadedGen != g.gen) {
    std::vector<float> v; v.reserve(N * 8);
    for (const Origin& o : g.from) { v.insert(v.end(), {o.p.x, o.p.y, o.p.z, o.seed, o.body, 0, 0, 0}); }
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, bufFrom);
    glBufferData(GL_SHADER_STORAGE_BUFFER, (GLsizeiptr)(v.size() * 4), v.data(), GL_STATIC_DRAW);
    g.uploadedGen = g.gen; g.uploaded = -1;
  }
  if (g.uploaded != (long)at) {
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, bufNow);
    glBufferData(GL_SHADER_STORAGE_BUFFER, (GLsizeiptr)(sizeof(Rec) * N), g.recs->get(at), GL_STREAM_DRAW);
    // Only what can be seen: not the buried, and the small pieces of a particle
    // only once it has come loose. The hot ones first, for the haze.
    const Rec* rc = (const Rec*)g.recs->get(at);
    static std::vector<uint32_t> list; list.clear();
    const float hotU = std::sqrt(1700.0f / (g.volt / kHeatCap) / kUMax) * 65535.0f;
    auto shown = [&](const Rec& q) { const int n2 = q.n[0]*q.n[0] + q.n[1]*q.n[1] + q.n[2]*q.n[2]; return n2 > 160 || q.x < (uint16_t)(0.8f / kXMax * 65535.0f); };
    for (size_t i = 0; i < N; ++i) if ((float)rc[i].u > hotU && rc[i].broken > 30 && shown(rc[i])) list.push_back((uint32_t)i * 8u);
    g.haze = (int)list.size();
    for (size_t i = 0; i < N; ++i) {
      if (!shown(rc[i])) continue;
      const int parts = rc[i].broken > 33 ? 8 : 1;
      for (int q = 0; q < parts; ++q) list.push_back((uint32_t)i * 8u + (uint32_t)q);
    }
    g.pieces = (int)list.size() - g.haze;
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, bufList);
    glBufferData(GL_SHADER_STORAGE_BUFFER, (GLsizeiptr)(std::max<size_t>(list.size(), 1) * 4), list.data(), GL_STREAM_DRAW);
    g.uploaded = (long)at;
  }
  glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);

  // The common centre of mass from the camera, in double; the rest is in the
  // larger planet's radii, which floats hold easily.
  const dvec3 off = g.metas[at].off[0] * g.L;
  const double rel[3] = {(ro.coordinates.x - gCamAnchor[0]) + cameraTranslate[0] + ro.localOffset.x - off.x,
                         (ro.coordinates.y - gCamAnchor[1]) + cameraTranslate[1] + ro.localOffset.y - off.y,
                         (ro.coordinates.z - gCamAnchor[2]) + cameraTranslate[2] + ro.localOffset.z - off.z};
  float vc[3];
  for (int a = 0; a < 3; ++a) vc[a] = (float)((gViewRotD[a*3]*rel[0] + gViewRotD[a*3+1]*rel[1] + gViewRotD[a*3+2]*rel[2]) / g.L);
  float proj[16];
  ro.perspective((float)(zoom * M_PI / 180.0), fbHeight > 0 ? (float)fbWidth / (float)fbHeight : 1.0f,
                              RenderedObject::sZNear, RenderedObject::sZFar, proj);
  float lp[24]{}, lc[24]{};
  const int nl = (int)std::min({ro.litPositions.size(), ro.litColors.size(), (size_t)8});
  for (int i = 0; i < nl; ++i) {
    const double d[3] = {ro.litPositions[i].x - rel[0], ro.litPositions[i].y - rel[1], ro.litPositions[i].z - rel[2]};
    const double l = std::max(std::sqrt(d[0]*d[0] + d[1]*d[1] + d[2]*d[2]), 1e-12), w = 1.0 / (l * l);
    for (int a = 0; a < 3; ++a) lp[i*3+a] = (float)(d[a] / l);
    lc[i*3] = (float)(ro.litColors[i].x * w); lc[i*3+1] = (float)(ro.litColors[i].y * w); lc[i*3+2] = (float)(ro.litColors[i].z * w);
  }

  glUseProgram(prog);
  auto U = [&](const char* n) { return glGetUniformLocation(prog, n); };
  glUniformMatrix4fv(U("uProj"), 1, GL_FALSE, proj);
  glUniformMatrix3fv(U("uViewRot"), 1, GL_TRUE, camMatrix);
  glUniform3fv(U("uCentre"), 1, vc);
  glUniform1f(U("uUnit"), (float)g.L);
  glUniform1f(U("uSpacing"), g.spacing);
  glUniform2f(U("uRadius"), g.R[0], g.R[1]);
  glUniform1f(U("uHeat"), g.volt / kHeatCap);
  glUniform1f(U("uPix"), (float)(2.0 * std::tan(zoom * M_PI / 360.0) / std::max(fbHeight, 1)));
  glUniform1i(U("uLightCount"), nl);
  glUniform3fv(U("uLightDir"), 8, lp);
  glUniform3fv(U("uLightCol"), 8, lc);
  glUniform1i(U("uRealistic"), realisticRasterView ? 1 : 0);
  for (int b = 0; b < 2; ++b) {
    glActiveTexture(GL_TEXTURE0 + b);     glBindTexture(GL_TEXTURE_2D, g.skin[b].tex);
    glActiveTexture(GL_TEXTURE0 + 2 + b); glBindTexture(GL_TEXTURE_2D, g.skin[b].normal);
  }
  glActiveTexture(GL_TEXTURE0);
  glUniform1i(U("uTex0"), 0); glUniform1i(U("uTex1"), 1); glUniform1i(U("uNorm0"), 2); glUniform1i(U("uNorm1"), 3);
  glUniform4f(U("uHas"), g.skin[0].tex ? 1.f : 0.f, g.skin[1].tex ? 1.f : 0.f,
              g.skin[0].normal ? g.skin[0].strength : 0.f, g.skin[1].normal ? g.skin[1].strength : 0.f);
  const float col[6] = {g.skin[0].color.x, g.skin[0].color.y, g.skin[0].color.z, g.skin[1].color.x, g.skin[1].color.y, g.skin[1].color.z};
  glUniform3fv(U("uColor"), 2, col);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 10, bufFrom);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 11, bufNow);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 12, bufList);
  glBindVertexArray(vao);

  GLboolean depthMask = GL_TRUE; glGetBooleanv(GL_DEPTH_WRITEMASK, &depthMask);
  const GLboolean blend = glIsEnabled(GL_BLEND);
  glDisable(GL_BLEND);
  glDepthMask(GL_TRUE);
  glUniform1i(U("uHaze"), 0);
  glDrawArrays(GL_TRIANGLES, g.haze * 6, g.pieces * 6);
  glEnable(GL_BLEND);
  glBlendFunc(GL_ONE, GL_ONE);
  glDepthMask(GL_FALSE);
  glUniform1i(U("uHaze"), 1);
  glDrawArrays(GL_TRIANGLES, 0, g.haze * 6);
  if (!blend) glDisable(GL_BLEND);
  glDepthMask(depthMask);
  glBindVertexArray(0);
  return true;
}

bool Renderer::InPieces(const RenderedObject& ro) const {
  return gPair.active && ro.collisionPart >= 0 && ro.collisionSteps >= gPair.start[ro.collisionPart];
}
