// A planet's rings under the pull of what passes by (ringDyn.h).
//
// A ring is drawn as a fixed shape until something comes close enough to
// raise a tide on it: the pull of a passing body across the ring's outer edge,
// against the planet's own pull there, over kTrigger. From then on it is a
// sheet of points that orbit the planet, laid out as the drawn ring is, pulled
// by the planet (its oblateness too, J2, which is what winds a warp into
// ripples) and by every body near enough to matter. It is stepped with the
// planet's own recorded steps and recorded with them, so scrubbing, replaying
// and a reset show what it did. It is drawn by the collision's ring sheet
// shader (ringSheetVert), and a collision that follows takes these points over.
#include "ringDyn.h"
#include "physicsObject.h"
#include "renderer.h"
#include "frameStore.h"
#include "units.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <memory>
#include <vector>

GLuint compileShaderFromFile(const std::string& path, GLenum type);   // renderer.cpp

namespace {
constexpr double kTrigger = 1e-4;        // tide over the ring's outer edge against the planet's pull
constexpr int    kPoints  = 12000;       // across all of a planet's rings, shared by area
constexpr int    kRec     = 8;           // int16 a point: x y z life, sunlight, dust, heat, unused (as collision.cpp)
constexpr int    kMaxSub  = 400;         // steps of the points a recorded step, at most
constexpr double kPi      = 3.14159265358979323846;

dvec3  cross(const dvec3& a, const dvec3& b) { return {a.y*b.z - a.z*b.y, a.z*b.x - a.x*b.z, a.x*b.y - a.y*b.x}; }
double dot(const dvec3& a, const dvec3& b) { return a.x*b.x + a.y*b.y + a.z*b.z; }
struct Sheet { int nr, nt, first; PlanetRing ring; };

// One planet's rings as points. Units: the planet's radius, and the time in
// which G M / R^3 = 1, so the planet's pull is 1 / r^2 and its mass 1.
struct Dyn {
  int obj{-1}; std::string name;
  unsigned base{0};                     // the planet's recorded frame the first record is of
  double R{1}, tau{1};                  // AU, years
  double J2{0}; dvec3 axis{0, 1, 0};    // oblateness and the axis it is about (the ring's own normal)
  double box{4};                        // radii a full int16 stands for
  double rIn{1};                        // the innermost ring radius: sets the step
  std::vector<Sheet> sheets;
  std::vector<dvec3> p, v;
  std::vector<uint8_t> live;
  std::vector<float> from;              // x y z u per point, as laid out
  std::unique_ptr<FrameStore> recs;
  size_t n{0};                          // records kept
  unsigned gen{0};
};
std::vector<Dyn> gDyns;
unsigned gGen = 0;

dvec3 mulM(const double M[9], const dvec3& l) {
  return dvec3{M[0]*l.x + M[1]*l.y + M[2]*l.z, M[3]*l.x + M[4]*l.y + M[5]*l.z, M[6]*l.x + M[7]*l.y + M[8]*l.z};
}
// The ring's plane in the world, as ringVert and the collision's sheets have it.
void ringMatrix(const PlanetRing& rg, double M[9]) {
  double Rm[9]; EulerDegToMat3d(rg.orientation, Rm);
  const double d2r = kPi / 180.0, ct = std::cos(rg.tilt * d2r), st = std::sin(rg.tilt * d2r);
  const double T[9] = {1, 0, 0, 0, ct, -st, 0, st, ct};
  for (int r = 0; r < 3; ++r) for (int c = 0; c < 3; ++c) M[r*3+c] = Rm[r*3]*T[c] + Rm[r*3+1]*T[3+c] + Rm[r*3+2]*T[6+c];
}

double tideOn(const PhysicsObject& planet, const PhysicsObject& b, double outer) {
  const dvec3 d = b.physPos() - planet.physPos();
  const double d2 = d.x*d.x + d.y*d.y + d.z*d.z, r = outer * (double)planet.visualRadius;
  if (!(d2 > 0.0) || planet.data.mass <= 0.0) return 0.0;
  const double dd = std::max(std::sqrt(d2), r * 1.01);
  return 2.0 * b.data.mass / planet.data.mass * std::pow(r / dd, 3.0);
}

double outerOf(const PhysicsObject& o) {
  double m = 0;
  for (const auto& rg : o.rings) if (rg.enabled && rg.outerRadius > rg.innerRadius) m = std::max(m, (double)rg.outerRadius);
  return m;
}

bool sameBody(const Dyn& d, const std::vector<PhysicsObject>& objs) {
  return d.obj >= 0 && d.obj < (int)objs.size() && objs[(size_t)d.obj].name == d.name;
}

// Lay out the points as the drawn ring is, on circular orbits (with J2).
void layOut(Dyn& d, const PhysicsObject& o) {
  double area = 0;
  for (const auto& rg : o.rings) if (rg.enabled && rg.outerRadius > rg.innerRadius)
    area += (double)rg.outerRadius * rg.outerRadius - (double)rg.innerRadius * rg.innerRadius;
  d.sheets.clear(); d.p.clear(); d.v.clear(); d.live.clear(); d.from.clear();
  d.rIn = 1e30; double out = 0;
  int count = 0;
  for (const auto& rg : o.rings) {
    if (!rg.enabled || rg.outerRadius <= rg.innerRadius || (int)d.sheets.size() >= kMaxPlanetRings) continue;
    const double a = rg.innerRadius, b = rg.outerRadius;
    const int want = (int)(kPoints * (b * b - a * a) / area);
    const double aspect = kPi * (a + b) / (b - a);
    const int nr = std::clamp((int)std::lround(std::sqrt(want / aspect)), 6, 64);
    const int nt = std::clamp((int)std::lround(want / (double)nr), 64, 2048);
    double M[9]; ringMatrix(rg, M);
    if (d.sheets.empty()) d.axis = normalize(mulM(M, dvec3{0, 1, 0}));
    const double d2r = kPi / 180.0;
    auto local = [&](double uu, double th) {
      const double kk = 1.0 - rg.eccentricity * std::cos(th - rg.eccentricityAngle * d2r);
      const double r = (a + (b - a) * uu) * kk;
      return dvec3{r * std::cos(th), rg.warp * b * uu * uu * std::sin(th), r * std::sin(th)} + dvec3(rg.centerOffset);
    };
    for (int i = 0; i < nr; ++i) for (int j = 0; j < nt; ++j) {
      const double uu = (double)i / (nr - 1), th = 2.0 * kPi * j / nt;
      const dvec3 w = mulM(M, local(uu, th)), w2 = mulM(M, local(uu, th + 1e-3));
      const double r = std::max(getLength(w), 1e-6);
      const dvec3 along = normalize(w2 - w);
      d.p.push_back(w);
      d.v.push_back(along * std::sqrt(1.0 / r + 1.5 * d.J2 / (r * r * r)));
      d.live.push_back(1);
      d.from.insert(d.from.end(), {(float)w.x, (float)w.y, (float)w.z, (float)uu});
    }
    d.sheets.push_back(Sheet{nr, nt, count, rg});
    count += nr * nt;
    d.rIn = std::min(d.rIn, a); out = std::max(out, b);
  }
  d.box = std::max(4.0, 3.0 * out);
}

void record(Dyn& d) {
  std::vector<int16_t> r(d.p.size() * kRec, 0);
  for (size_t i = 0; i < d.p.size(); ++i) {
    const double c[3] = {d.p[i].x, d.p[i].y, d.p[i].z};
    bool in = d.live[i] != 0;
    int16_t* o = &r[i * kRec];
    for (int a = 0; a < 3; ++a) { in = in && std::abs(c[a]) < d.box; o[a] = (int16_t)std::lround(std::clamp(c[a] / d.box, -1.0, 1.0) * 32767.0); }
    o[3] = in ? 32767 : 0;
    o[4] = 32767;                         // all of the star's light (the planet's shadow is the shader's)
  }
  d.recs->push(r.data());
  ++d.n;

}

// Back to record k: places from it, speeds from the one before.
void restore(Dyn& d, size_t k, double dtTau) {
  const int16_t* a = (const int16_t*)d.recs->get(k);
  const int16_t* b = (const int16_t*)d.recs->get(k > 0 ? k - 1 : k);
  if (!a || !b) return;
  for (size_t i = 0; i < d.p.size(); ++i) {
    const int16_t* x = a + i * kRec; const int16_t* y = b + i * kRec;
    const dvec3 p{x[0] / 32767.0 * d.box, x[1] / 32767.0 * d.box, x[2] / 32767.0 * d.box};
    const dvec3 q{y[0] / 32767.0 * d.box, y[1] / 32767.0 * d.box, y[2] / 32767.0 * d.box};
    if (k > 0 && dtTau > 0.0) d.v[i] = (p - q) * (1.0 / dtTau);
    d.p[i] = p; d.live[i] = x[3] > 0;
  }
}

struct Pull { dvec3 a, b; double m, rad2; };   // a body from the planet at the start and end of the step (radii), its mass (planet masses), its radius squared

// One recorded step: the points under the planet and the bodies, in substeps.
void advance(Dyn& d, const std::vector<Pull>& pulls, double dtTau) {
  const double Tin = 2.0 * kPi * std::pow(d.rIn, 1.5);
  const int sub = std::clamp((int)std::ceil(dtTau / (Tin / 60.0)), 1, kMaxSub);
  const double h = dtTau / sub;
  const size_t N = d.p.size();
  std::vector<dvec3> acc(N);
  auto forces = [&](double s) {
    for (size_t i = 0; i < N; ++i) {
      if (!d.live[i]) continue;
      const dvec3 x = d.p[i];
      const double r2 = x.x*x.x + x.y*x.y + x.z*x.z, r = std::sqrt(r2), ir3 = 1.0 / (r2 * r);
      const double z = x.x*d.axis.x + x.y*d.axis.y + x.z*d.axis.z;
      const double k = 1.5 * d.J2 / (r2 * r2 * r);
      dvec3 a = x * (-ir3) + (x * (5.0 * z * z / r2 - 1.0) - d.axis * (2.0 * z)) * k;
      for (const Pull& b : pulls) {
        const dvec3 sb = b.a + (b.b - b.a) * s;
        const dvec3 e = sb - x;
        const double e2 = e.x*e.x + e.y*e.y + e.z*e.z;
        if (e2 < b.rad2) { d.live[i] = 0; break; }       // ran into it
        const double s2 = sb.x*sb.x + sb.y*sb.y + sb.z*sb.z;
        a = a + e * (b.m / (e2 * std::sqrt(e2))) - sb * (b.m / (s2 * std::sqrt(s2)));
      }
      if (r2 < 1.0) d.live[i] = 0;                         // fell onto the planet
      acc[i] = a;
    }
  };
  forces(0.0);
  for (int st = 0; st < sub; ++st) {
    for (size_t i = 0; i < N; ++i) if (d.live[i]) { d.v[i] = d.v[i] + acc[i] * (0.5 * h); d.p[i] = d.p[i] + d.v[i] * h; }
    forces((st + 1.0) / sub);
    for (size_t i = 0; i < N; ++i) if (d.live[i]) d.v[i] = d.v[i] + acc[i] * (0.5 * h);
  }
}
}  // namespace

namespace rings {

void Step(std::vector<PhysicsObject>& objs, double dtYears, bool paused) {
  // Drop what no longer belongs to its planet: removed, renamed, or a
  // recording cleared back past where the points began.
  for (size_t q = 0; q < gDyns.size();) {
    Dyn& d = gDyns[q];
    bool keep = sameBody(d, objs);
    if (keep) {
      const PhysicsObject& o = objs[(size_t)d.obj];
      const size_t N = o.getBufferSize();
      if (N == 0 || N - 1 < d.base || !o.hasVisibleRings()) keep = false;
      else if (d.base + d.n > N) {                         // the recording was cut short: go back with it
        d.n = N - d.base;
        auto kept = std::make_unique<FrameStore>(d.recs->recordSize());
        kept->setRamBudget(256ull << 20);
        for (size_t k = 0; k < d.n; ++k) kept->push(d.recs->get(k));
        d.recs = std::move(kept);
        const double dtTau = dtYears / d.tau;
        restore(d, d.n - 1, dtTau);
      }
    }
    if (!keep) { gDyns.erase(gDyns.begin() + (long)q); ++gGen; continue; }
    ++q;
  }
  if (!(dtYears > 0.0)) return;
  for (int i = 0; i < (int)objs.size(); ++i) {
    PhysicsObject& o = objs[(size_t)i];
    if (o.inertSlot() || o.shaderType != ObjectType::Planet || !o.hasVisibleRings() || !o.simulateCollision) continue;
    if (o.renderedObject.collisionPart >= 0) continue;            // in a collision its points are the collision's
    const size_t N = o.getBufferSize();
    if (N == 0) continue;
    const double outer = outerOf(o);
    Dyn* d = nullptr;
    for (Dyn& x : gDyns) if (x.obj == i && x.name == o.name) d = &x;
    const double R = (double)o.visualRadius, M = o.data.mass;
    if (!(R > 0.0) || !(M > 0.0)) continue;
    const double G = 4.0 * kPi * kPi;
    const double tau = std::sqrt(R * R * R / (G * M));
    if (!d) {
      // Not yet: only from the newest step, and only once a tide is felt that
      // the step can follow (a step longer than many inner orbits cannot be).
      if (paused || o.shownSteps != N) continue;
      double tide = 0;
      for (const PhysicsObject& b : objs) if (&b != &o && !b.inertSlot() && b.data.mass > 0.0) tide = std::max(tide, tideOn(o, b, outer));
      if (tide < kTrigger) continue;
      double minIn = 1e30;
      for (const auto& rg : o.rings) if (rg.enabled && rg.outerRadius > rg.innerRadius) minIn = std::min(minIn, (double)rg.innerRadius);
      if (dtYears / tau > kMaxSub * 2.0 * kPi * std::pow(minIn, 1.5) / 60.0) continue;
      Dyn nd; nd.obj = i; nd.name = o.name; nd.R = R; nd.tau = tau; nd.base = (unsigned)(N - 1);
      // Oblateness from how fast it turns: q = w^2 R^3 / G M, J2 about an eighth of it.
      if (o.rotationPeriodH != 0.0f) {
        const double w = 2.0 * kPi * 8765.82 / std::abs((double)o.rotationPeriodH);   // radians a year
        nd.J2 = std::min(0.12 * w * w * R * R * R / (G * M), 0.02);
      }
      layOut(nd, o);
      if (nd.p.empty()) continue;
      nd.recs = std::make_unique<FrameStore>(nd.p.size() * kRec * sizeof(int16_t));
      nd.recs->setRamBudget(256ull << 20);                  // 192 KB a step: past this it goes to disk
      record(nd);
      nd.gen = ++gGen;
      gDyns.push_back(std::move(nd));
      d = &gDyns.back();
      std::cerr << "[rings] " << o.name << "'s rings feel a tide of " << tide << ": now " << d->p.size() << " points, J2 " << d->J2 << "\n";
    }
    // Every new recorded step of the planet, with the bodies where they were.
    const double dtTau = dtYears / d->tau;
    while (d->base + d->n < N) {
      const unsigned f0 = d->base + (unsigned)d->n - 1, f1 = f0 + 1;
      dvec3 c0, c1;
      if (!o.positionAtFrame(f0, c0) || !o.positionAtFrame(f1, c1)) break;
      std::vector<Pull> pulls;
      for (const PhysicsObject& b : objs) {
        if (&b == &o || b.inertSlot() || !(b.data.mass > 0.0)) continue;
        if (tideOn(o, b, outer) < 1e-8) continue;
        dvec3 b0, b1;
        if (!b.positionAtFrame(f0, b0)) b0 = b.physPos();
        if (!b.positionAtFrame(f1, b1)) b1 = b.physPos();
        const double rb = (double)b.visualRadius / R;
        pulls.push_back(Pull{(b0 - c0) * (1.0 / R), (b1 - c1) * (1.0 / R), b.data.mass / M, rb * rb});
      }
      advance(*d, pulls, dtTau);
      record(*d);
    }
  }
}

bool Take(const PhysicsObject& o, std::vector<TakeSheet>& out) {
  out.clear();
  for (const Dyn& d : gDyns) {
    if (d.name != o.name || o.shownSteps < d.base + 1) continue;
    const double vs = d.R / d.tau;                         // AU a year for a unit of speed
    for (const Sheet& s : d.sheets) {
      TakeSheet t; t.nr = s.nr; t.nt = s.nt; t.ring = s.ring;
      for (int i = s.first; i < s.first + s.nr * s.nt; ++i) {
        t.pos.push_back(d.p[(size_t)i] * d.R);
        t.vel.push_back(d.v[(size_t)i] * vs);
        t.u.push_back(d.from[(size_t)i * 4 + 3]);
        t.live.push_back(d.live[(size_t)i]);
      }
      out.push_back(std::move(t));
    }
    return !out.empty();
  }
  return false;
}

void Forget() { gDyns.clear(); ++gGen; }

// Angles round the ring's middle, in the ring's plane, from its own first row.
// Only the difference between rows is used, so where 0 lies does not matter.
void RowShifts(const int16_t* rec, const float* from, int first, int nr, int nt, std::vector<int>& out) {
  auto now = [&](int k) { const int16_t* r = rec + (size_t)k * kRec; return dvec3{(double)r[0], (double)r[1], (double)r[2]}; };
  auto was = [&](int k) { const float* f = from + (size_t)k * 4; return dvec3{f[0], f[1], f[2]}; };
  auto alive = [&](int k) { return rec[(size_t)k * kRec + 3] > 0; };
  struct Frame { dvec3 c, n, e1, e2; bool ok; };
  auto frame = [&](bool cur) {
    Frame F{}; double cnt = 0;
    for (int k = first; k < first + nr * nt; ++k) if (!cur || alive(k)) { F.c = F.c + (cur ? now(k) : was(k)); cnt += 1; }
    if (cnt < 3) return F;
    F.c = F.c * (1.0 / cnt);
    dvec3 n{}; dvec3 e{};
    for (int i = 0; i < nr; i += std::max(1, nr / 4)) for (int j = 0; j < nt; ++j) {
      const int a = first + i * nt + j, b = first + i * nt + (j + 1) % nt;
      if (cur && (!alive(a) || !alive(b))) continue;
      const dvec3 pa = (cur ? now(a) : was(a)) - F.c, pb = (cur ? now(b) : was(b)) - F.c;
      n = n + cross(pa, pb);
      if (getLength(e) == 0.0) e = pa;
    }
    if (getLength(n) == 0.0 || getLength(e) == 0.0) return F;
    F.n = normalize(n);
    F.e1 = normalize(e - F.n * dot(e, F.n));
    F.e2 = cross(F.n, F.e1);
    F.ok = true;
    return F;
  };
  const Frame A = frame(false), B = frame(true);
  const size_t base = out.size();
  out.resize(base + (size_t)nr, 0);
  if (!A.ok || !B.ok) return;
  auto ang = [](const Frame& F, const dvec3& p) { const dvec3 d = p - F.c; return std::atan2(dot(d, F.e2), dot(d, F.e1)); };
  // How far each row has turned since it began, as the circular mean over its points.
  std::vector<double> turn((size_t)nr, 0.0);
  std::vector<bool> has((size_t)nr, false);
  const int stepJ = std::max(1, nt / 64);
  for (int i = 0; i < nr; ++i) {
    double sx = 0, sy = 0;
    for (int j = 0; j < nt; j += stepJ) {
      const int k = first + i * nt + j;
      if (!alive(k)) continue;
      const double d = ang(B, now(k)) - ang(A, was(k));
      sx += std::cos(d); sy += std::sin(d);
    }
    if (sx * sx + sy * sy > 0.0) { turn[(size_t)i] = std::atan2(sy, sx); has[(size_t)i] = true; }
  }
  int ref = -1;
  for (int i = 0; i < nr && ref < 0; ++i) if (has[(size_t)i]) ref = i;
  if (ref < 0) return;
  for (int i = 0; i < nr; ++i) {
    if (!has[(size_t)i]) { out[base + (size_t)i] = i > 0 ? out[base + (size_t)i - 1] : 0; continue; }
    double d = turn[(size_t)ref] - turn[(size_t)i];
    d = std::remainder(d, 2.0 * kPi);
    const int s = (int)std::lround(d * nt / (2.0 * kPi));
    out[base + (size_t)i] = ((s % nt) + nt) % nt;
  }
}

}  // namespace rings

// Drawn as the collision's ring sheets are (ringSheetVert + ringFrag).
bool Renderer::DrawRingSheets(PhysicsObject& obj) {
  const Dyn* d = nullptr;
  for (const Dyn& x : gDyns) if (x.name == obj.name) d = &x;
  if (!d || obj.shownSteps < d->base + 1 || d->n == 0) return false;
  if (rayTracerView) return true;
  static GLuint prog = 0, bufFrom = 0, bufNow = 0, bufShift = 0, vao = 0;
  static bool failed = false;
  static unsigned gen = ~0u; static long up = -1;
  if (failed) return false;
  if (!prog) {
    GLuint vs = compileShaderFromFile("src/shaders/ringSheetVert.glsl", GL_VERTEX_SHADER);
    GLuint fs = compileShaderFromFile("src/shaders/ringFrag.glsl", GL_FRAGMENT_SHADER);
    GLint ok = 0;
    if (vs && fs) {
      prog = glCreateProgram();
      glAttachShader(prog, vs); glAttachShader(prog, fs); glLinkProgram(prog);
      glGetProgramiv(prog, GL_LINK_STATUS, &ok);
      if (!ok) { char log[2048]; glGetProgramInfoLog(prog, sizeof log, nullptr, log); std::cerr << "[rings] " << log << "\n"; glDeleteProgram(prog); prog = 0; }
    }
    if (vs) glDeleteShader(vs);
    if (fs) glDeleteShader(fs);
    if (!prog) { failed = true; return false; }
    glGenVertexArrays(1, &vao); glGenBuffers(1, &bufFrom); glGenBuffers(1, &bufNow); glGenBuffers(1, &bufShift);
  }
  // One planet's sheets are kept on the GPU at a time; another one's are sent when it is drawn.
  static const Dyn* had = nullptr;
  if (gen != d->gen || had != d) {
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, bufFrom);
    glBufferData(GL_SHADER_STORAGE_BUFFER, (GLsizeiptr)(d->from.size() * 4), d->from.data(), GL_STATIC_DRAW);
    gen = d->gen; had = d; up = -1;
  }
  const size_t k = std::min((size_t)(obj.shownSteps - 1 - d->base), d->n - 1);
  const GLsizeiptr bytes = (GLsizeiptr)(d->p.size() * kRec * sizeof(int16_t));
  if (up != (long)k) {
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, bufNow);
    glBufferData(GL_SHADER_STORAGE_BUFFER, bytes, d->recs->get(k), GL_STREAM_DRAW);
    std::vector<int> shift;
    for (const Sheet& sh : d->sheets) rings::RowShifts((const int16_t*)d->recs->get(k), d->from.data(), sh.first, sh.nr, sh.nt, shift);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, bufShift);
    glBufferData(GL_SHADER_STORAGE_BUFFER, (GLsizeiptr)(shift.size() * sizeof(int)), shift.data(), GL_STREAM_DRAW);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    up = (long)k;
  }
  const RenderedObject& ro = obj.renderedObject;
  const dvec3 c = CameraRelative(ro.coordinates, ro.localOffset);
  const float unit = (float)(d->R * activeSizeExag());
  float proj[16];
  obj.renderedObject.perspective((float)(zoom * M_PI / 180.0), fbHeight > 0 ? (float)fbWidth / (float)fbHeight : 1.0f,
                                 RenderedObject::sZNear, RenderedObject::sZFar, proj);
  glUseProgram(prog);
  auto U = [&](const char* n) { return glGetUniformLocation(prog, n); };
  glUniformMatrix4fv(U("uProj"), 1, GL_FALSE, proj);
  glUniformMatrix3fv(U("uViewRot"), 1, GL_TRUE, camMatrix);
  glUniform3f(U("uCom"), (float)c.x, (float)c.y, (float)c.z);
  glUniform1f(U("uUnit"), unit);
  glUniform1f(U("uBox"), (float)d->box);
  glUniform1f(U("uMixT"), 0.0f);
  glUniform3f(U("uCamera"), 0.0f, 0.0f, 0.0f);
  glUniform3f(U("uPointCoordinates"), (float)c.x, (float)c.y, (float)c.z);
  glUniform1f(U("uPlanetRadius"), unit);
  glUniform3f(U("uDustCol"), 0.30f, 0.25f, 0.21f);
  glUniform1f(U("uHotGain"), 0.0f);
  glUniform1f(U("uHotSqueeze"), 0.0f);
  const int nl = (int)std::min({ro.litPositions.size(), ro.litColors.size(), (size_t)8});
  glUniform1i(U("uLightCount"), nl);
  if (nl > 0) { glUniform3fv(U("uLightPositions"), nl, &ro.litPositions[0].x); glUniform3fv(U("uLightColors"), nl, &ro.litColors[0].x); }
  glUniform1i(U("uRealistic"), realisticRasterView ? 1 : 0);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 14, bufNow);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 15, bufNow);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 16, bufFrom);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 17, bufShift);
  glBindVertexArray(vao);
  glEnable(GL_BLEND);
  glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  glDisable(GL_CULL_FACE);
  glDepthMask(GL_FALSE);
  int row0 = 0;
  for (size_t s = 0; s < d->sheets.size(); ++s) {
    const Sheet& sh = d->sheets[s];
    glUniform1i(U("uRow0"), row0); row0 += sh.nr;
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
