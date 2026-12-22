#include "collision.h"
#include "ringDyn.h"
#include "physicsObject.h"
#include "renderer.h"
#include "octree.h"
#include "frameStore.h"
#include "units.h"
#include "cloudObject.h"
#include <map>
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
#include <unordered_map>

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
constexpr int   kAhead     = 6;        // recorded frames worked out ahead of the one shown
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
struct Sum { float n, mom, strain, gx, gy, gz, l[9], us, bs, hs; };      // l: how velocity changes across the neighbours

COL_FAST void density(int n, const float* __restrict X, const float* __restrict Y, const float* __restrict Z,
                      const float* __restrict VX, const float* __restrict VY, const float* __restrict VZ,
                      const float* __restrict US, const float* __restrict BS, const float* __restrict HS,
                      float x, float y, float z, float vx, float vy, float vz, float h, Sum* out)
{
  const float ih = 1.0f / h;
  float n_ = 0, mom = 0, st = 0, gx = 0, gy = 0, gz = 0, l0 = 0, l1 = 0, l2 = 0, l3 = 0, l4 = 0, l5 = 0, l6 = 0, l7 = 0, l8 = 0, us = 0, bs = 0, hs = 0;
  for (int j = 0; j < n; ++j) {
    const float dx = x - X[j], dy = y - Y[j], dz = z - Z[j];
    const float r2 = dx*dx + dy*dy + dz*dz;
    const float q = sqrtf(r2) * ih;
    const float a = 1.0f - 0.5f * q, t = a > 0.0f ? a : 0.0f;
    const float t3 = t * t * t;
    const float W = t3 * t * (2.0f * q + 1.0f);      // Wendland C2, without its constant
    const float ux = vx - VX[j], uy = vy - VY[j], uz = vz - VZ[j];
    const float vr = ux*dx + uy*dy + uz*dz;
    n_ += W; us += US[j] * W; bs += BS[j] * W; hs += HS[j] * W;
    l0 += ux*dx*t3; l1 += ux*dy*t3; l2 += ux*dz*t3;
    l3 += uy*dx*t3; l4 += uy*dy*t3; l5 += uy*dz*t3;
    l6 += uz*dx*t3; l7 += uz*dy*t3; l8 += uz*dz*t3;
    mom += r2 * t3;
    st += vr * vr * t3 / (r2 + 1e-4f * h * h);
    gx += dx * W; gy += dy * W; gz += dz * W;
  }
  *out = Sum{n_, mom, st, gx, gy, gz, {l0, l1, l2, l3, l4, l5, l6, l7, l8}, us, bs, hs};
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
    const float visc = M[j] * bal * mq * (0.25f * (c + C[j]) + 2.0f * mq) / (0.5f * (d + D[j])) * F;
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
  __m256 a[18]; for (auto& v : a) v = zero;
  for (int j = 0; j < n; j += 8) {
    const __m256 dx = x - L8(c[0]), dy = y - L8(c[1]), dz = z - L8(c[2]);
    const __m256 r2 = dx*dx + dy*dy + dz*dz, r = _mm256_sqrt_ps(r2);
    const __m256 t = _mm256_max_ps(_mm256_fmadd_ps(r, k, one), zero);
    if (_mm256_testz_ps(_mm256_cmp_ps(t, zero, _CMP_GT_OQ), _mm256_cmp_ps(t, zero, _CMP_GT_OQ))) continue;
    const __m256 t3 = t*t*t, W = t3*t*(tih*r + one);
    const __m256 ux = vx - L8(c[3]), uy = vy - L8(c[4]), uz = vz - L8(c[5]);
    const __m256 vr = ux*dx + uy*dy + uz*dz;
    a[0] += W; a[1] += r2*t3; a[2] += vr*vr*t3*_mm256_rcp_ps(r2 + e);
    a[3] += dx*W; a[4] += dy*W; a[5] += dz*W; a[15] += W*L8(c[11]); a[16] += W*L8(c[12]); a[17] += W*L8(c[13]);
    const __m256 sx = dx*t3, sy = dy*t3, sz = dz*t3;
    a[6]  += ux*sx; a[7]  += ux*sy; a[8]  += ux*sz;
    a[9]  += uy*sx; a[10] += uy*sy; a[11] += uy*sz;
    a[12] += uz*sx; a[13] += uz*sy; a[14] += uz*sz;
  }
  float* o = &out->n;
  for (int i = 0; i < 6; ++i) o[i] = hsum(a[i]);
  for (int i = 0; i < 9; ++i) out->l[i] = hsum(a[6 + i]);
  out->us = hsum(a[15]); out->bs = hsum(a[16]); out->hs = hsum(a[17]);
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
    const __m256 visc = L8(c[6])*half*(b + L8(c[10]))*mq*(S8(0.25f)*(cc + L8(c[8])) + two*mq)*_mm256_rcp_ps(half*(d + L8(c[9])))*F;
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
  float us{-1}, bs{0}, sh{0}, ss{0};   // heat, damage and the passing shock as the matter round it has them: what is drawn
  float broken{};              // how much it has been pulled about (0 = still part of the planet)
  float q[4]{1, 0, 0, 0};      // how it has turned since it was part of its planet
  vec3  n{};                   // out of the matter; its length is how exposed it is
  float x{1};                  // how squeezed
  float b[6]{1, 0, 0, 1, 0, 1};   // stretch (xx xy xz yy yz zz)
  uint8_t body{};
};
struct Origin { vec3 p; float seed; float body; };      // where in its planet it came from: the planet's own axes, radius 1

constexpr float kHeatCap = 1000.0f;            // J/kg/K

struct Sph {
  std::vector<Particle> pt;
  float spacing{0.1f}, h{0.12f}, cal{1.0f};     // cal: what the kernel sums to at normal density
  bool  settle{false};                          // making a planet, not colliding: motion is damped
  float lastDt{0.005f};

  Octree tree;
  std::vector<int> order, leaves;
  std::vector<vec3> pos; std::vector<float> mass;
  std::array<std::vector<float>, 14> s;         // the same in tree order: X Y Z VX VY VZ M A C D B, and heat, damage and shock as seen
  std::vector<std::vector<int>> near;           // per leaf: what its particles can touch, in tree order
  // Ring matter: points that orbit under the planets' gravity and weigh
  // nothing. Through debris and vapour a point is dragged along with it, takes
  // on its dust and its heat; inside dense or very hot matter it is used up
  // over a moment (`life` to 0, then `live` 0), not cut out.
  std::vector<vec3> rp, rv, ra; std::vector<uint8_t> live;
  std::vector<vec3> rVm;                         // the matter's speed round it
  std::vector<float> rLife, rDust, rHeat, rRate, rT, rIn;   // life 1..0, dust coat 0..1, heat (K), drag rate, matter's heat, inside dense matter
  float volt{1};                                 // J/kg a unit of heat (Pair::volt)
  vec3  sunDir{0, 0, 0};                         // toward the brightest star, for the ring's shade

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
      s[11][k] = p.us < 0.0f ? p.u : p.us; s[12][k] = p.bs; s[13][k] = p.sh;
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
    auto gather = [&](int L, int from, int to, std::array<std::vector<float>, 14>& c) {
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
      thread_local std::array<std::vector<float>, 14> c;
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
      const int n = gather(L, 0, 6, c); gather(L, 11, 14, c);
      const float* cp[14]; for (int a = 0; a < 14; ++a) cp[a] = c[a].data();
      const float V0 = spacing * spacing * spacing;
      for (int k = g.pad[0]; k < g.pad[0] + g.particleCount; ++k) {
        Particle& p = pt[order[k]];
        Sum o;
        const float me[6] = {p.p.x, p.p.y, p.p.z, p.v.x, p.v.y, p.v.z};
        if (collision_kernel::kWide) collision_kernel::density8(n, cp, me, h, &o);
        else collision_kernel::density(n, c[0].data(), c[1].data(), c[2].data(), c[3].data(), c[4].data(), c[5].data(), c[11].data(), c[12].data(), c[13].data(),
                                  p.p.x, p.p.y, p.p.z, p.v.x, p.v.y, p.v.z, h, &o);
        p.x = o.n / cal;
        p.us = 0.88f * o.us / std::max(o.n, 1e-6f) + 0.12f * p.u;
        p.bs = 0.80f * o.bs / std::max(o.n, 1e-6f) + 0.20f * p.broken;
        const float im = 1.0f / std::max(o.mom, 1e-12f);
        float G[9]; for (int a = 0; a < 9; ++a) G[a] = 3.0f * o.l[a] * im;
        const float div = G[0] + G[4] + G[8];
        const vec3 spin{0.5f * (G[7] - G[5]), 0.5f * (G[2] - G[6]), 0.5f * (G[3] - G[1])};       // half the curl
        const float curl = 2.0f * std::sqrt(spin.x*spin.x + spin.y*spin.y + spin.z*spin.z);
        const float rate = std::sqrt(std::max(0.0f, o.strain * im));
        const float ig = 1.0f / std::max(o.n * h, 1e-12f);
        p.n = vec3{o.gx * ig, o.gy * ig, o.gz * ig};
        if (o.n < 1.6f) { p.n = normalize(p.n + vec3{1e-6f, 0, 0}) * 0.6f; }       // next to alone
        const float cs2 = p.K / p.rho0 * std::pow(std::max(p.x, 0.3f), kGammaCold - 1.0f) + kGruneisen * (kGruneisen + 1.0f) * p.u;
        const float cs = std::sqrt(cs2);
        // Where a shock is passing: how fast the matter is being squeezed,
        // against how fast sound could spread it. Fades soon after.
        if (!settle) {
          const bool  bare = p.n.x*p.n.x + p.n.y*p.n.y + p.n.z*p.n.z > 0.012f;      // at the surface it springs outward instead
          const float now = std::clamp((bare ? std::abs(div) : -div) * h / cs, 0.0f, 1.0f), seen = o.hs / std::max(o.n, 1e-6f);
          p.sh = std::max(0.6f * seen + 0.4f * p.sh - p.sh * lastDt / 0.10f, 0.5f * now);
          if (!finite(p.sh)) p.sh = 0.0f;
          p.ss = 0.5f * p.ss + 0.5f * (finite(seen) ? seen : 0.0f);      // as drawn: what the matter round it has
        }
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
          // How the matter round it has been drawn out: carried by the flow,
          // and slowly forgotten.
          const float B[9] = {p.b[0], p.b[1], p.b[2], p.b[1], p.b[3], p.b[4], p.b[2], p.b[4], p.b[5]};
          const int ia[6] = {0, 0, 0, 1, 1, 2}, ib[6] = {0, 1, 2, 1, 2, 2};
          float nb6[6], big = 0;
          for (int k6 = 0; k6 < 6; ++k6) {
            const int a = ia[k6], c2 = ib[k6];
            float d = 0;
            for (int m = 0; m < 3; ++m) d += G[a*3+m] * B[m*3+c2] + B[a*3+m] * G[c2*3+m];
            const float was = B[a*3+c2], rest = a == c2 ? 1.0f : 0.0f;
            nb6[k6] = was + (d - (was - rest) / 8.0f) * lastDt;
            big += std::abs(nb6[k6]);
          }
          if (finite(big) && nb6[0] > 0 && nb6[3] > 0 && nb6[5] > 0) {
            const float k = std::min(1.0f, 60.0f / big);
            for (int a = 0; a < 6; ++a) p.b[a] = nb6[a] * k;
          }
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
      thread_local std::array<std::vector<float>, 14> c;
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
    ringForces(pool);
    return std::max(dtMin.load(), 2e-4f);
  }
  // Gravity on the ring points from the same tree, opened less far: they are
  // mostly well away from the matter. Closer to any matter than most of a
  // particle's spacing, a point has run into it.
  void ringForces(Pool& pool) {
    const int R = (int)rp.size();
    if (!R) return;
    ra.resize(R);
    const auto& nd = tree.nodes();
    const float e2 = 0.25f * spacing * spacing, hit2 = 0.49f * spacing * spacing, th2 = 0.8f * 0.8f, reach2 = 2.25f * spacing * spacing;
    rVm.resize(R); rLife.resize(R, 1.0f); rDust.resize(R, 0.0f); rHeat.resize(R, 0.0f); rRate.resize(R, 0.0f); rT.resize(R, 0.0f); rIn.resize(R, 0.0f);
    pool.run((R + 255) / 256, [&](int c) {
      for (int i = c * 256; i < std::min(R, c * 256 + 256); ++i) {
        if (!live[i]) { ra[i] = vec3{0, 0, 0}; rRate[i] = 0; rIn[i] = 0; continue; }
        const vec3 q = rp[i];
        float gx = 0, gy = 0, gz = 0, near2 = 1e30f;
        float ws = 0, wvx = 0, wvy = 0, wvz = 0, wT = 0;
        int st[256], top = 0; st[top++] = 0;
        while (top > 0) {
          const OctreeNodeGPU& n = nd[st[--top]];
          if (n.totalMass <= 0.0f) continue;
          const float dx = n.comX - q.x, dy = n.comY - q.y, dz = n.comZ - q.z, d2 = dx*dx + dy*dy + dz*dz;
          const float size = 2.0f * n.halfSize;
          bool leaf = true;
          for (int ch : n.children) if (ch >= 0) { leaf = false; break; }
          if (!leaf && size * size < th2 * d2) {
            const float k = n.totalMass / ((d2 + e2) * std::sqrt(d2 + e2));
            gx += k * dx; gy += k * dy; gz += k * dz;
            continue;
          }
          if (leaf) {
            for (int k = n.pad[0]; k < n.pad[0] + n.particleCount; ++k) {
              const float ex = s[0][k] - q.x, ey = s[1][k] - q.y, ez = s[2][k] - q.z, e = ex*ex + ey*ey + ez*ez;
              near2 = std::min(near2, e);
              const float w = s[6][k] / ((e + e2) * std::sqrt(e + e2));
              gx += w * ex; gy += w * ey; gz += w * ez;
              if (e < reach2) {
                // Debris round it: how much (more where it is broken up fine), how fast, how hot.
                const float t = 1.0f - e / reach2, ww = t * t * (0.3f + 0.7f * s[12][k]);
                float T = std::max(s[11][k], 0.0f) * volt / kHeatCap; T = T / (1.0f + T / 9000.0f);
                ws += ww; wvx += ww * s[3][k]; wvy += ww * s[4][k]; wvz += ww * s[5][k]; wT += ww * T;
              }
            }
          } else for (int ch : n.children) if (ch >= 0 && top < 256) st[top++] = ch;
        }
        ra[i] = vec3{gx, gy, gz};
        rIn[i] = near2 < hit2 ? 1.0f : 0.0f;
        if (ws > 0.0f) { rVm[i] = vec3{wvx / ws, wvy / ws, wvz / ws}; rT[i] = wT / ws; rRate[i] = 40.0f * std::min(ws, 3.0f); }
        else { rRate[i] = 0.0f; rT[i] = 0.0f; }
      }
    });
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
        // What faces space shines its heat away, so a crust forms again.
        const float open = std::clamp(std::sqrt(p.n.x*p.n.x + p.n.y*p.n.y + p.n.z*p.n.z) * 5.0f - 0.5f, 0.0f, 1.0f);
        if (p.u > 0.02f) p.u -= (p.u - 0.02f) * dt * open / 16.0f;
      }
      p.u = std::clamp(p.u, 0.0f, 50.0f);
      p.p += p.v * dt;
    }
    for (size_t i = 0; i < rp.size(); ++i) {
      if (!live[i]) continue;
      rv[i] += ra[i] * kick;
      if (i < rRate.size() && rRate[i] > 0.0f) {
        // Carried along by the debris it is in, coated by it, heated toward its heat.
        const float k = 1.0f - std::exp(-rRate[i] * dt);
        rv[i] += (rVm[i] - rv[i]) * k;
        rDust[i] += (1.0f - rDust[i]) * (1.0f - std::exp(-0.5f * rRate[i] * dt));
        rHeat[i] += (rT[i] - rHeat[i]) * k;
      }
      if (i < rHeat.size()) {
        rHeat[i] *= std::exp(-dt / 0.6f);                 // small grains shine their heat away fast
        // Ice is used up inside rock, or in vapour hot enough to boil it.
        const float burn = rIn[i] / 0.08f + std::max(rHeat[i] - 1200.0f, 0.0f) / 1500.0f / 0.15f;
        if (burn > 0.0f) { rLife[i] -= burn * dt; if (rLife[i] <= 0.0f) { rLife[i] = 0.0f; live[i] = 0; } }
      }
      rp[i] += rv[i] * dt;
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
struct Rec {                     // 40 bytes a particle
  float    p[3];
  uint16_t q[3], x;             // turn, squeeze
  int16_t  v[3];
  uint16_t u;
  int8_t   n[3];
  uint8_t  broken;
  int8_t   axis[3];              // the way it is drawn out...
  uint8_t  longer;               // ...and how many times: 1 to 8
  uint8_t  shock, pad[3];
};
static_assert(sizeof(Rec) == 40);

// The direction a stretch is longest in, and its length.
float longest(const float* b, float* d) {
  d[0] = 0.62f; d[1] = 0.55f; d[2] = 0.56f;
  float l = 1;
  for (int i = 0; i < 8; ++i) {
    const float v[3] = {b[0]*d[0] + b[1]*d[1] + b[2]*d[2], b[1]*d[0] + b[3]*d[1] + b[4]*d[2], b[2]*d[0] + b[4]*d[1] + b[5]*d[2]};
    l = std::sqrt(v[0]*v[0] + v[1]*v[1] + v[2]*v[2]);
    if (!(l > 1e-9f)) return 1.0f;
    for (int a = 0; a < 3; ++a) d[a] = v[a] / l;
  }
  return std::sqrt(l);
}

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

struct Meta { dvec3 off[2], vel[2]; double t{0}; float torn[2]{0, 0};
              // each planet's shape: the stretch that takes its starting sphere to its
              // whole matter now (symmetric: xx yy zz xy xz yz; identity = still round)
              float shape[2][6]{{1, 1, 1, 0, 0, 0}, {1, 1, 1, 0, 0, 0}}; };   // each planet's matter, from the common centre of mass, the time (sim units), and how much of it is torn
// The hot matter's light as a few lamps, each where a patch of it is and as
// wide as that patch, so ground beside a burning edge is lit by it.
constexpr int kLamps = 8;
struct Shine { vec3 at[kLamps]{}; vec3 col[kLamps]{}; float s2[kLamps]{}; float white[kLamps]{}; };   // white: how bright its matter is against sunlit white ground
struct Frame { std::vector<Rec> rec; Meta meta; Shine shine; std::vector<int16_t> ring; std::vector<uint16_t> blanket; };

// What has come back down on each planet, in its own axes (Origin::p): a
// map kBW x kBH per planet, the two one above the other, RGBA16 a cell:
// thickness (log10 m + 3) / 9, heat / 6000 K, the share from the other planet.
constexpr int kBW = 128, kBH = 64;
constexpr float kRingBox = 12.0f;              // ring points are kept within this many radii of the centre of mass
constexpr int   kRingRec = 8;                  // int16 a ring point a frame: x y z, life, sunlight, dust, heat (K / 2), unused

// How much of the star's light reaches each ring point through the matter:
// the matter is put in a grid round the centre of mass, each particle a
// disc of its spacing's size, more opaque where it is broken into dust, and
// each point looks along the grid toward the star.
void ringShade(const Sph& s, std::vector<float>& out) {
  const size_t R = s.rp.size();
  out.assign(R, 1.0f);
  const float sl = std::sqrt(s.sunDir.x*s.sunDir.x + s.sunDir.y*s.sunDir.y + s.sunDir.z*s.sunDir.z);
  if (!R || !(sl > 0.5f) || s.pt.empty()) return;
  constexpr int N = 64;
  constexpr float B = 4.0f;                    // the grid holds +-4 of the larger planet's radii
  const float cell = 2.0f * B / N, sig = 0.785f * s.spacing * s.spacing / (cell * cell * cell);
  static thread_local std::vector<float> g;
  g.assign((size_t)N * N * N, 0.0f);
  for (const Particle& a : s.pt) {
    const int x = (int)std::floor((a.p.x + B) / cell), y = (int)std::floor((a.p.y + B) / cell), z = (int)std::floor((a.p.z + B) / cell);
    if (x < 0 || y < 0 || z < 0 || x >= N || y >= N || z >= N) continue;
    g[((size_t)z * N + y) * N + x] += sig * (1.0f + 6.0f * std::clamp(a.bs, 0.0f, 1.0f));
  }
  const vec3 d = s.sunDir * (1.0f / sl);
  for (size_t i = 0; i < R; ++i) {
    if (!s.live[i]) continue;
    vec3 q = s.rp[i];
    float tau = 0.0f;
    for (int st = 0; st < 2 * N && tau < 9.0f; ++st) {
      q = q + d * cell;
      const int x = (int)std::floor((q.x + B) / cell), y = (int)std::floor((q.y + B) / cell), z = (int)std::floor((q.z + B) / cell);
      if (x < 0 || y < 0 || z < 0 || x >= N || y >= N || z >= N) break;
      tau += g[((size_t)z * N + y) * N + x] * cell;
    }
    out[i] = std::exp(-tau);
  }
}

Frame record(const Sph& s, vec3 at[2], const float R[2]) {
  Frame f; f.rec.resize(s.pt.size());
  double m[2]{}; dvec3 v[2]{};
  for (size_t i = 0; i < s.pt.size(); ++i) {
    const Particle& a = s.pt[i]; Rec& r = f.rec[i];
    r.p[0] = a.p.x; r.p[1] = a.p.y; r.p[2] = a.p.z;
    packQ(a.q, r.q);
    float ax[3]; const float lg = longest(a.b, ax);
    for (int k = 0; k < 3; ++k) r.axis[k] = (int8_t)std::lround(ax[k] * 127.0f);
    r.shock = (uint8_t)(std::sqrt(std::clamp(a.ss, 0.0f, 1.0f)) * 255.0f);
    r.pad[0] = r.pad[1] = r.pad[2] = 0;
    r.longer = (uint8_t)(std::clamp(std::log2(lg) / 3.0f, 0.0f, 1.0f) * 255.0f);
    const float vv[3] = {a.v.x, a.v.y, a.v.z}, nn[3] = {a.n.x, a.n.y, a.n.z};
    for (int k = 0; k < 3; ++k) {
      r.v[k] = (int16_t)(std::clamp(vv[k] / kVMax, -1.0f, 1.0f) * 32767.0f);
      r.n[k] = (int8_t)(std::clamp(nn[k], -1.0f, 1.0f) * 127.0f);
    }
    r.u = (uint16_t)(std::sqrt(std::clamp(std::max(a.us, 0.0f) / kUMax, 0.0f, 1.0f)) * 65535.0f);
    r.broken = (uint8_t)(std::clamp(a.bs, 0.0f, 1.0f) * 255.0f);
    r.x = (uint16_t)(std::clamp(a.x / kXMax, 0.0f, 1.0f) * 65535.0f);
    const int b = a.body;
    m[b] += a.m; v[b] += dvec3(a.v) * a.m;
    if (a.bs > 0.5f) f.meta.torn[b] += a.m;
  }
  for (int b = 0; b < 2; ++b) if (m[b] > 0) f.meta.torn[b] /= (float)m[b];
  f.ring.resize(s.rp.size() * kRingRec);
  std::vector<float> shade;
  ringShade(s, shade);
  for (size_t i = 0; i < s.rp.size(); ++i) {
    const float c[3] = {s.rp[i].x, s.rp[i].y, s.rp[i].z};
    bool in = s.live[i] != 0;
    int16_t* o = &f.ring[i * kRingRec];
    for (int a = 0; a < 3; ++a) { in = in && std::abs(c[a]) < kRingBox; o[a] = (int16_t)std::lround(std::clamp(c[a] / kRingBox, -1.0f, 1.0f) * 32767.0f); }
    const float life = i < s.rLife.size() ? s.rLife[i] : 1.0f;
    o[3] = in ? (int16_t)std::max(1L, std::lround(std::clamp(life, 0.0f, 1.0f) * 32767.0f)) : 0;
    o[4] = (int16_t)std::lround(std::clamp(shade[i], 0.0f, 1.0f) * 32767.0f);
    o[5] = (int16_t)std::lround(std::clamp(i < s.rDust.size() ? s.rDust[i] : 0.0f, 0.0f, 1.0f) * 32767.0f);
    o[6] = (int16_t)std::lround(std::clamp(i < s.rHeat.size() ? s.rHeat[i] * 0.5f : 0.0f, 0.0f, 32767.0f));
    o[7] = 0;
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
  std::unique_ptr<FrameStore> recs, ringRecs;
  // Rings as sheets of points (see Sph::rp): one per ring, nr across by nt
  // round, from `first` in the list; `from` (x y z of the point at the start,
  // sim units, and u across the ring) is what the drawing measures the sheet
  // against.
  struct Sheet { int body, nr, nt, first; PlanetRing ring; };
  std::vector<Sheet> sheets; std::vector<float> ringFrom;
  std::vector<Meta> metas;
  std::vector<Shine> shines;
  mutable vec3 lampWas[kLamps]{}; mutable bool lampWarm{false};
  float  innerOf[2]{0, 0};
  vec3   rock[2]{};                            // the colour of each planet's rock, for what falls back
  std::unique_ptr<FrameStore> blankRecs;
  // the worker's: what has fallen back (kg a steradian, K, kg of it from the other planet)
  struct Blanket { std::vector<float> kg, T, other; } bl[2];
  std::vector<uint8_t> aloft;                  // well clear of both planets since it was last on one
  Sph    sim;
  vec3   at[2]{};
  double frameT{0.02};
  std::thread th;
  std::mutex mx;
  std::condition_variable cv;
  std::deque<Frame> queue;
  bool   quit{false};
  // what is shown
  struct Skin { GLuint tex{0}, normal{0}; float strength{1}; vec3 color{}; float inner{0}; vec4 cloud0{}, cloud1{}; } skin[2];
  long   uploaded{-1}, uploadedWas{-1};        // the two recorded frames on the GPU
  // The picture moves on every frame drawn, between two recorded ones, so that
  // uneven steps do not show: how far into the latest step it is, 0 to 1.
  double part{1.0}, rate{-1.0};
  long   expect{-1};
  bool   ahead{true};                          // playing forward
  double shown(size_t at) const { return std::clamp(ahead ? (double)at - 1.0 + part : (double)at + 1.0 - part, 0.0, (double)metas.size() - 1.0); }
  bool   fresh{false}; std::vector<uint32_t> wholeList;          // a new frame has been sent since the last picture
  int    haze{0}, whole{0}, loose{0}, hazeOf{1};
  float  bits{0};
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
        shine(f);
        fallout(f);
        shapeOf(f);
        { std::lock_guard<std::mutex> l(mx); queue.push_back(std::move(f)); }
      }
    });
  }
  // Where and when they first touched: what the shock is drawn from.
  bool   met{false};
  double metT{0};
  vec3   metAt[2]{};                           // in each planet's own axes, radius 1
  vec3   hitDir[2]{};                          // from each planet's middle toward where they touched, as they met
  float  hard{1};
  // How fast the shock runs over planet k, its radii a unit of time: the
  // planet's own pace for a planet-sized blow at full speed, down to half of it
  // for a small or slow one.
  float  front(int k) const {
    const float m = k == 0 ? massOf[0] : massOf[1];
    return 2.1f * std::sqrt(std::max(m / R[k], 0.3f)) / R[k] * (0.5f + 0.5f * std::sqrt(std::min(1.0f, blow(k))));
  }
  float  blow(int k) const { return hard * R[1 - k] / R[k]; }       // how hard planet k was struck (collision_shock.glsl)
  float  massOf[2]{1, 1};
  void keep(const Frame& f, double t = -1.0) {
    Meta m = f.meta;
    const bool had = !metas.empty();
    m.t = t >= 0.0 ? t : had ? metas.back().t + frameT : 0.0;
    const double S = (double)R[0] + R[1], now = getLength(m.off[1] - m.off[0]);
    if (!met && now <= S) {
      const double was = had ? getLength(metas.back().off[1] - metas.back().off[0]) : now;
      met = true;
      metT = m.t - (was > S ? (S - now) / (was - now) * (m.t - metas.back().t) : 0.0);
      hard = std::clamp((float)getLength(m.vel[1] - m.vel[0]) / 1.2f, 0.15f, 1.0f);
      const vec3 touch = m.off[0] + (m.off[1] - m.off[0]) * (R[0] / S);
      for (int k = 0; k < 2; ++k) hitDir[k] = normalize(touch - vec3(m.off[k]) + vec3{0, 1e-7f, 0});
      for (int k = 0; k < 2; ++k) {
        std::vector<std::pair<float, size_t>> close;
        for (size_t i = 0; i < from.size(); ++i) if (body[i] == k) { const vec3 d = vec3{f.rec[i].p[0], f.rec[i].p[1], f.rec[i].p[2]} - touch; close.push_back({getLength(d), i}); }
        const size_t n = std::min<size_t>(12, close.size());
        std::partial_sort(close.begin(), close.begin() + (long)n, close.end());
        vec3 c{0, 1e-6f, 0};
        for (size_t i = 0; i < n; ++i) c += from[close[i].second].p;
        metAt[k] = normalize(c);
      }
    }
    recs->push(f.rec.data()); metas.push_back(m); shines.push_back(f.shine);
    if (ringRecs) ringRecs->push(f.ring.data());
    if (blankRecs && !f.blanket.empty()) blankRecs->push(f.blanket.data());
  }
  // A particle's heat (K) as the glow has it, the molten inside included.
  float heatOf(size_t i) const {
    const Particle& a = sim.pt[i];
    float T = std::max(a.us, 0.0f) * volt / kHeatCap;
    T = T / (1.0f + T / 9000.0f);
    const float m = innerOf[a.body];
    if (m > 0.0f && a.bs > 0.3f) {
      const float deep = 1.0f - getLength(from[i].p), s0 = std::clamp((deep - 0.05f) / 0.12f, 0.0f, 1.0f), s1 = std::clamp((deep - 0.1f) / 0.7f, 0.0f, 1.0f);
      T = std::max(T, 0.7f * s0 * s0 * (3 - 2 * s0) * (4300.0f + 1500.0f * s1 * s1 * (3 - 2 * s1)) * (0.55f + 0.45f * m));
    }
    return T;
  }
  // Thrown-out matter coming back down. A torn particle that has been well
  // clear of both planets and comes within the surface of one has landed;
  // where on that planet is said by the unbroken ground round it (their
  // starting places), so it holds however the planet has turned or been
  // squeezed. Each particle stands for far more fine matter than it is: a
  // third of it lies round where it came down, the rest is carried far by
  // the vapour, which is how a giant impact buries a whole planet in hours.
  void fallout(Frame& f) {
    const size_t N = sim.pt.size();
    if (aloft.size() != N) aloft.assign(N, 0);
    static std::vector<vec3> dirs; static std::vector<float> sr;
    if (dirs.empty()) {
      for (int y = 0; y < kBH; ++y) for (int x = 0; x < kBW; ++x) {
        const double th = (y + 0.5) / kBH * M_PI, ph = (x + 0.5) / kBW * 2.0 * M_PI;
        dirs.push_back(vec3{(float)(std::sin(th) * std::cos(ph)), (float)std::cos(th), (float)(std::sin(th) * std::sin(ph))});
        sr.push_back((float)(2.0 * M_PI / kBW * M_PI / kBH * std::sin(th)));
      }
    }
    const size_t C = (size_t)kBW * kBH;
    for (int b = 0; b < 2; ++b) if (bl[b].kg.size() != C) { bl[b].kg.assign(C, 0.0f); bl[b].T.assign(C, 250.0f); bl[b].other.assign(C, 0.0f); }
    const double toM = L * 1.495978707e11, toKg = M * 1.98847e30;
    // It cools as rock facing space does (16 units for a thin layer), slower the thicker it lies.
    for (int b = 0; b < 2; ++b) {
      const double Rm = R[b] * toM;
      for (size_t c = 0; c < C; ++c) {
        if (bl[b].kg[c] <= 0.0f) continue;
        const double thick = bl[b].kg[c] / (Rm * Rm) / 2500.0;
        const double tau = 16.0 * std::clamp(thick / 1000.0, 1.0, 10.0);
        bl[b].T[c] = 250.0f + (bl[b].T[c] - 250.0f) * (float)std::exp(-frameT / tau);
      }
    }
    // The unbroken surface of each planet, by grid cell.
    const float cell = 2.0f * spacing;
    auto key = [&](const vec3& p) { return ((int64_t)std::floor(p.x / cell) * 73856093) ^ ((int64_t)std::floor(p.y / cell) * 19349663) ^ ((int64_t)std::floor(p.z / cell) * 83492791); };
    std::unordered_map<int64_t, std::vector<uint32_t>> surf[2];
    for (size_t i = 0; i < N; ++i) {
      const Particle& a = sim.pt[i];
      if (a.bs < 0.5f && getLength(from[i].p) > 0.85f) surf[a.body][key(a.p)].push_back((uint32_t)i);
    }
    for (size_t i = 0; i < N; ++i) {
      const Particle& a = sim.pt[i];
      if (a.bs < 0.5f) { aloft[i] = 0; continue; }
      float d[2];
      for (int b = 0; b < 2; ++b) d[b] = getLength(a.p - vec3(f.meta.off[b])) / R[b];
      if (std::min(d[0], d[1]) > 1.25f) { aloft[i] = 1; continue; }
      if (!aloft[i]) continue;
      const int b = d[0] <= d[1] ? 0 : 1;
      if (d[b] > 1.06f) continue;
      // Where on it: the starting places of the unbroken ground round it.
      vec3 place{}; float wsum = 0.0f;
      for (int dx = -1; dx <= 1; ++dx) for (int dy = -1; dy <= 1; ++dy) for (int dz = -1; dz <= 1; ++dz) {
        auto it = surf[b].find(key(a.p + vec3{dx * cell, dy * cell, dz * cell}));
        if (it == surf[b].end()) continue;
        for (uint32_t j : it->second) {
          const float r = getLength(sim.pt[j].p - a.p);
          if (r > 3.0f * spacing) continue;
          const float w = 1.0f / (r + 0.3f * spacing);
          place += from[j].p * w; wsum += w;
        }
      }
      if (wsum <= 0.0f) continue;
      aloft[i] = 0;
      const vec3 at = normalize(place);
      const double kg = (double)a.m * toKg;
      const float T = std::max(heatOf(i), 900.0f);            // what falls back is still hot from its flight
      const bool fromOther = a.body != b;
      const float sig[2] = {std::max(1.5f * spacing / R[b], 0.05f), 0.7f}, share[2] = {0.35f, 0.65f};
      for (int k = 0; k < 2; ++k) {
        static std::vector<float> w; w.resize(C);
        double sum = 0.0;
        for (size_t c = 0; c < C; ++c) {
          const float a2 = 2.0f * (1.0f - (dirs[c].x * at.x + dirs[c].y * at.y + dirs[c].z * at.z));
          w[c] = std::exp(-a2 / (2.0f * sig[k] * sig[k]));
          sum += w[c] * sr[c];
        }
        if (!(sum > 0.0)) continue;
        const double per = kg * share[k] / sum;             // kg a steradian at weight 1
        for (size_t c = 0; c < C; ++c) {
          const float add = (float)(per * w[c]);
          if (add <= 0.0f) continue;
          float& m = bl[b].kg[c];
          bl[b].T[c] = (bl[b].T[c] * m + T * add) / (m + add);
          if (fromOther) bl[b].other[c] += add;
          m += add;
        }
      }
    }
    f.blanket.assign(C * 2 * 4, 0);
    for (int b = 0; b < 2; ++b) {
      const double Rm = R[b] * toM;
      for (size_t c = 0; c < C; ++c) {
        uint16_t* o = &f.blanket[((size_t)b * C + c) * 4];
        const float m = bl[b].kg[c];
        if (m <= 0.0f) continue;
        const double thick = m / (Rm * Rm) / 2500.0;
        o[0] = (uint16_t)std::max(1L, std::lround(std::clamp((std::log10(std::max(thick, 1e-9)) + 3.0) / 9.0, 0.0, 1.0) * 65535.0));
        o[1] = (uint16_t)std::lround(std::clamp(bl[b].T[c] / 6000.0f, 0.0f, 1.0f) * 65535.0f);
        o[2] = (uint16_t)std::lround(std::clamp(bl[b].other[c] / m, 0.0f, 1.0f) * 65535.0f);
        o[3] = 65535;
      }
    }
  }
  // Each planet's shape, measured from its matter that is still whole: the
  // spread of it about its middle along its three axes, against what it was
  // when the collision began. A planet drawn out or squashed has its air drawn
  // the same (atmosphereFrag, uShape); torn matter does not count.
  float base[2]{0, 0};
  void shapeOf(Frame& f) {
    for (int b = 0; b < 2; ++b) {
      double n = 0, m[3] = {0, 0, 0}, c[6] = {0, 0, 0, 0, 0, 0};
      for (size_t i = 0; i < sim.pt.size(); ++i) {
        const Particle& a = sim.pt[i];
        if (a.body != b || a.bs >= 0.5f) continue;
        const double x = a.p.x, y = a.p.y, z = a.p.z;
        n += 1; m[0] += x; m[1] += y; m[2] += z;
        c[0] += x * x; c[1] += y * y; c[2] += z * z; c[3] += x * y; c[4] += x * z; c[5] += y * z;
      }
      if (n < 50) continue;
      for (double& v : m) v /= n;
      for (double& v : c) v /= n;
      double A[3][3] = {{c[0] - m[0] * m[0], c[3] - m[0] * m[1], c[4] - m[0] * m[2]},
                        {c[3] - m[0] * m[1], c[1] - m[1] * m[1], c[5] - m[1] * m[2]},
                        {c[4] - m[0] * m[2], c[5] - m[1] * m[2], c[2] - m[2] * m[2]}};
      if (base[b] <= 0.0f) { base[b] = (float)((A[0][0] + A[1][1] + A[2][2]) / 3.0); continue; }
      // Its axes (Jacobi), each scaled by how far its spread has gone from the start.
      double V[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
      for (int sweep = 0; sweep < 12; ++sweep)
        for (int p = 0; p < 2; ++p) for (int q = p + 1; q < 3; ++q) {
          if (std::abs(A[p][q]) < 1e-14) continue;
          const double th = 0.5 * std::atan2(2.0 * A[p][q], A[q][q] - A[p][p]), cs = std::cos(th), sn = std::sin(th);
          for (int k = 0; k < 3; ++k) { const double akp = A[k][p], akq = A[k][q]; A[k][p] = cs * akp - sn * akq; A[k][q] = sn * akp + cs * akq; }
          for (int k = 0; k < 3; ++k) { const double apk = A[p][k], aqk = A[q][k]; A[p][k] = cs * apk - sn * aqk; A[q][k] = sn * apk + cs * aqk; }
          for (int k = 0; k < 3; ++k) { const double vkp = V[k][p], vkq = V[k][q]; V[k][p] = cs * vkp - sn * vkq; V[k][q] = sn * vkp + cs * vkq; }
        }
      double s[3];
      for (int k = 0; k < 3; ++k) s[k] = std::clamp(std::sqrt(std::max(A[k][k], 0.0) / base[b]), 0.5, 1.9);
      auto S = [&](int r, int q) { return (float)(V[r][0] * s[0] * V[q][0] + V[r][1] * s[1] * V[q][1] + V[r][2] * s[2] * V[q][2]); };
      float* o = f.meta.shape[b];
      o[0] = S(0, 0); o[1] = S(1, 1); o[2] = S(2, 2); o[3] = S(0, 1); o[4] = S(0, 2); o[5] = S(1, 2);
    }
  }
  // Back to the blanket a recorded frame shows (CarryOn), to go on from.
  void blanketFrom(const uint16_t* rec) {
    const size_t C = (size_t)kBW * kBH;
    const double toM = L * 1.495978707e11;
    for (int b = 0; b < 2; ++b) {
      bl[b].kg.assign(C, 0.0f); bl[b].T.assign(C, 250.0f); bl[b].other.assign(C, 0.0f);
      const double Rm = R[b] * toM;
      for (size_t c = 0; c < C; ++c) {
        const uint16_t* o = rec + ((size_t)b * C + c) * 4;
        if (o[0] == 0) continue;
        const double thick = std::pow(10.0, o[0] / 65535.0 * 9.0 - 3.0);
        bl[b].kg[c] = (float)(thick * 2500.0 * Rm * Rm);
        bl[b].T[c] = o[1] / 65535.0f * 6000.0f;
        bl[b].other[c] = bl[b].kg[c] * (o[2] / 65535.0f);
      }
    }
  }
  // Every bit of matter that faces space shines by its heat: its area times what
  // a black body at that heat gives in visible light (the Sun's surface = 1).
  void shine(Frame& f) const {
    const double A = std::pow((double)spacing * L * 1.495978707e11, 2.0), sunA = 4.0 * M_PI * 6.957e8 * 6.957e8;
    double w = 0; dvec3 at{}, col{};
    for (size_t i = 0; i < sim.pt.size(); ++i) {
      const Particle& a = sim.pt[i];
      float T = std::max(a.us, 0.0f) * volt / kHeatCap;
      T = T / (1.0f + T / 9000.0f);
      const float m = innerOf[a.body];
      if (m > 0.0f && a.bs > 0.3f) {
        const float deep = 1.0f - getLength(from[i].p), s0 = std::clamp((deep - 0.05f) / 0.12f, 0.0f, 1.0f), s1 = std::clamp((deep - 0.1f) / 0.7f, 0.0f, 1.0f);
        T = std::max(T, 0.7f * s0 * s0 * (3 - 2 * s0) * (4300.0f + 1500.0f * s1 * s1 * (3 - 2 * s1)) * (0.55f + 0.45f * m));
      }
      if (T < 700.0f) continue;
      const double face = std::clamp(std::max(1.5 * getLength(a.n), (double)a.bs), 0.0, 1.0);
      const double e = face * std::exp(4.491 - 25924.0 / T);
      if (e <= 0) continue;
      const float t = std::min(T, 6600.0f) / 100.0f;
      const dvec3 c{1.0, std::clamp(0.39008 * std::log(t) - 0.63184, 0.0, 1.0), t <= 19.0f ? 0.0 : std::clamp(0.54321 * std::log(t - 10.0) - 1.19625, 0.0, 1.0)};
      w += e; at += dvec3(a.p) * e; col += c * e;
    }
    if (w <= 0) return;
    const double peak = std::max({col.x, col.y, col.z, 1e-30}), k = A / sunA / peak;
    // Lamps: a few rounds of k-means over the glowing matter, each starting from
    // where the last frame's lamps were, so they move smoothly with it.
    struct H { vec3 p; float e; vec3 c; float white; };
    std::vector<H> hot; hot.reserve(4096);
    for (size_t i = 0; i < sim.pt.size(); ++i) {
      const Particle& a = sim.pt[i];
      float T = std::max(a.us, 0.0f) * volt / kHeatCap;
      T = T / (1.0f + T / 9000.0f);
      const float m = innerOf[a.body];
      if (m > 0.0f && a.bs > 0.3f) {
        const float deep = 1.0f - getLength(from[i].p), s0 = std::clamp((deep - 0.05f) / 0.12f, 0.0f, 1.0f), s1 = std::clamp((deep - 0.1f) / 0.7f, 0.0f, 1.0f);
        T = std::max(T, 0.7f * s0 * s0 * (3 - 2 * s0) * (4300.0f + 1500.0f * s1 * s1 * (3 - 2 * s1)) * (0.55f + 0.45f * m));
      }
      if (T < 700.0f) continue;
      const double e = std::clamp(std::max(1.5 * getLength(a.n), (double)a.bs), 0.0, 1.0) * std::exp(4.491 - 25924.0 / T);
      if (e <= 0) continue;
      const float t = std::min(T, 6600.0f) / 100.0f;
      hot.push_back({a.p, (float)e, vec3{1.0f, (float)std::clamp(0.39008 * std::log(t) - 0.63184, 0.0, 1.0), t <= 19.0f ? 0.0f : (float)std::clamp(0.54321 * std::log(t - 10.0) - 1.19625, 0.0, 1.0)},
                     (float)std::min(4.8e6 * std::exp(-25924.0 / T), 2.0e4)});
    }
    vec3 cen[kLamps];
    if (lampWarm) for (int q = 0; q < kLamps; ++q) cen[q] = lampWas[q];
    else {
      // Along the longest spread of the glow, at even shares of its light.
      const dvec3 mu = at * (1.0 / w);
      double C[9]{};
      for (const H& h : hot) { const dvec3 d = dvec3(h.p) - mu; const double v[3]{d.x, d.y, d.z}; for (int a = 0; a < 3; ++a) for (int b = 0; b < 3; ++b) C[a*3+b] += h.e * v[a] * v[b]; }
      double ax[3]{1, 0.3, 0.1};
      for (int it = 0; it < 12; ++it) { double n[3]{}; for (int a = 0; a < 3; ++a) for (int b = 0; b < 3; ++b) n[a] += C[a*3+b] * ax[b]; const double l = std::sqrt(n[0]*n[0] + n[1]*n[1] + n[2]*n[2]) + 1e-30; for (int a = 0; a < 3; ++a) ax[a] = n[a] / l; }
      std::vector<std::pair<double, int>> ord(hot.size());
      for (size_t i = 0; i < hot.size(); ++i) { const dvec3 d = dvec3(hot[i].p) - mu; ord[i] = {d.x*ax[0] + d.y*ax[1] + d.z*ax[2], (int)i}; }
      std::sort(ord.begin(), ord.end());
      double run = 0; int q = 0;
      for (auto& [pr, i] : ord) { run += hot[i].e; while (q < kLamps && run >= w * (q + 0.5) / kLamps) cen[q++] = hot[i].p; }
      for (; q < kLamps; ++q) cen[q] = vec3(mu);
    }
    std::vector<uint8_t> who(hot.size());
    double we[kLamps]; dvec3 ap[kLamps], ac[kLamps]; double sp[kLamps];
    for (int round = 0; round < 4; ++round) {
      for (int q = 0; q < kLamps; ++q) { we[q] = 0; ap[q] = dvec3{}; ac[q] = dvec3{}; sp[q] = 0; }
      for (size_t i = 0; i < hot.size(); ++i) {
        int b = 0; float bd = 1e30f;
        for (int q = 0; q < kLamps; ++q) { const vec3 d = hot[i].p - cen[q]; const float dd = d.x*d.x + d.y*d.y + d.z*d.z; if (dd < bd) { bd = dd; b = q; } }
        who[i] = (uint8_t)b; we[b] += hot[i].e; ap[b] += dvec3(hot[i].p) * hot[i].e; ac[b] += dvec3(hot[i].c) * hot[i].e;
      }
      for (int q = 0; q < kLamps; ++q) if (we[q] > 0) cen[q] = vec3(ap[q] * (1.0 / we[q]));
    }
    double wh[kLamps]{};
    for (size_t i = 0; i < hot.size(); ++i) { const vec3 d = hot[i].p - cen[who[i]]; sp[who[i]] += hot[i].e * (d.x*d.x + d.y*d.y + d.z*d.z); wh[who[i]] += hot[i].e * hot[i].white; }
    for (int q = 0; q < kLamps; ++q) {
      f.shine.at[q] = cen[q];
      if (we[q] <= 0) continue;
      const dvec3 c = ac[q] * (1.0 / we[q]);
      const double cp = std::max({c.x, c.y, c.z, 1e-30});
      f.shine.col[q] = vec3(c * (we[q] * k * peak / cp));
      f.shine.s2[q] = (float)(sp[q] / we[q]) + spacing * spacing;
      f.shine.white[q] = (float)(wh[q] / we[q]);
    }
    for (int q = 0; q < kLamps; ++q) lampWas[q] = cen[q];
    lampWarm = true;
  }
  // Frame `at` as lamps for drawing: the eight of the glow and the flash where
  // they met (sim units from the common centre of mass; colour x light against
  // the Sun's; spread squared).
  void lamps(size_t at, dvec3* p, dvec3* c, double* s2) const {
    for (int q = 0; q <= kLamps; ++q) { p[q] = dvec3{}; c[q] = dvec3{}; s2[q] = 1.0; }
    if (at >= shines.size()) return;
    const Shine& s = shines[at];
    for (int q = 0; q < kLamps; ++q) { p[q] = dvec3(s.at[q]); c[q] = dvec3(s.col[q]) * collision::HotSqueezeShare(s.white[q]); s2[q] = s.s2[q]; }
    const Meta& m = metas[at];
    const double S = (double)R[0] + R[1];
    p[kLamps] = m.off[0] + (m.off[1] - m.off[0]) * ((double)R[0] / S);
    s2[kLamps] = 0.0625 * R[0] * R[0] + spacing * spacing;
    if (met && m.t >= metT) {
      const double fresh = std::exp(-(m.t - metT) / 1.3) * hard, a = 0.25 * R[0] * L * 1.495978707e11;
      c[kLamps] = dvec3{1.0, 0.93, 0.86} * (fresh * M_PI * a * a / (4.0 * M_PI * 6.957e8 * 6.957e8) * std::exp(4.491 - 25924.0 / 5900.0) * collision::HotSqueezeShare(2.0e4));
    }
  }
  // The light of recorded frame `at`: where its middle is (sim units, from the
  // common centre of mass) and its colour times its light against the Sun's.
  bool light(size_t at, dvec3& where, dvec3& c) const {
    if (at >= shines.size()) return false;
    const Shine& s = shines[at];
    const Meta& m = metas[at];
    c = dvec3{}; where = dvec3{};
    double w = 0;
    for (int q = 0; q < kLamps; ++q) {
      const double k = collision::HotSqueezeShare(s.white[q]), l = k * std::max({s.col[q].x, s.col[q].y, s.col[q].z});
      c += dvec3(s.col[q]) * k; where += dvec3(s.at[q]) * l; w += l;
    }
    // Where they meet, the first moments: rock at the heat of the Sun's surface,
    // over a patch a quarter of the larger one's radius across.
    if (met && m.t >= metT) {
      const double fresh = std::exp(-(m.t - metT) / 1.3) * hard;
      const double S = (double)R[0] + R[1], a = 0.25 * R[0] * L * 1.495978707e11;
      const double l = fresh * M_PI * a * a / (4.0 * M_PI * 6.957e8 * 6.957e8) * std::exp(4.491 - 25924.0 / 5900.0) * collision::HotSqueezeShare(2.0e4);
      c += dvec3{1.0, 0.93, 0.86} * l;
      where += (m.off[0] + (m.off[1] - m.off[0]) * ((double)R[0] / S)) * l;
      w += l;
    }
    if (!(w > 0.0)) return false;
    where = where * (1.0 / w);
    return true;
  }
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
int   gJobObj[2]{-1, -1}, gJobCount{0};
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
  g.from.clear(); g.body.clear(); g.mass.clear(); g.rho0.clear(); g.K.clear(); g.metas.clear(); g.shines.clear(); g.lampWarm = false;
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
    g.innerOf[k] = collision::InnerHeat(*o[k]);
  }
  g.met = false; g.massOf[0] = u.b[0].M; g.massOf[1] = u.b[1].M;
  // Rings: each a sheet of points where the ring is, on circular orbits round
  // its planet, the way the drawn ring turns (it shows no turning, being the
  // same all round). A few thousand points across all of them, shared by area.
  g.sheets.clear(); g.ringFrom.clear();
  {
    double area = 0;
    for (int k = 0; k < 2; ++k) if (o[k]->hasVisibleRings())
      for (const auto& rg : o[k]->rings) if (rg.enabled && rg.outerRadius > rg.innerRadius)
        area += (double)g.R[k] * g.R[k] * (rg.outerRadius * rg.outerRadius - rg.innerRadius * rg.innerRadius);
    int count = 0;
    for (int k = 0; k < 2 && area > 0; ++k) {
      if (!o[k]->hasVisibleRings()) continue;
      // Rings a passing body has already disturbed (ringDyn.cpp) go on as they are.
      std::vector<rings::TakeSheet> took;
      if (o[k]->simulateCollision && rings::Take(*o[k], took)) {
        for (const rings::TakeSheet& t : took) {
          if ((int)g.sheets.size() >= kMaxPlanetRings) break;
          for (size_t i = 0; i < t.pos.size(); ++i) {
            const vec3 pos = g.at[k] + vec3(t.pos[i] * (1.0 / g.L));
            g.sim.rp.push_back(pos); g.sim.rv.push_back(vec3(t.vel[i] * (g.T / g.L))); g.sim.live.push_back(t.live[i]);
            g.ringFrom.insert(g.ringFrom.end(), {pos.x, pos.y, pos.z, t.u[i]});
          }
          g.sheets.push_back(Pair::Sheet{k, t.nr, t.nt, count, t.ring});
          count += t.nr * t.nt;
        }
        continue;
      }
      for (const auto& rg : o[k]->rings) {
        if (!rg.enabled || rg.outerRadius <= rg.innerRadius || (int)g.sheets.size() >= kMaxPlanetRings) continue;
        const double a = rg.innerRadius, b = rg.outerRadius;
        const int want = (int)(12000.0 * g.R[k] * g.R[k] * (b * b - a * a) / area);
        const double aspect = 3.14159265 * (a + b) / (b - a);
        const int nr = std::clamp((int)std::lround(std::sqrt(want / aspect)), 6, 64);
        const int nt = std::clamp((int)std::lround(want / (double)nr), 64, 2048);
        Pair::Sheet sh{k, nr, nt, count, rg};
        double Rm[9]; EulerDegToMat3d(rg.orientation, Rm);
        const double d2r = 0.017453292519943295, ct = std::cos(rg.tilt * d2r), st = std::sin(rg.tilt * d2r);
        const double T[9] = {1, 0, 0, 0, ct, -st, 0, st, ct};
        double M[9];
        for (int r = 0; r < 3; ++r) for (int c = 0; c < 3; ++c) M[r*3+c] = Rm[r*3]*T[c] + Rm[r*3+1]*T[3+c] + Rm[r*3+2]*T[6+c];
        const double Rk = g.R[k];
        auto local = [&](double uu, double th) {           // as ringVert's ringPoint, in planet radii
          const double kk = 1.0 - rg.eccentricity * std::cos(th - rg.eccentricityAngle * d2r);
          const double r = (a + (b - a) * uu) * kk;
          return dvec3{r * std::cos(th), rg.warp * b * uu * uu * std::sin(th), r * std::sin(th)} + dvec3(rg.centerOffset);
        };
        for (int i = 0; i < nr; ++i) for (int j = 0; j < nt; ++j) {
          const double uu = (double)i / (nr - 1), th = 6.283185307179586 * j / nt;
          const dvec3 l = local(uu, th), l2 = local(uu, th + 1e-3);
          const dvec3 w{M[0]*l.x + M[1]*l.y + M[2]*l.z, M[3]*l.x + M[4]*l.y + M[5]*l.z, M[6]*l.x + M[7]*l.y + M[8]*l.z};
          const dvec3 w2{M[0]*l2.x + M[1]*l2.y + M[2]*l2.z, M[3]*l2.x + M[4]*l2.y + M[5]*l2.z, M[6]*l2.x + M[7]*l2.y + M[8]*l2.z};
          const double r = std::max(getLength(w), 1e-6) * Rk;
          const dvec3 along = normalize(w2 - w);
          const vec3 pos = g.at[k] + vec3(w * Rk);
          const vec3 vel = g.sim.pt.empty() ? vec3{} : vec3(along * std::sqrt(g.massOf[k] / r));
          g.sim.rp.push_back(pos); g.sim.rv.push_back(vel); g.sim.live.push_back(1);
          g.ringFrom.insert(g.ringFrom.end(), {pos.x, pos.y, pos.z, (float)uu});
        }
        count += nr * nt;
        g.sheets.push_back(sh);
      }
    }
    // Each starts with the speed of its planet's matter.
    for (const Pair::Sheet& sh : g.sheets) {
      dvec3 v{}; double m = 0;
      for (size_t i = 0; i < g.sim.pt.size(); ++i) if (g.body[i] == sh.body) { v += dvec3(g.sim.pt[i].v) * g.sim.pt[i].m; m += g.sim.pt[i].m; }
      if (m > 0) for (int i = sh.first; i < sh.first + sh.nr * sh.nt; ++i) g.sim.rv[(size_t)i] += vec3(v * (1.0 / m));
    }
  }
  g.ringRecs = g.sim.rp.empty() ? nullptr : std::make_unique<FrameStore>(g.sim.rp.size() * kRingRec * sizeof(int16_t));
  g.sim.volt = g.volt;
  {
    // Toward the brightest star, by mass^3.5 / d^2; it hardly moves over a collision.
    const dvec3 c = o[0]->physPos() + (o[1]->physPos() - o[0]->physPos()) * (m1 / mt);
    double best = 0;
    for (const PhysicsObject& s : objs) {
      if (s.shaderType != ObjectType::Star || &s == o[0] || &s == o[1]) continue;
      const dvec3 d = s.physPos() - c;
      const double d2 = d.x*d.x + d.y*d.y + d.z*d.z, l = std::pow(std::max(s.data.mass, 1e-9), 3.5) / std::max(d2, 1e-30);
      if (l > best) { best = l; g.sim.sunDir = vec3(normalize(d)); }
    }
  }
  g.recs = std::make_unique<FrameStore>(sizeof(Rec) * g.from.size());
  g.blankRecs = std::make_unique<FrameStore>((size_t)kBW * kBH * 2 * 4 * sizeof(uint16_t));
  g.bl[0] = g.bl[1] = Pair::Blanket{}; g.aloft.clear();
  { g.base[0] = g.base[1] = 0.0f; Frame f = record(g.sim, g.at, g.R); g.shine(f); g.fallout(f); g.shapeOf(f); g.keep(std::move(f)); }
  g.frameT = frameYears / g.T;
  g.active = true;
  ++g.gen; g.uploaded = -1; g.part = 1.0; g.rate = -1.0; g.expect = -1; g.ahead = true;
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

bool AirOf(const PhysicsObject& o, int lockObj, Air& a) {
  Pair& g = gPair;
  const int held = lockObj >= 0 ? (lockObj == g.obj[0] ? 0 : lockObj == g.obj[1] ? 1 : -1) : -1;
  const int k = o.renderedObject.collisionPart;
  if (!g.active || k < 0 || g.metas.empty() || o.renderedObject.collisionSteps < g.start[k]) return false;
  const size_t at = std::min((size_t)(o.renderedObject.collisionSteps - g.start[k]), g.metas.size() - 1);
  const double shownAt = g.shown(at);
  const size_t was = (size_t)shownAt, next = std::min(was + 1, g.metas.size() - 1);
  const double mixT = shownAt - (double)was;
  dvec3 now[2];
  for (int b = 0; b < 2; ++b) now[b] = g.metas[was].off[b] + (g.metas[next].off[b] - g.metas[was].off[b]) * mixT;
  // Where the body is drawn is the common centre of mass plus its matter at
  // `at` (and, with the camera going along with one of the two, that one held).
  const dvec3 com = g.metas[at].off[k] + (held >= 0 ? now[held] - g.metas[at].off[held] : dvec3{});
  a.centre = (now[k] - com) * g.L;
  a.other  = (now[1 - k] - com) * g.L;
  a.otherR = (float)(g.R[1 - k] * g.L);
  a.hit = g.met ? g.hitDir[k] : vec3(normalize(now[1 - k] - now[k]));
  a.since = g.met ? (float)(g.metas[was].t + (g.metas[next].t - g.metas[was].t) * mixT - g.metT) : -1.0f;
  a.rate = g.front(k);                          // the shock in the ground: its radii a unit of time (collision_shock.glsl)
  a.hard = g.met ? g.hard : std::clamp((float)getLength(g.metas[next].vel[1] - g.metas[next].vel[0]) / 1.2f, 0.15f, 1.0f);
  a.torn = g.metas[was].torn[k] + (g.metas[next].torn[k] - g.metas[was].torn[k]) * (float)mixT;
  a.blow = a.hard * g.R[1 - k] / g.R[k];
  for (int i = 0; i < 6; ++i) a.shape[i] = g.metas[was].shape[k][i] + (g.metas[next].shape[k][i] - g.metas[was].shape[k][i]) * (float)mixT;
  return true;
}

bool Outline(const PhysicsObject& o, int lockObj, std::vector<dvec3>& off) {
  off.clear();
  Pair& g = gPair;
  const int held = lockObj >= 0 ? (lockObj == g.obj[0] ? 0 : lockObj == g.obj[1] ? 1 : -1) : -1;
  const int k = o.renderedObject.collisionPart;
  if (!g.active || k < 0 || g.metas.empty() || !g.recs || o.renderedObject.collisionSteps < g.start[k]) return false;
  const size_t at = std::min((size_t)(o.renderedObject.collisionSteps - g.start[k]), g.metas.size() - 1);
  const double shownAt = g.shown(at);
  const size_t was = (size_t)shownAt, next = std::min(was + 1, g.metas.size() - 1);
  const double mixT = shownAt - (double)was;
  if (next >= g.recs->totalFrames()) return false;
  dvec3 now[2];
  for (int b = 0; b < 2; ++b) now[b] = g.metas[was].off[b] + (g.metas[next].off[b] - g.metas[was].off[b]) * mixT;
  // Placed as AirOf places the air, so outline, air and matter agree.
  const dvec3 com = g.metas[at].off[k] + (held >= 0 ? now[held] - g.metas[at].off[held] : dvec3{});
  const Rec* r0 = (const Rec*)g.recs->get(was);
  const Rec* r1 = (const Rec*)g.recs->get(next);
  const size_t N = g.body.size();
  const double reach2 = 1.6 * 1.6 * (double)g.R[k] * g.R[k];      // flung matter well clear of it is not the planet
  size_t n = 0;
  for (size_t i = 0; i < N; ++i) n += g.body[i] == k;
  const size_t step = std::max<size_t>(n / 600, 1);
  size_t seen = 0;
  for (size_t i = 0; i < N; ++i) {
    if (g.body[i] != k || (seen++ % step) != 0) continue;
    const dvec3 p{r0[i].p[0] + (r1[i].p[0] - r0[i].p[0]) * mixT, r0[i].p[1] + (r1[i].p[1] - r0[i].p[1]) * mixT, r0[i].p[2] + (r1[i].p[2] - r0[i].p[2]) * mixT};
    const dvec3 d = p - now[k];
    if (d.x * d.x + d.y * d.y + d.z * d.z > reach2) continue;
    off.push_back((p - com) * g.L);
  }
  return off.size() >= 3;
}

bool Glow(const PhysicsObject& o, dvec3& off, vec3& col) {
  Pair& g = gPair;
  const int k = o.renderedObject.collisionPart;
  if (!g.active || k < 0 || o.shownSteps < g.start[k] || g.shines.empty()) return false;
  const size_t at = std::min<size_t>(o.shownSteps - g.start[k], g.shines.size() - 1);
  dvec3 where, c;
  if (!g.light(at, where, c)) return false;
  off = (where - g.metas[at].off[k]) * g.L;
  col = c;
  return true;
}

void CarryOn(std::vector<PhysicsObject>& objs) {
  ImpactsCarryOn(objs);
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
    p.u = s * s * kUMax; p.us = p.u; p.sh = p.ss = c.shock / 255.0f * (c.shock / 255.0f); p.broken = p.bs = c.broken / 255.0f; unpackQ(c.q, p.q);
    const float ax = c.axis[0] / 127.0f, ay = c.axis[1] / 127.0f, az = c.axis[2] / 127.0f, l2 = std::exp2(c.longer / 255.0f * 6.0f) - 1.0f;
    const float nb[6] = {1 + l2*ax*ax, l2*ax*ay, l2*ax*az, 1 + l2*ay*ay, l2*ay*az, 1 + l2*az*az};
    std::memcpy(p.b, nb, sizeof nb);
  }
  f.rec = std::move(now);
  if (g.ringRecs && !g.sim.rp.empty()) {
    // Places as shown; speeds from the step before (they are not recorded).
    const int16_t* a = (const int16_t*)g.ringRecs->get(at);
    const int16_t* b = (const int16_t*)g.ringRecs->get(at > 0 ? at - 1 : at);
    const float dt = at > 0 ? (float)(g.metas[at].t - g.metas[at - 1].t) : 1.0f;
    for (size_t i = 0; i < g.sim.rp.size(); ++i) {
      const int16_t* x = a + i * kRingRec; const int16_t* y = b + i * kRingRec;
      const vec3 p{x[0] / 32767.0f * kRingBox, x[1] / 32767.0f * kRingBox, x[2] / 32767.0f * kRingBox};
      const vec3 q{y[0] / 32767.0f * kRingBox, y[1] / 32767.0f * kRingBox, y[2] / 32767.0f * kRingBox};
      g.sim.rp[i] = p; g.sim.rv[i] = at > 0 ? (p - q) * (1.0f / std::max(dt, 1e-6f)) : g.sim.rv[i];
      g.sim.live[i] = x[3] > 0;
      if (i < g.sim.rLife.size()) { g.sim.rLife[i] = x[3] / 32767.0f; g.sim.rDust[i] = x[5] / 32767.0f; g.sim.rHeat[i] = x[6] * 2.0f; }
    }
    f.ring.assign(a, a + g.sim.rp.size() * kRingRec);
    g.ringRecs->clear();
  }
  if (g.blankRecs && at < g.blankRecs->totalFrames()) {
    const uint16_t* b = (const uint16_t*)g.blankRecs->get(at);
    g.blanketFrom(b);
    f.blanket.assign(b, b + (size_t)kBW * kBH * 2 * 4);
    g.blankRecs->clear();
  }
  g.aloft.clear();
  if (f.meta.t < g.metT) g.met = false;
  g.recs->clear(); g.metas.clear(); g.shines.clear(); g.lampWarm = false;
  g.keep(f, f.meta.t);
  for (int k = 0; k < 2; ++k) {
    PhysicsObject& o = objs[(size_t)g.obj[k]];
    g.at[k] = f.meta.off[k];
    g.start[k] = 0;
    o.collCom = o.physPos() - f.meta.off[k] * g.L;
    o.collComVel = o.data.velocity - f.meta.vel[k] * (g.L / g.T);
  }
  g.uploaded = -1; ++g.gen; g.part = 1.0; g.rate = -1.0; g.expect = -1;
  g.frameT = -1.0;          // Pace gives it the step there is now
}

float InnerHeat(const PhysicsObject& o) {
  if (o.innerHeat >= 0.0f) return std::min(o.innerHeat, 1.0f);
  if (o.surface.enabled && o.surface.bands > 0.5f) return 0.0f;
  const double r = o.visualRadius / 4.26e-5, dense = o.data.mass / units::kEarthMass / std::max(r * r * r, 1e-12);      // against the Earth
  if (r > 2.5 || (r > 1.2 && dense < 0.35)) return 0.0f;
  return (float)std::clamp(std::pow(r, 0.9), 0.0, 1.0);
}

// What the pair is drawn with from each planet: its pictures, clouds and rock.
// Set on the frame a collision begins too, or that frame is drawn with what
// was left from before (flat colours, or another collision's pictures).
static void dress(Pair& g, const std::vector<PhysicsObject>& objs) {
  for (int k = 0; k < 2; ++k) {
    const PhysicsObject& o = objs[(size_t)g.obj[k]];
    g.skin[k] = {o.renderedObject.textureLoaded() ? o.renderedObject.textureHandle() : 0,
                 o.renderedObject.normalMapHandle(), o.normalMapStrength, o.data.color, InnerHeat(o),
                 o.renderedObject.rtCloudP0, o.renderedObject.rtCloudP1};
    // Its rock: the picture's average, but basalt for a world of sea.
    vec3 c = o.renderedObject.meanColor;
    if (c.x + c.y + c.z <= 0.0f) c = o.data.color;
    g.rock[k] = c.z > std::max(c.x, c.y) ? vec3{0.22f, 0.21f, 0.20f} : c * 0.8f;
  }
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
    dress(g, objs);
    if (g.frameT != dt / g.T) {                // a new step: the recording went with the old one
      g.stop();
      g.frameT = dt / g.T;
      g.run();
    }
    const long at = (long)objs[(size_t)g.obj[0]].shownSteps - (long)g.start[0];
    if (at != g.expect) g.part = 1.0;          // moved by something else: the timeline, a reset
    g.expect = at;
    if (r.paused) return wanted;
    if (r.playingForward != g.ahead) { g.ahead = r.playingForward; g.part = 1.0; }
    const long left = (long)g.metas.size() - 1 + g.waiting() - at;        // worked out and not yet shown
    if (r.IsRecording() || r.ExploreRecording()) {
      g.part = 1.0; g.rate = -1.0;
      const int n = g.ahead ? (int)std::clamp(left, 0l, (long)wanted) : wanted;
      g.expect = at + (g.ahead ? n : -n);
      return n;
    }
    // Slower as the worker falls behind, by degrees: a steady slower pace in
    // place of stops and jumps.
    double want = r.framesPerTickExact;
    if (g.ahead) want *= std::clamp(((double)left + 1.0 - g.part) / (0.6 * kAhead), 0.0, 1.0);
    g.rate = g.rate < 0.0 ? want : g.rate + (want - g.rate) * 0.12;
    const double to = g.part + g.rate;
    long n = std::max(0l, (long)std::ceil(to - 1e-6) - 1);
    if (g.ahead && n > left) { n = std::max(left, 0l); g.part = 1.0; }
    else g.part = std::clamp(to - (double)n, 0.0, 1.0);
    g.expect = g.ahead ? at + n : std::max(at - n, 0l);
    return (int)n;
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
  if (ImpactSized(objs[(size_t)at[0]], objs[(size_t)at[1]])) return ImpactPace(objs, clouds, r, wanted, at[0], at[1]);
  if (objs[(size_t)at[0]].data.mass < objs[(size_t)at[1]].data.mass) std::swap(at[0], at[1]);
  const Units u = unitsFor(objs[(size_t)at[0]], objs[(size_t)at[1]]);
  if (gJobOn && (gJobObj[0] != at[0] || gJobObj[1] != at[1] || gJobCount != r.collisionParticles)) { gJob.wait(); gJobOn = false; }
  if (!gJobOn) {
    gJobOn = true; gJobCount = r.collisionParticles; gJobObj[0] = at[0]; gJobObj[1] = at[1];
    gJob = std::async(std::launch::async, prepare, u, r.collisionParticles);
  }
  // The step is the user's: it is never brought down. The simulation divides
  // each recorded step as finely as it needs. What must not happen is a step
  // that carries the two past each other, so once the next one would bring
  // them within reach the collision begins from where they are.
  if (bestD > 1.25 * bestS) {
    const double room = (bestD - 1.15 * bestS) / std::max(bestV * dt, 1e-30);
    if (room >= 1.0) return std::clamp(wanted, 1, (int)std::min(room, 1e9));
  }
  if (gJob.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return 0;
  g.obj[0] = at[0]; g.obj[1] = at[1];
  gJobOn = false;
  begin(objs, gJob.get(), u, dt);
  dress(g, objs);
  return 0;
}

}  // namespace collision

// ── Drawing ─────────────────────────────────────────────────────────────────
bool Renderer::DrawCollision(RenderedObject& ro) {
  Pair& g = gPair;
  const int k = ro.collisionPart;
  if (!g.active || k < 0 || g.metas.empty() || ro.collisionSteps < g.start[k]) return false;      // still whole at this frame
  if (k != 0 || rayTracerView) return true;        // the first of the two draws them both

  static GLuint prog = 0, progLay = 0, vao = 0, bufFrom = 0, bufNow = 0, bufWas = 0, bufList = 0;
  static bool failed = false;
  if (failed) return false;
  if (!prog) {
    auto build = [](const char* frag) -> GLuint {
      GLuint vs = compileShaderFromFile("src/shaders/collisionVert.glsl", GL_VERTEX_SHADER);
      GLuint fs = compileShaderFromFile(frag, GL_FRAGMENT_SHADER);
      GLuint p = 0; GLint ok = 0;
      if (vs && fs) {
        p = glCreateProgram();
        glAttachShader(p, vs); glAttachShader(p, fs); glLinkProgram(p);
        glGetProgramiv(p, GL_LINK_STATUS, &ok);
        if (!ok) { char log[2048]; glGetProgramInfoLog(p, sizeof log, nullptr, log); std::cerr << "[collision] " << log << "\n"; glDeleteProgram(p); p = 0; }
      }
      if (vs) glDeleteShader(vs);
      if (fs) glDeleteShader(fs);
      return p;
    };
    prog = build("src/shaders/collisionFrag.glsl");
    progLay = build("src/shaders/collisionLayFrag.glsl");
    if (!prog || !progLay) { failed = true; return false; }
    glGenVertexArrays(1, &vao); glGenBuffers(1, &bufFrom); glGenBuffers(1, &bufNow); glGenBuffers(1, &bufWas); glGenBuffers(1, &bufList);
  }
  GLint vp[4]; glGetIntegerv(GL_VIEWPORT, vp);
  const size_t at = std::min((size_t)(ro.collisionSteps - g.start[0]), g.metas.size() - 1);
  const size_t N = g.from.size();
  const double shownAt = g.shown(at);
  const size_t was = (size_t)shownAt, next = std::min(was + 1, g.metas.size() - 1);
  const double mixT = shownAt - (double)was;
  if (g.uploadedGen != g.gen) {
    std::vector<float> v; v.reserve(N * 8);
    for (const Origin& o : g.from) { v.insert(v.end(), {o.p.x, o.p.y, o.p.z, o.seed, o.body, 0, 0, 0}); }
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, bufFrom);
    glBufferData(GL_SHADER_STORAGE_BUFFER, (GLsizeiptr)(v.size() * 4), v.data(), GL_STATIC_DRAW);
    g.uploadedGen = g.gen; g.uploaded = g.uploadedWas = -1;
  }
  if (g.uploadedWas != (long)was) {
    if (g.uploaded == (long)was) { std::swap(bufNow, bufWas); g.uploaded = -1; }
    else {
      glBindBuffer(GL_SHADER_STORAGE_BUFFER, bufWas);
      glBufferData(GL_SHADER_STORAGE_BUFFER, (GLsizeiptr)(sizeof(Rec) * N), g.recs->get(was), GL_STREAM_DRAW);
    }
    g.uploadedWas = (long)was; g.fresh = true;
  }
  if (g.uploaded != (long)next) {
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, bufNow);
    glBufferData(GL_SHADER_STORAGE_BUFFER, (GLsizeiptr)(sizeof(Rec) * N), g.recs->get(next), GL_STREAM_DRAW);
    // Only what can be seen, not the buried. First some of the loose ones for
    // the dust between, then every particle's body, then the bits of the loose
    // ones a size class at a time, so a view can stop early.
    const Rec* rc = (const Rec*)g.recs->get(next);
    static std::vector<uint32_t> list, loose; list.clear(); loose.clear();
    auto shown = [&](const Rec& q) { const int n2 = q.n[0]*q.n[0] + q.n[1]*q.n[1] + q.n[2]*q.n[2]; return n2 > 230 || q.x < (uint16_t)(0.8f / kXMax * 65535.0f); };
    for (size_t i = 0; i < N; ++i) if (rc[i].broken > 31 && (rc[i].x < (uint16_t)(0.62f / kXMax * 65535.0f) || rc[i].n[0]*rc[i].n[0] + rc[i].n[1]*rc[i].n[1] + rc[i].n[2]*rc[i].n[2] > 165)) loose.push_back((uint32_t)i);
    static std::vector<uint32_t> raised; raised = loose;
    const double since = g.met ? g.metas[next].t - g.metT : -1.0;
    if (since > 0.0 && since < 6.0)
      for (size_t i = 0; i < N; ++i) {
        const Rec& q = rc[i];
        if (q.broken > 31 || q.n[0]*q.n[0] + q.n[1]*q.n[1] + q.n[2]*q.n[2] <= 420) continue;
        const int b = g.body[i];
        const double age = since - getLength(g.from[i].p - g.metAt[b]) / g.front(b);
        if (age > 0.0 && age < 2.5) raised.push_back((uint32_t)i);
      }
    g.hazeOf = std::max(1, (int)(N / 5000));            // the same ones all the way through
    for (uint32_t i : raised) if ((int)(i % (uint32_t)g.hazeOf) == 0) list.push_back(i * 64u);
    // And the haze that stands for all the matter too fine to be drawn: along
    // the way the loose pieces fly (1), and rising off what is torn (2), and lying on it (3).
    for (uint32_t i : loose) if ((int)(i % (uint32_t)g.hazeOf) == 0) { for (uint32_t k = 1; k <= 3; ++k) list.push_back(i * 64u + k); }
    g.haze = (int)list.size();
    for (size_t i = 0; i < N; ++i) if (shown(rc[i])) list.push_back((uint32_t)i * 64u);
    // Then the inside, so that a gap in the surface shows the rock under it and
    // not the far side. Last, so that nearly all of it is thrown out by depth.
    for (size_t i = 0; i < N; ++i) if (!shown(rc[i])) list.push_back((uint32_t)i * 64u + 63u);
    g.whole = (int)list.size() - g.haze;
    g.wholeList.assign(list.begin() + g.haze, list.end());
    g.loose = (int)loose.size();
    g.bits = std::clamp(190000.0f / (float)std::max(g.loose, 1), 5.0f, 56.0f);
    for (int q = 1; q <= (int)std::ceil(g.bits); ++q) for (uint32_t i : loose) list.push_back(i * 64u + (uint32_t)q);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, bufList);
    glBufferData(GL_SHADER_STORAGE_BUFFER, (GLsizeiptr)(std::max<size_t>(list.size(), 1) * 4), list.data(), GL_STREAM_DRAW);
    g.uploaded = (long)next; g.fresh = true;
  }
  glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);

  // The common centre of mass from the camera, in double; the rest is in the
  // larger planet's radii, which floats hold easily.
  dvec3 offNow[2];
  for (int b = 0; b < 2; ++b) offNow[b] = g.metas[was].off[b] + (g.metas[next].off[b] - g.metas[was].off[b]) * mixT;
  // A camera that goes along with one of the two keeps that one still.
  const int held1 = exploreLockObj >= 0 ? (exploreLockObj == g.obj[0] ? 0 : exploreLockObj == g.obj[1] ? 1 : -1) : -1;
  const dvec3 off = (g.metas[at].off[0] + (held1 >= 0 ? offNow[held1] - g.metas[at].off[held1] : dvec3{})) * g.L;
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

  // Bits finer than a pixel are not drawn.
  const float pix = (float)(2.0 * std::tan(zoom * M_PI / 360.0) / std::max(vp[3], 1));
  const float away = std::max(std::sqrt(vc[0]*vc[0] + vc[1]*vc[1] + vc[2]*vc[2]), 0.5f);
  const float bits = std::min(g.bits, g.spacing / (away * pix) * 2.0f);

  glUseProgram(prog);
  auto U = [&](const char* n) { return glGetUniformLocation(prog, n); };
  glUniformMatrix4fv(U("uProj"), 1, GL_FALSE, proj);
  glUniformMatrix3fv(U("uViewRot"), 1, GL_TRUE, camMatrix);
  glUniform3fv(U("uCentre"), 1, vc);
  glUniform1f(U("uUnit"), (float)g.L);
  glUniform1f(U("uSpacing"), g.spacing);
  glUniform2f(U("uRadius"), g.R[0], g.R[1]);
  glUniform1f(U("uHeat"), g.volt / kHeatCap);
  glUniform1f(U("uPix"), pix);
  glUniform1f(U("uBits"), bits);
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
  glUniform2f(U("uInner"), g.skin[0].inner, g.skin[1].inner);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 10, bufFrom);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 11, bufNow);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 12, bufList);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 13, bufWas);
  glUniform1f(U("uMixT"), (float)mixT);
  glBindVertexArray(vao);

  const float since = g.met ? (float)(g.metas[was].t + (g.metas[next].t - g.metas[was].t) * mixT - g.metT) : -1.0f;
  auto shock = [&](GLuint pr) {
    auto U = [&](const char* n) { return glGetUniformLocation(pr, n); };
    float h[8];
    for (int b = 0; b < 2; ++b) {
      h[b*4] = g.metAt[b].x; h[b*4+1] = g.metAt[b].y; h[b*4+2] = g.metAt[b].z;
      h[b*4+3] = g.blow(b);
    }
    glUniform4fv(U("uHit"), 2, h);
    glUniform2f(U("uFront"), g.front(0), g.front(1));
    glUniform1f(U("uSince"), since);
  };
  shock(prog);
  // The glare where they touch, in view space: between the two as they are now.
  float flash[3], mid[6];
  for (int a = 0; a < 3; ++a) {
    const dvec3& o0 = offNow[0]; const dvec3& o1 = offNow[1];
    const double f = g.R[0] / (double)(g.R[0] + g.R[1]);
    const double V[3] = {gViewRotD[a*3], gViewRotD[a*3+1], gViewRotD[a*3+2]};
    const double c0 = V[0]*o0.x + V[1]*o0.y + V[2]*o0.z, c1 = V[0]*o1.x + V[1]*o1.y + V[2]*o1.z;
    mid[a] = vc[a] + (float)c0; mid[3+a] = vc[a] + (float)c1;
    flash[a] = vc[a] + (float)(c0 + (c1 - c0) * f);
  }
  glUniform3fv(U("uHeart"), 1, mid);
  // The hot matter's own light on the rest of it, between the two recorded frames.
  float glowAt[3*(kLamps+1)]{}, glowCol[3*(kLamps+1)]{}, glowS2[kLamps+1]{};
  {
    dvec3 p0[kLamps+1], c0[kLamps+1], p1[kLamps+1], c1[kLamps+1]; double a0[kLamps+1], a1[kLamps+1];
    g.lamps(was, p0, c0, a0); g.lamps(next, p1, c1, a1);
    const double k = std::exp2((double)hotMatterStops) / (g.L * g.L);
    for (int q = 0; q <= kLamps; ++q) {
      const bool z0 = c0[q].x + c0[q].y + c0[q].z <= 0, z1 = c1[q].x + c1[q].y + c1[q].z <= 0;
      const dvec3 w = z0 ? p1[q] : z1 ? p0[q] : p0[q] + (p1[q] - p0[q]) * mixT;
      const dvec3 c = c0[q] + (c1[q] - c0[q]) * mixT;
      for (int a = 0; a < 3; ++a) glowAt[q*3+a] = vc[a] + (float)(gViewRotD[a*3]*w.x + gViewRotD[a*3+1]*w.y + gViewRotD[a*3+2]*w.z);
      glowCol[q*3] = (float)(c.x * k); glowCol[q*3+1] = (float)(c.y * k); glowCol[q*3+2] = (float)(c.z * k);
      glowS2[q] = (float)(a0[q] + (a1[q] - a0[q]) * mixT);
    }
  }

  // Into pictures of their own: first the front surface, set back a little;
  // then everything that lies in front of that is added up by weight, so
  // neighbours melt into each other; then lit and laid into the scene.
  struct Target { int w{0}, h{0}; GLuint fbo{0}, tex[4]{}, mistFbo{0}, farFbo{0}, far{0}, mist{0}; };
  static Target targets[2];
  const int tw = std::max(vp[2] * 2 / 3, 1), thh = std::max(vp[3] * 2 / 3, 1);      // soft matter: drawn smaller, laid on smoothly
  // Close up each piece covers much of the view and is smooth over it, so the
  // sum is drawn smaller still: what is fine is put on when it is laid in.
  float share = 1.0f;
  {
    const Rec* rc = (const Rec*)g.recs->get(next);
    const float r = 1.5f * g.spacing, sx = 1.0f / proj[0], sy = 1.0f / proj[5];
    double fill = 0, across = 0; int seen = 0;
    for (size_t i = 0; i < N; i += 2) {
      const Rec& q = rc[i];
      if (q.n[0]*q.n[0] + q.n[1]*q.n[1] + q.n[2]*q.n[2] <= 230 && q.x >= (uint16_t)(0.8f / kXMax * 65535.0f)) continue;
      float C[3];
      for (int a = 0; a < 3; ++a) C[a] = vc[a] + (float)(gViewRotD[a*3]*q.p[0] + gViewRotD[a*3+1]*q.p[1] + gViewRotD[a*3+2]*q.p[2]);
      const float d = -C[2];
      if (d < 0.2f * r || std::abs(C[0]) > d * sx + r || std::abs(C[1]) > d * sy + r) continue;
      const float pr = r / (d * pix);
      across += pr; ++seen;
      fill += 2.0 * std::min(3.1416 * pr * pr, (double)vp[2] * vp[3]);
    }
    share = std::clamp((float)std::sqrt(1.6e6 / std::max(fill * 4.0 / 9.0, 1.0)), 0.27f, 1.0f);
    // Never so small that a piece is only a few pixels wide: spray would go blocky.
    if (seen) share = std::max(share, std::min(1.0f, 20.0f / (float)(across / seen)));
  }
  {                                                    // in steps: a size that crept would make everything shimmer
    static std::map<int, float> held;
    float& h = held[tw];
    if (h <= 0.0f || share < h * 0.80f || share > h * 1.30f || share == 1.0f) h = share;
    share = h;
  }
  // The small second view mostly shows what the main one just did: one picture does for both.
  struct Seen { double at{-1}; float m[16 + 9 + 3]{}; int ti{-1}, sw{0}, sh{0}; const void* of{nullptr}; };
  static Seen seen;
  Seen now; now.at = shownAt; now.of = (const void*)g.recs.get();
  for (int a = 0; a < 16; ++a) now.m[a] = proj[a];
  for (int a = 0; a < 9; ++a)  now.m[16 + a] = camMatrix[a];
  for (int a = 0; a < 3; ++a)  now.m[25 + a] = vc[a];
  const int wantW = std::max((int)(tw * share), 1);
  bool again = seen.ti >= 0 && seen.at == now.at && seen.of == now.of && seen.sw >= wantW * 3 / 4 && !g.fresh;
  for (int a = 0; a < 28 && again; ++a) again = std::abs(seen.m[a] - now.m[a]) <= (a < 16 ? 4e-3f : 1e-6f) * std::abs(now.m[a]);      // the views differ by a pixel in shape
  g.fresh = false;
  const int sw = again ? seen.sw : std::max((int)(tw * share), 1), sh = again ? seen.sh : std::max((int)(thh * share), 1);
  static int lastT = 0;
  int ti = -1;
  if (again) ti = seen.ti;
  else for (int i = 0; i < 2; ++i) if (targets[i].w == tw && targets[i].h == thh) ti = i;
  GLint sceneFbo = 0; glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &sceneFbo);
  GLint readFbo = 0;  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &readFbo);
  if (ti < 0) {
    ti = 1 - lastT;
    Target& t = targets[ti];
    if (t.fbo) { glDeleteFramebuffers(1, &t.fbo); glDeleteTextures(4, t.tex); glDeleteFramebuffers(1, &t.mistFbo); glDeleteTextures(1, &t.mist); glDeleteFramebuffers(1, &t.farFbo); glDeleteTextures(1, &t.far); }
    t.w = tw; t.h = thh;
    glGenFramebuffers(1, &t.fbo); glGenTextures(4, t.tex);
    glBindFramebuffer(GL_FRAMEBUFFER, t.fbo);
    const GLenum fmt[4] = {GL_RGBA16F, GL_RGBA16F, GL_RGBA16F, GL_DEPTH_COMPONENT32F};
    for (int a = 0; a < 4; ++a) {
      glBindTexture(GL_TEXTURE_2D, t.tex[a]);
      glTexStorage2D(GL_TEXTURE_2D, a < 3 ? 1 + (int)std::floor(std::log2((float)std::max({t.w, t.h, 1}))) : 1, fmt[a], std::max(t.w, 1), std::max(t.h, 1));
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, a < 3 ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, a < 3 ? GL_LINEAR : GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      glFramebufferTexture2D(GL_FRAMEBUFFER, a < 3 ? GL_COLOR_ATTACHMENT0 + a : GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, t.tex[a], 0);
    }
    const GLenum all[3] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1, GL_COLOR_ATTACHMENT2};
    glDrawBuffers(3, all);
    glGenFramebuffers(1, &t.mistFbo); glGenTextures(1, &t.mist);
    glBindTexture(GL_TEXTURE_2D, t.mist);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA16F, std::max(t.w / 2, 1), std::max(t.h / 2, 1));
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindFramebuffer(GL_FRAMEBUFFER, t.mistFbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.mist, 0);
    glGenFramebuffers(1, &t.farFbo); glGenTextures(1, &t.far);      // where there is matter, and how far off, to be read blurred
    glBindTexture(GL_TEXTURE_2D, t.far);
    const int fw = std::max(t.w / 2, 1), fh = std::max(t.h / 2, 1);
    glTexStorage2D(GL_TEXTURE_2D, 1 + (int)std::floor(std::log2((float)std::max(fw, fh))), GL_RG16F, fw, fh);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindFramebuffer(GL_FRAMEBUFFER, t.farFbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.far, 0);
    glBindTexture(GL_TEXTURE_2D, g.skin[0].tex);       // back on unit 0
  }
  lastT = ti;
  const Target& t = targets[ti];
  GLboolean depthMask = GL_TRUE; glGetBooleanv(GL_DEPTH_WRITEMASK, &depthMask);
  const GLboolean blend = glIsEnabled(GL_BLEND);
  const GLboolean cut = glIsEnabled(GL_SCISSOR_TEST);
  if (cut) glDisable(GL_SCISSOR_TEST);

  const float none4[4] = {0, 0, 0, 0};
  now.ti = ti; now.sw = sw; now.sh = sh; seen = now;
  if (!again) {
  glBindFramebuffer(GL_FRAMEBUFFER, t.fbo);
  glUniform1f(U("uPix"), pix * (float)vp[3] / (float)sh * (share < 0.999f ? 1.0f : 0.667f));
  glViewport(0, 0, sw, sh);
  glDepthMask(GL_TRUE);
  const float far1 = 0.0f;
  glClearBufferfv(GL_COLOR, 0, none4); glClearBufferfv(GL_COLOR, 1, none4); glClearBufferfv(GL_COLOR, 2, none4); glClearBufferfv(GL_DEPTH, 0, &far1);
  GLsizei count = 0;
  float eye[3];                                        // the camera, where the pieces are measured from
  for (int a = 0; a < 3; ++a) eye[a] = -(float)(gViewRotD[a]*vc[0] + gViewRotD[3+a]*vc[1] + gViewRotD[6+a]*vc[2]);
  {                                                    // nearest first, so what is hidden is thrown out before it is worked out
    const Rec* rc = (const Rec*)g.recs->get(next);
    static std::vector<std::pair<float, uint32_t>> order; order.clear();
    static std::vector<uint32_t> sorted; sorted.clear();
    for (uint32_t code : g.wholeList) {
      const Rec& q = rc[code >> 6];
      if ((code & 63u) && q.n[0]*q.n[0] + q.n[1]*q.n[1] + q.n[2]*q.n[2] <= 25) {      // the deep inside only round a camera that is in it
        const float x = eye[0] - q.p[0], y = eye[1] - q.p[1], w = eye[2] - q.p[2], in = 9.0f * g.spacing;
        if (x*x + y*y + w*w > in * in) continue;
      }
      order.push_back({-(float)(gViewRotD[6]*q.p[0] + gViewRotD[7]*q.p[1] + gViewRotD[8]*q.p[2]) + ((code & 63u) ? 4.5f * g.spacing : 0.0f), code});
    }
    std::sort(order.begin(), order.end());
    for (const auto& o : order) sorted.push_back(o.second);
    count = (GLsizei)sorted.size() * 6;
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, bufList);
    glBufferSubData(GL_SHADER_STORAGE_BUFFER, (GLintptr)g.haze * 4, (GLsizeiptr)(sorted.size() * 4), sorted.data());
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
  }
  glDisable(GL_BLEND);
  glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
  glUniform1i(U("uMode"), 0);
  glDrawArrays(GL_TRIANGLES, g.haze * 6, count);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glDepthMask(GL_FALSE);
  glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE);
  glUniform1i(U("uMode"), 1);
  glActiveTexture(GL_TEXTURE8); glBindTexture(GL_TEXTURE_2D, t.tex[3]); glActiveTexture(GL_TEXTURE0);
  glUniform1i(U("uSurface"), 8);
  glTextureBarrier();                                  // read only, while it is also what is tested against
  glDrawArrays(GL_TRIANGLES, g.haze * 6, count);
  for (int a = 0; a < 3; ++a) { glBindTexture(GL_TEXTURE_2D, t.tex[a]); glGenerateMipmap(GL_TEXTURE_2D); }      // what torn matter is blurred from
  {
    const GLboolean deep = glIsEnabled(GL_DEPTH_TEST);
    glDisable(GL_DEPTH_TEST); glDisable(GL_BLEND);
    glBindFramebuffer(GL_FRAMEBUFFER, t.farFbo);
    glClearBufferfv(GL_COLOR, 0, none4);
    glViewport(0, 0, std::max(sw / 2, 1), std::max(sh / 2, 1));
    glUseProgram(progLay);
    glActiveTexture(GL_TEXTURE3); glBindTexture(GL_TEXTURE_2D, t.tex[3]); glActiveTexture(GL_TEXTURE0);
    glUniform1i(glGetUniformLocation(progLay, "uDepth"), 3);
    glUniform1i(glGetUniformLocation(progLay, "uStage"), 2);
    glUniform3f(glGetUniformLocation(progLay, "uBack"), proj[10], proj[14], 1.0f / (float)g.L);
    for (int u = 0; u < 4; ++u) { const char* n[4] = {"uAlbedo", "uNormal", "uPlace", "uMist"}; glUniform1i(glGetUniformLocation(progLay, n[u]), 9); }      // not the one written to
    glUniform1i(glGetUniformLocation(progLay, "uFar"), 9);
    glActiveTexture(GL_TEXTURE9); glBindTexture(GL_TEXTURE_2D, 0); glActiveTexture(GL_TEXTURE0);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindTexture(GL_TEXTURE_2D, t.far); glGenerateMipmap(GL_TEXTURE_2D);
    if (deep) glEnable(GL_DEPTH_TEST);
  }
  }

  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)sceneFbo);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)readFbo);
  glViewport(vp[0], vp[1], vp[2], vp[3]);
  if (cut) glEnable(GL_SCISSOR_TEST);
  glDisable(GL_BLEND);
  glDepthMask(GL_TRUE);
  auto lit = [&](GLuint pr) {
    auto U = [&](const char* n) { return glGetUniformLocation(pr, n); };
    glUniform1i(U("uLightCount"), nl);
    glUniform3fv(U("uLightDir"), 8, lp);
    glUniform3fv(U("uLightCol"), 8, lc);
    glUniform1i(U("uRealistic"), realisticRasterView ? 1 : 0);
    glUniform1f(U("uHotGain"), std::exp2(hotMatterStops));
    glUniform1f(U("uHotSqueeze"), 1.0f - hotMatterRange);
    glUniform3fv(U("uGlowAt"), kLamps + 1, glowAt);
    glUniform3fv(U("uGlowCol"), kLamps + 1, glowCol);
    glUniform1fv(U("uGlowS2"), kLamps + 1, glowS2);
    glUniformMatrix3fv(U("uViewRot"), 1, GL_TRUE, camMatrix);
  };
  glUseProgram(progLay);
  lit(progLay);
  auto V = [&](const char* n) { return glGetUniformLocation(progLay, n); };
  const int unit[4] = {0, 1, 2, 3};
  for (int a = 0; a < 4; ++a) { glActiveTexture(GL_TEXTURE0 + unit[a]); glBindTexture(GL_TEXTURE_2D, t.tex[a]); }
  glActiveTexture(GL_TEXTURE0);
  glActiveTexture(GL_TEXTURE9); glBindTexture(GL_TEXTURE_2D, t.far); glActiveTexture(GL_TEXTURE0); glUniform1i(V("uFar"), 9);
  glUniform1i(V("uAlbedo"), 0); glUniform1i(V("uNormal"), 1); glUniform1i(V("uPlace"), 2); glUniform1f(V("uSpacing"), g.spacing); glUniform1i(V("uDepth"), 3);
  shock(progLay);
  glUniform3f(V("uBack"), proj[10], proj[14], 1.0f / (float)g.L);
  glUniform1f(V("uPix"), pix);
  glUniform3fv(V("uFlash"), 1, flash);
  glUniform3fv(V("uMid"), 2, mid);
  glUniform2f(V("uShare"), (float)sw / (float)t.w, (float)sh / (float)t.h);
  for (int b = 0; b < 2; ++b) { glActiveTexture(GL_TEXTURE4 + b); glBindTexture(GL_TEXTURE_2D, g.skin[b].tex); }
  glActiveTexture(GL_TEXTURE0);
  glUniform1i(V("uTex0"), 4); glUniform1i(V("uTex1"), 5);
  glUniform2f(V("uHasTex"), g.skin[0].tex ? 1.f : 0.f, g.skin[1].tex ? 1.f : 0.f);
  {
    // Its clouds, as the planet drew them (defaultFrag): kept until the shock clears the air.
    const vec4& a0 = g.skin[0].cloud0; const vec4& a1 = g.skin[0].cloud1; const vec4& b0 = g.skin[1].cloud0; const vec4& b1 = g.skin[1].cloud1;
    const float cp[16] = {a0.x, a0.y, a0.z, a0.w, a1.x, a1.y, a1.z, a1.w, b0.x, b0.y, b0.z, b0.w, b1.x, b1.y, b1.z, b1.w};
    glUniform4fv(V("uCloudP"), 4, cp);
    const float pc[6] = {g.skin[0].color.x, g.skin[0].color.y, g.skin[0].color.z, g.skin[1].color.x, g.skin[1].color.y, g.skin[1].color.z};
    glUniform3fv(V("uPlanetCol"), 2, pc);
  }
  glUniform2f(V("uRadius"), g.R[0], g.R[1]);
  {
    // What has fallen back on each planet, the two recorded frames either side.
    static GLuint bt[2] = {0, 0}; static long bAt[2] = {-1, -1}; static unsigned bGen = ~0u;
    if (!bt[0]) {
      glGenTextures(2, bt);
      for (int i = 0; i < 2; ++i) {
        glActiveTexture(GL_TEXTURE10 + i);              // never on unit 0: that holds the picture being laid
        glBindTexture(GL_TEXTURE_2D, bt[i]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16, kBW, 2 * kBH, 0, GL_RGBA, GL_UNSIGNED_SHORT, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      }
    }
    if (bGen != g.gen) { bAt[0] = bAt[1] = -1; bGen = g.gen; }
    const long want[2] = {(long)was, (long)next};
    const bool have = g.blankRecs && (size_t)next < g.blankRecs->totalFrames();
    for (int i = 0; i < 2 && have; ++i) {
      if (bAt[i] == want[i]) continue;
      glActiveTexture(GL_TEXTURE10 + i);
      glBindTexture(GL_TEXTURE_2D, bt[i]);
      glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, kBW, 2 * kBH, GL_RGBA, GL_UNSIGNED_SHORT, g.blankRecs->get((size_t)want[i]));
      bAt[i] = want[i];
    }
    glActiveTexture(GL_TEXTURE10); glBindTexture(GL_TEXTURE_2D, bt[0]);
    glActiveTexture(GL_TEXTURE11); glBindTexture(GL_TEXTURE_2D, bt[1]);
    glActiveTexture(GL_TEXTURE0);
    glUniform1i(V("uBlank0"), 10); glUniform1i(V("uBlank1"), 11);
    glUniform1f(V("uBlankOn"), have ? 1.0f : 0.0f);
    glUniform1f(V("uBlankMix"), (float)mixT);
    const float rk[6] = {g.rock[0].x, g.rock[0].y, g.rock[0].z, g.rock[1].x, g.rock[1].y, g.rock[1].z};
    glUniform3fv(V("uRock"), 2, rk);
  }
  glUniform2i(V("uOrigin"), vp[0], vp[1]);
  glUniform4f(V("uView"), (float)vp[2], (float)vp[3], proj[0], proj[5]);
  glUniform1i(V("uMode"), 3); glUniform1i(V("uStage"), 0); glUniform1i(V("uMist"), 6);
  glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  glDrawArrays(GL_TRIANGLES, 0, 3);

  // Bits: each is small, so at the view's own size, once, and over the surface.
  if (const GLsizei nb = (GLsizei)(g.loose * (int)std::ceil(std::max(bits, 0.0f))) * 6; nb > 0) {
    glUseProgram(prog);
    lit(prog);
    glUniform1f(U("uPix"), pix);
    glUniform1i(U("uMode"), 4);
    glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glDrawArrays(GL_TRIANGLES, (g.haze + g.whole) * 6, nb);
  }

  // The mist, soft enough to be drawn at half the size again or less.
  if (g.haze > 0) {
    const float ms = 0.34f;         // seen whole, many wisps lie over each other: smaller still
    const int mw = std::max((int)(sw * ms), 1), mh = std::max((int)(sh * ms), 1);
    glUseProgram(prog);
    lit(prog);
    glUniform1f(U("uPix"), pix * (float)vp[3] / (float)mh);
    glUniform1i(U("uMode"), 2);
    glUniform1f(U("uHazeOf"), (float)g.hazeOf);
    glUniform1i(U("uSurface"), 3);                       // still bound from the pass above
    glUniform2f(U("uFrontScale"), (float)sw / (float)mw, (float)sh / (float)mh);
    glUniform2f(U("uFrontMax"), (float)(sw - 1), (float)(sh - 1));
    if (cut) glDisable(GL_SCISSOR_TEST);
    const GLboolean deep = glIsEnabled(GL_DEPTH_TEST);
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, t.mistFbo);
    glViewport(0, 0, mw, mh);
    glClearBufferfv(GL_COLOR, 0, none4);
    glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glDrawArrays(GL_TRIANGLES, 0, g.haze * 6);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)sceneFbo);
    glViewport(vp[0], vp[1], vp[2], vp[3]);
    if (cut) glEnable(GL_SCISSOR_TEST);
    glUseProgram(progLay);
    glActiveTexture(GL_TEXTURE6); glBindTexture(GL_TEXTURE_2D, t.mist); glActiveTexture(GL_TEXTURE0);
    glUniform1i(V("uMist"), 6);
    glUniform2f(V("uMistShare"), (float)mw / (float)std::max(t.w / 2, 1), (float)mh / (float)std::max(t.h / 2, 1));
    glUniform1i(V("uStage"), 1);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    if (deep) glEnable(GL_DEPTH_TEST);
  }
  if (blend) { glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE); } else glDisable(GL_BLEND);
  glDepthMask(depthMask);
  glBindVertexArray(0);
  return true;
}

bool Renderer::InPieces(const RenderedObject& ro) const {
  return gPair.active && ro.collisionPart >= 0 && ro.collisionSteps >= gPair.start[ro.collisionPart];
}

// Rings of a planet coming apart: each a sheet of the points the simulation
// moved (Sph::rp), drawn with the ring's own look (ringSheetVert + ringFrag).
bool Renderer::DrawCollisionRings(PhysicsObject& obj) {
  Pair& g = gPair;
  const RenderedObject& ro = obj.renderedObject;
  const int k = ro.collisionPart;
  if (!g.active || k < 0 || g.metas.empty() || ro.collisionSteps < g.start[k]) return false;
  if (rayTracerView) return true;
  if (!g.ringRecs || g.sheets.empty()) return true;
  static GLuint prog = 0, bufFrom = 0, bufWas = 0, bufNow = 0, bufShift = 0, vao = 0;
  static bool failed = false;
  static unsigned gen = ~0u; static long upWas = -1, upNow = -1;
  static long upShift = -1;
  if (failed) return true;
  if (!prog) {
    GLuint vs = compileShaderFromFile("src/shaders/ringSheetVert.glsl", GL_VERTEX_SHADER);
    GLuint fs = compileShaderFromFile("src/shaders/ringFrag.glsl", GL_FRAGMENT_SHADER);
    GLint ok = 0;
    if (vs && fs) {
      prog = glCreateProgram();
      glAttachShader(prog, vs); glAttachShader(prog, fs); glLinkProgram(prog);
      glGetProgramiv(prog, GL_LINK_STATUS, &ok);
      if (!ok) { char log[2048]; glGetProgramInfoLog(prog, sizeof log, nullptr, log); std::cerr << "[collision rings] " << log << "\n"; glDeleteProgram(prog); prog = 0; }
    }
    if (vs) glDeleteShader(vs);
    if (fs) glDeleteShader(fs);
    if (!prog) { failed = true; return true; }
    glGenVertexArrays(1, &vao); glGenBuffers(1, &bufFrom); glGenBuffers(1, &bufWas); glGenBuffers(1, &bufNow); glGenBuffers(1, &bufShift);
  }
  const size_t P = g.ringFrom.size() / 4;
  if (gen != g.gen) {
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, bufFrom);
    glBufferData(GL_SHADER_STORAGE_BUFFER, (GLsizeiptr)(g.ringFrom.size() * 4), g.ringFrom.data(), GL_STATIC_DRAW);
    gen = g.gen; upWas = upNow = upShift = -1;
  }
  const size_t at = std::min((size_t)(ro.collisionSteps - g.start[k]), g.metas.size() - 1);
  const double shownAt = g.shown(at);
  const size_t was = (size_t)shownAt, next = std::min(was + 1, g.metas.size() - 1);
  const double mixT = shownAt - (double)was;
  const GLsizeiptr bytes = (GLsizeiptr)(P * kRingRec * sizeof(int16_t));
  if (upWas != (long)was) {
    if (upNow == (long)was) { std::swap(bufWas, bufNow); std::swap(upWas, upNow); }
    else { glBindBuffer(GL_SHADER_STORAGE_BUFFER, bufWas); glBufferData(GL_SHADER_STORAGE_BUFFER, bytes, g.ringRecs->get(was), GL_STREAM_DRAW); upWas = (long)was; }
  }
  if (upNow != (long)next) { glBindBuffer(GL_SHADER_STORAGE_BUFFER, bufNow); glBufferData(GL_SHADER_STORAGE_BUFFER, bytes, g.ringRecs->get(next), GL_STREAM_DRAW); upNow = (long)next; }
  if (upShift != (long)next) {
    std::vector<int> shift;
    for (const Pair::Sheet& sh : g.sheets) rings::RowShifts((const int16_t*)g.ringRecs->get(next), g.ringFrom.data(), sh.first, sh.nr, sh.nt, shift);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, bufShift);
    glBufferData(GL_SHADER_STORAGE_BUFFER, (GLsizeiptr)(shift.size() * sizeof(int)), shift.data(), GL_STREAM_DRAW);
    upShift = (long)next;
  }
  glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);

  // The common centre of mass from the camera, as DrawCollision has it.
  dvec3 now[2];
  for (int b = 0; b < 2; ++b) now[b] = g.metas[was].off[b] + (g.metas[next].off[b] - g.metas[was].off[b]) * mixT;
  const int held = exploreLockObj >= 0 ? (exploreLockObj == g.obj[0] ? 0 : exploreLockObj == g.obj[1] ? 1 : -1) : -1;
  const dvec3 off = (g.metas[at].off[k] + (held >= 0 ? now[held] - g.metas[at].off[held] : dvec3{})) * g.L;
  const dvec3 com{(ro.coordinates.x - gCamAnchor[0]) + cameraTranslate[0] + ro.localOffset.x - off.x,
                  (ro.coordinates.y - gCamAnchor[1]) + cameraTranslate[1] + ro.localOffset.y - off.y,
                  (ro.coordinates.z - gCamAnchor[2]) + cameraTranslate[2] + ro.localOffset.z - off.z};
  const dvec3 mid = com + now[k] * g.L;
  const float torn = g.metas[was].torn[k] + (g.metas[next].torn[k] - g.metas[was].torn[k]) * (float)mixT;
  float proj[16];
  obj.renderedObject.perspective((float)(zoom * M_PI / 180.0), fbHeight > 0 ? (float)fbWidth / (float)fbHeight : 1.0f,
                                 RenderedObject::sZNear, RenderedObject::sZFar, proj);

  glUseProgram(prog);
  auto U = [&](const char* n) { return glGetUniformLocation(prog, n); };
  glUniformMatrix4fv(U("uProj"), 1, GL_FALSE, proj);
  glUniformMatrix3fv(U("uViewRot"), 1, GL_TRUE, camMatrix);
  glUniform3f(U("uCom"), (float)com.x, (float)com.y, (float)com.z);
  glUniform1f(U("uUnit"), (float)g.L);
  glUniform1f(U("uBox"), kRingBox);
  glUniform1f(U("uMixT"), (float)mixT);
  glUniform3f(U("uCamera"), 0.0f, 0.0f, 0.0f);
  // The planet's shadow, and the debris', are in each point's own sunlight
  // (ringShade, through the matter as it is): no sphere of the planet that was.
  glUniform3f(U("uPointCoordinates"), (float)mid.x, (float)mid.y, (float)mid.z);
  glUniform1f(U("uPlanetRadius"), g.sim.sunDir.x == 0.0f && g.sim.sunDir.y == 0.0f && g.sim.sunDir.z == 0.0f
                                   ? (float)(g.R[k] * g.L) * std::clamp(1.0f - 2.0f * torn, 0.0f, 1.0f) : 0.0f);
  glUniform3f(U("uDustCol"), 0.30f, 0.25f, 0.21f);                 // pulverised rock
  glUniform1f(U("uHotGain"), std::exp2(hotMatterStops));
  glUniform1f(U("uHotSqueeze"), 1.0f - hotMatterRange);
  const int nl = (int)std::min({ro.litPositions.size(), ro.litColors.size(), (size_t)8});
  glUniform1i(U("uLightCount"), nl);
  if (nl > 0) { glUniform3fv(U("uLightPositions"), nl, &ro.litPositions[0].x); glUniform3fv(U("uLightColors"), nl, &ro.litColors[0].x); }
  glUniform1i(U("uRealistic"), realisticRasterView ? 1 : 0);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 14, bufWas);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 15, bufNow);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 16, bufFrom);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 17, bufShift);
  glBindVertexArray(vao);
  glEnable(GL_BLEND);
  glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  glDisable(GL_CULL_FACE);
  glDepthMask(GL_FALSE);
  int row0 = 0;
  for (size_t s = 0; s < g.sheets.size(); ++s) {
    const Pair::Sheet& sh = g.sheets[s];
    glUniform1i(U("uRow0"), row0); row0 += sh.nr;
    if (sh.body != k) continue;
    const PlanetRing& rg = sh.ring;
    glUniform1i(U("uFirst"), sh.first); glUniform1i(U("uNR"), sh.nr); glUniform1i(U("uNT"), sh.nt);
    glUniform3f(U("uRingColorInner"), rg.color.x, rg.color.y, rg.color.z);
    glUniform3f(U("uRingColorOuter"), rg.colorOuter.x, rg.colorOuter.y, rg.colorOuter.z);
    glUniform1f(U("uRingOpacity"), rg.opacity);
    glUniform1f(U("uRingEdgeSoft"), rg.edgeSoftness);
    glUniform4f(U("uRingProf0"), rg.banding, rg.gapCount, rg.gapWidth, rg.gapDepth);
    glUniform4f(U("uRingProf1"), rg.zoneContrast, rg.detail, rg.seed, 0.0f);
    glUniform1f(U("uRingFalloff"), rg.verticalFalloff);
    glUniform1f(U("uRingMaxPath"), rg.outerRadius / std::max(rg.thickness, 1e-6f));
    glDrawArrays(GL_TRIANGLES, 0, (sh.nr - 1) * sh.nt * 6);
  }
  glBindVertexArray(0);
  glDepthMask(GL_TRUE);
  glDisable(GL_BLEND);
  glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
  return true;
}
