#include "landTrees.h"
#include <algorithm>
#include <cmath>

namespace {

struct V3 { float x, y, z; };
V3 operator+(V3 a, V3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
V3 operator-(V3 a, V3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
V3 operator*(V3 a, float s) { return { a.x * s, a.y * s, a.z * s }; }
float dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
V3 cross(V3 a, V3 b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
V3 norm(V3 a) { const float l = std::sqrt(dot(a, a)); return l > 1e-8f ? a * (1.0f / l) : V3{0, 1, 0}; }
V3 rotAxis(V3 v, V3 k, float deg) {
  const float a = deg * 0.01745329252f, c = std::cos(a), s = std::sin(a);
  return v * c + cross(k, v) * s + k * (dot(k, v) * (1.0f - c));
}
V3 perp(V3 x, V3 d) { return norm(x - d * dot(x, d)); }

struct Rng {
  uint32_t s;
  float next() { s = s * 1664525u + 1013904223u; return (float)(s >> 8) * (1.0f / 16777216.0f); }
  float sym() { return next() * 2.0f - 1.0f; }
};

// How long a branch is for where it sits on the trunk (1 = base of the crown, 0 = top).
float ShapeRatio(int shape, float r) {
  r = std::clamp(r, 0.0f, 1.0f);
  switch (shape) {
    case 0: return 0.2f + 0.8f * r;                                   // conical
    case 1: return 0.2f + 0.8f * std::sin(3.14159265f * r);            // spherical
    case 2: return 0.2f + 0.8f * std::sin(1.57079633f * r);            // hemispherical
    case 4: return 0.5f + 0.5f * r;                                   // tapered cylinder
    case 7: return r <= 0.7f ? 0.5f + 0.5f * r / 0.7f : 0.5f + 0.5f * (1.0f - r) / 0.3f;   // tend flame
    default: return 1.0f;
  }
}

struct Lvl {
  float down, downV, rotate, rotateV, length, lengthV, taper;
  int   branches, curveRes;
  float curve, curveV;
  int   sides;
};
struct Spec {
  int   shape; float baseSize, scale, ratio, ratioPower, flare;
  int   levels;                  // stem levels: trunk, main branches, twigs
  Lvl   l[3];
  float leaves, leafSize, up;
  int   kind;
};

const Spec kSpec[kTreeSpecies] = {
  // spruce: a cone of drooping branches, each a flat fan of twigs carrying needles
  { 0, 0.10f, 17.0f, 0.016f, 1.2f, 0.5f, 3,
    { { 0, 0, 0, 0, 1.0f, 0.0f, 1.0f, 0, 8, 0.0f, 6.0f, 6 },
      { 98.0f, -24.0f, 137.5f, 45.0f, 0.30f, 0.20f, 1.0f, 70, 4, 16.0f, 22.0f, 3 },
      { 55.0f, 12.0f, -1.0f, 25.0f, 0.34f, 0.25f, 1.0f, 13, 2, 6.0f, 20.0f, 3 } },
    46.0f, 0.22f, 0.15f, 0 },
  // small-leaved: tall, light crown (the paper's quaking aspen, thinned)
  { 7, 0.38f, 13.0f, 0.015f, 1.2f, 0.6f, 3,
    { { 0, 0, 0, 0, 1.0f, 0.0f, 1.0f, 0, 8, 0.0f, 20.0f, 7 },
      { 60.0f, -50.0f, 140.0f, 20.0f, 0.32f, 0.10f, 1.0f, 22, 5, -40.0f, 50.0f, 4 },
      { 45.0f, 10.0f, 140.0f, 30.0f, 0.60f, 0.10f, 1.0f, 8, 3, -40.0f, 75.0f, 3 } },
    135.0f, 0.14f, 0.5f, 1 },
  // big-leaved: a broad round crown on a short trunk (after the black oak)
  { 2, 0.24f, 12.0f, 0.022f, 1.3f, 1.0f, 3,
    { { 0, 0, 0, 0, 1.0f, 0.0f, 1.0f, 0, 8, 0.0f, 40.0f, 7 },
      { 55.0f, -30.0f, 100.0f, 30.0f, 0.58f, 0.10f, 1.0f, 16, 6, 20.0f, 60.0f, 4 },
      { 45.0f, 10.0f, 140.0f, 40.0f, 0.42f, 0.10f, 1.0f, 9, 3, 0.0f, 60.0f, 3 } },
    165.0f, 0.18f, 0.8f, 2 },
  // palm: a bare leaning trunk and a crown of fronds, each a rib with leaflets
  { 3, 1.0f, 9.0f, 0.016f, 1.0f, 0.3f, 1,
    { { 0, 0, 0, 0, 1.0f, 0.0f, 0.3f, 0, 8, 22.0f, 22.0f, 6 }, {}, {} },
    22.0f, 3.6f, 0.0f, 3 },
  // a bush: many stems from near the ground
  { 1, 0.04f, 1.5f, 0.020f, 1.2f, 0.0f, 2,
    { { 0, 0, 0, 0, 1.0f, 0.0f, 1.0f, 0, 4, 0.0f, 40.0f, 4 },
      { 55.0f, 18.0f, 137.5f, 35.0f, 0.80f, 0.25f, 1.0f, 16, 3, 10.0f, 60.0f, 3 },
      {} },
    70.0f, 0.085f, 0.6f, 1 } };

struct Card { V3 p, n, d; float size, rank; };

struct Ctx {
  const Spec* s;
  Rng rng;
  TreeMesh* m;
  std::vector<unsigned> idx[3];
  std::vector<Card> cards;
  float top{0.0f};
};

void PushVert(TreeMesh& m, V3 p, V3 n, float a0, float a1, float a2, float a3, V3 d) {
  const float f[kTreeVerts] = { p.x, p.y, p.z, n.x, n.y, n.z, a0, a1, a2, a3, d.x, d.y, d.z };
  m.v.insert(m.v.end(), f, f + kTreeVerts);
}

// Leaves along a twig: small sprigs, each its own little card at its own angle.
void Leaves(Ctx& c, const std::vector<V3>& pts, const std::vector<V3>& dirs, float len, float lenRef) {
  const Spec& s = *c.s;
  const int res = (int)pts.size() - 1;
  const int n = std::max(2, (int)std::lround(s.leaves * len / std::max(lenRef, 1e-3f)));
  for (int i = 0; i < n; ++i) {
    const float off = 0.08f + 0.92f * ((float)i + c.rng.next()) / (float)n;
    const float fk = off * (float)res;
    const int k = std::min((int)fk, res - 1);
    const float t = fk - (float)k;
    const V3 p = pts[(size_t)k] + (pts[(size_t)k + 1] - pts[(size_t)k]) * t;
    const V3 d0 = norm(dirs[(size_t)k] + (dirs[(size_t)k + 1] - dirs[(size_t)k]) * t);
    Card q;
    const V3 rnd{ c.rng.sym(), c.rng.sym(), c.rng.sym() };
    if (s.kind == 0) {
      q.d = norm(d0 + rnd * 0.30f);
      q.n = perp(V3{0, 1, 0} + V3{ c.rng.sym(), 0.0f, c.rng.sym() } * 0.5f, q.d);
      q.size = s.leafSize * (0.7f + 0.5f * c.rng.next());
      q.p = p;
    } else {
      q.d = norm(d0 * 0.3f + rnd + V3{0, -0.25f, 0});
      q.n = perp(V3{0, 0.9f, 0} + V3{ c.rng.sym(), c.rng.sym(), c.rng.sym() } * 0.8f, q.d);
      q.size = s.leafSize * (0.7f + 0.6f * c.rng.next());
      q.p = p + V3{ c.rng.sym(), c.rng.sym() * 0.7f, c.rng.sym() } * (s.leafSize * 2.2f) + q.d * (q.size * 0.5f);
    }
    q.rank = c.rng.next();
    c.cards.push_back(q);
  }
}

void Stem(Ctx& c, int level, V3 org, V3 dir, V3 xax, float len, float rad, float lenRef) {
  const Spec& s = *c.s;
  const Lvl& L = s.l[level];
  const int res = L.curveRes;
  std::vector<V3> pts((size_t)res + 1), dirs((size_t)res + 1), xs((size_t)res + 1);
  std::vector<float> rr((size_t)res + 1);
  const float seg = len / (float)res;
  for (int k = 0; k <= res; ++k) {
    const float z = (float)k / (float)res;
    if (k > 0) {
      dir = rotAxis(dir, xax, (L.curve + L.curveV * c.rng.sym()) / (float)res);
      dir = rotAxis(dir, cross(dir, xax), 0.5f * L.curveV * c.rng.sym() / (float)res);
      if (level > 0 && s.up != 0.0f)
        dir = norm(dir + V3{0, 1, 0} * (s.up * 0.6f / (float)res * std::sqrt(std::max(1.0f - dir.y * dir.y, 0.0f))));
      xax = perp(xax, dir);
      org = org + dir * seg;
    }
    float r = rad * (1.0f - L.taper * z);
    if (level == 0) {
      const float y = std::max(1.0f - 8.0f * z, 0.0f);
      r *= 1.0f + s.flare * (std::pow(100.0f, y) - 1.0f) / 100.0f;
    }
    pts[(size_t)k] = org; dirs[(size_t)k] = dir; xs[(size_t)k] = xax; rr[(size_t)k] = std::max(r, rad * 0.05f);
    c.top = std::max(c.top, org.y);
  }
  // the tube
  const unsigned base = (unsigned)(c.m->v.size() / kTreeVerts);
  const int sides = L.sides;
  for (int k = 0; k <= res; ++k) {
    const V3 ya = cross(dirs[(size_t)k], xs[(size_t)k]);
    for (int j = 0; j < sides; ++j) {
      const float a = 6.2831853f * (float)j / (float)sides;
      const V3 n = xs[(size_t)k] * std::cos(a) + ya * std::sin(a);
      PushVert(*c.m, pts[(size_t)k] + n * rr[(size_t)k], n, (float)j / (float)sides, (float)k / (float)res, 0.0f, (float)level, V3{0, 0, 0});
    }
  }
  for (int k = 0; k < res; ++k)
    for (int j = 0; j < sides; ++j) {
      const unsigned a = base + (unsigned)(k * sides + j), b = base + (unsigned)(k * sides + (j + 1) % sides);
      const unsigned e = a + (unsigned)sides, f = b + (unsigned)sides;
      const unsigned q[6] = { a, b, e, b, f, e };
      c.idx[level].insert(c.idx[level].end(), q, q + 6);
    }

  if (level + 1 >= s.levels) { if (level > 0) Leaves(c, pts, dirs, len, lenRef); return; }
  const Lvl& C = s.l[level + 1];
  const float bare = level == 0 ? s.baseSize : 0.10f;
  const int n = level == 0 ? C.branches : std::max(1, (int)std::lround((float)C.branches * len / std::max(lenRef, 1e-3f)));
  float rot = 360.0f * c.rng.next();
  for (int i = 0; i < n; ++i) {
    const float off = bare + ((float)i + c.rng.next()) / (float)n * (1.0f - bare) * 0.97f;
    const float fk = off * (float)res;
    const int k = std::min((int)fk, res - 1);
    const float t = fk - (float)k;
    const V3 p  = pts[(size_t)k] + (pts[(size_t)k + 1] - pts[(size_t)k]) * t;
    const V3 pd = norm(dirs[(size_t)k] + (dirs[(size_t)k + 1] - dirs[(size_t)k]) * t);
    const V3 px = perp(xs[(size_t)k], pd);
    const float pr = rr[(size_t)k] + (rr[(size_t)k + 1] - rr[(size_t)k]) * t;
    const float ratio = (1.0f - off) / (1.0f - bare);
    const float clen = level == 0
      ? len * C.length * (1.0f + C.lengthV * c.rng.sym()) * ShapeRatio(s.shape, ratio)
      : C.length * (1.0f + C.lengthV * c.rng.sym()) * len * (1.0f - 0.6f * off);
    // a negative turn lays the children out to both sides in the parent's own plane
    if (C.rotate < 0.0f) rot = 90.0f + 180.0f * (float)(i & 1) + C.rotateV * c.rng.sym();
    else rot += C.rotate + C.rotateV * c.rng.sym();
    if (clen < 0.05f * len) continue;
    const float crad = std::min(rad * std::pow(clen / len, s.ratioPower), pr * 0.85f);
    const float down = C.downV >= 0.0f ? C.down + C.downV * c.rng.sym()
                                       : C.down + C.downV * (1.0f - 2.0f * (0.2f + 0.8f * ratio));
    const V3 cx = rotAxis(px, pd, rot);
    Stem(c, level + 1, p, rotAxis(pd, cx, down), cx, clen, crad, level == 0 ? len * C.length : lenRef);
  }
}

void Fronds(Ctx& c, V3 org, V3 dir) {
  const Spec& s = *c.s;
  const int n = (int)s.leaves;
  const V3 x = perp(V3{1, 0, 0}, dir);
  for (int i = 0; i < n; ++i) {
    const float u = ((float)i + 0.5f) / (float)n;
    const V3 cx = rotAxis(x, dir, 137.5f * (float)i + 20.0f * c.rng.sym());
    V3 d = rotAxis(dir, cx, 15.0f + 90.0f * u + 10.0f * c.rng.sym());     // young fronds stand, old ones hang
    const float len = s.leafSize * (0.8f + 0.35f * c.rng.next());
    const int segs = 22;
    const float seg = len / (float)segs, rank = c.rng.next();
    V3 p = org;
    // the rib: a thin three-sided tube
    const unsigned base = (unsigned)(c.m->v.size() / kTreeVerts);
    for (int k = 0; k <= segs; ++k) {
      const float z = (float)k / (float)segs;
      if (k > 0) {
        d = rotAxis(d, cx, (10.0f + 16.0f * u) * 5.0f / (float)segs);
        d = norm(d + V3{0, -0.10f * 5.0f / (float)segs, 0});
        p = p + d * seg;
        c.top = std::max(c.top, p.y);
      }
      const V3 ya = cross(d, cx);
      const float r = 0.022f * (1.0f - 0.85f * z);
      for (int j = 0; j < 3; ++j) {
        const float a = 2.0943951f * (float)j;
        const V3 nn = cx * std::cos(a) + ya * std::sin(a);
        PushVert(*c.m, p + nn * r, nn, (float)j / 3.0f, z, 0.0f, 1.0f, V3{0, 0, 0});
      }
      if (k > 0) {
        for (int j = 0; j < 3; ++j) {
          const unsigned a0 = base + (unsigned)((k - 1) * 3 + j), b0 = base + (unsigned)((k - 1) * 3 + (j + 1) % 3);
          const unsigned qd[6] = { a0, b0, a0 + 3, b0, b0 + 3, a0 + 3 };
          c.idx[1].insert(c.idx[1].end(), qd, qd + 6);
        }
        if (k < 3) continue;                    // bare stalk at the base
        // a leaflet to each side, hanging a little, shorter toward the tip
        const float ll = 0.46f * std::sin(3.14159265f * std::pow(z, 0.75f)) + 0.10f;
        for (int sd = -1; sd <= 1; sd += 2) {
          Card q;
          q.d = norm(cx * (float)sd + d * 0.45f + V3{0, -0.35f, 0} + V3{ c.rng.sym(), c.rng.sym(), c.rng.sym() } * 0.12f);
          q.n = perp(ya + V3{ c.rng.sym(), c.rng.sym(), c.rng.sym() } * 0.3f, q.d);
          q.size = ll * (0.85f + 0.3f * c.rng.next());
          q.p = p + q.d * q.size;
          q.rank = rank + 1e-5f * (float)k;
          c.cards.push_back(q);
        }
      }
    }
  }
}

}  // namespace

TreeMesh BuildTree(int species, uint32_t seed) {
  TreeMesh m;
  Ctx c;
  c.s = &kSpec[std::clamp(species, 0, kTreeSpecies - 1)];
  c.rng.s = seed * 2654435761u + 12345u;
  c.m = &m;
  const Spec& s = *c.s;
  const float len = s.scale * (0.9f + 0.2f * c.rng.next());
  // The trunk is walked again here so the palm's crown knows where its top is.
  Stem(c, 0, V3{0, 0, 0}, V3{0, 1, 0}, V3{1, 0, 0}, len, len * s.ratio, len);
  if (s.kind == 3) {
    // find the trunk's last ring: its centre is the mean of its vertices
    const int sides = s.l[0].sides;
    const size_t nv = m.v.size() / kTreeVerts;
    V3 topC{0, 0, 0}, prevC{0, 0, 0};
    for (int j = 0; j < sides; ++j) {
      const float* a = &m.v[(nv - 1 - (size_t)j) * kTreeVerts];
      const float* b = &m.v[(nv - 1 - (size_t)j - (size_t)sides) * kTreeVerts];
      topC = topC + V3{ a[0], a[1], a[2] }; prevC = prevC + V3{ b[0], b[1], b[2] };
    }
    topC = topC * (1.0f / (float)sides); prevC = prevC * (1.0f / (float)sides);
    Fronds(c, topC, norm(topC - prevC));
  }
  for (int l = 0; l < 3; ++l) {
    m.idx.insert(m.idx.end(), c.idx[l].begin(), c.idx[l].end());
    if (l == 0) m.nTrunk = (int)m.idx.size();
    if (l == 1) m.nMain = (int)m.idx.size();
  }
  m.nStem = (int)m.idx.size();

  std::stable_sort(c.cards.begin(), c.cards.end(), [](const Card& a, const Card& b) { return a.rank < b.rank; });
  m.cards = (int)c.cards.size();
  V3 mean{0, 0, 0};
  for (const Card& q : c.cards) mean = mean + q.p;
  if (m.cards > 0) mean = mean * (1.0f / (float)m.cards);
  float rmax = 0.5f;
  for (size_t i = 0; i < c.cards.size(); ++i) {
    const Card& q = c.cards[i];
    const V3 e = q.p - V3{0, mean.y, 0};
    rmax = std::max(rmax, std::sqrt(dot(e, e)));
    const float rank = ((float)i + 0.5f) / (float)c.cards.size();
    const unsigned b = (unsigned)(m.v.size() / kTreeVerts);
    const float cu[4] = { -1, 1, 1, -1 }, cv[4] = { -1, -1, 1, 1 };
    for (int k = 0; k < 4; ++k) PushVert(m, q.p, q.n, cu[k], cv[k], q.size, rank, q.d);
    const unsigned qd[6] = { b, b + 1, b + 2, b, b + 2, b + 3 };
    m.idx.insert(m.idx.end(), qd, qd + 6);
  }
  m.height = std::max(c.top, 1.0f);
  m.crownY = m.cards > 0 ? mean.y : m.height * 0.6f;
  m.crownR = rmax;
  m.boundY = m.height * 0.5f;
  float br = 0.0f;
  for (size_t i = 0; i + kTreeVerts <= m.v.size(); i += kTreeVerts) {
    const V3 e{ m.v[i], m.v[i + 1] - m.boundY, m.v[i + 2] };
    br = std::max(br, std::sqrt(dot(e, e)) + m.v[i + 8]);
  }
  m.boundR = br * 1.03f;
  return m;
}
