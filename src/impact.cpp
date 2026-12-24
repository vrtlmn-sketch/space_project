// A small body striking a larger one: the planet stays whole and gets a crater.
//
// Planet-sized collisions are worked out as particles (collision.cpp). A body
// under kImpactRatio of the other's radius would get a handful of particles or
// none at all, so its impact is built from the crater scaling laws instead:
// how wide and deep the crater is from the impactor's size, speed and density
// and the planet's gravity (Collins, Melosh and Marcus 2005), and the rock it
// throws out as particles on their own orbits round the planet, from the
// ejection model of Housen and Holsapple (2011): faster and earlier near the
// middle, slower and later toward the rim, at about 45 degrees. Every particle's
// place is a function of time alone (a Kepler orbit), so scrubbing and running
// backwards show the same thing as playing.
#include "collision.h"
#include "physicsObject.h"
#include "renderer.h"
#include "units.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

GLuint compileShaderFromFile(const std::string& path, GLenum type);   // renderer.cpp

namespace {
constexpr double kAUm = 1.495978707e11, kMsunKg = 1.98892e30, kGsi = 6.674e-11, kYrS = 3.15576e7, kPi = 3.14159265358979323846;
constexpr double kSunArea = 6.0872e18;              // the Sun's surface, m^2
constexpr int    kRock = 14000, kVapour = 2500;

vec3 bodyColour(double T) {                          // the colour hot matter is drawn with (collision_light.glsl)
  const double t = std::clamp(std::min(T * (T < 4200 ? 0.47 : T > 6200 ? 0.60 : 0.47 + 0.13 * (T - 4200) / 2000), 3200.0), 1000.0, 6600.0) / 100.0;
  vec3 c{1.0f, (float)std::clamp(0.39008 * std::log(t) - 0.63184, 0.0, 1.0), t <= 19.0 ? 0.0f : (float)std::clamp(0.54321 * std::log(t - 10.0) - 1.19625, 0.0, 1.0)};
  const double s = std::clamp((T - 2800.0) / 3100.0, 0.0, 1.0);
  c.y *= (float)(0.34 + 0.66 * s * s * (3 - 2 * s));
  const float l = std::max(0.2126f * c.x + 0.7152f * c.y + 0.0722f * c.z, 1e-3f);
  return c * (1.0f / l);
}

struct Model {
  double Rm{}, Ri{}, g{}, v{}, sinT{1}, Dtc{}, Df{}, alpha{}, tForm{1}, E{}, mI{}, depth{0.2}, rim{0.04};
  bool complex{false};
};

// Ri metres, MI kg, v m/s: what is left of the impactor when it reaches the ground.
Model modelFor(const PhysicsObject& T, double Ri, double MI, double v, double rhoI, double sinT) {
  Model m;
  m.Rm = (double)T.visualRadius * kAUm; m.Ri = Ri;
  const double MT = T.data.mass * kMsunKg;
  m.mI = MI;
  m.g = kGsi * MT / (m.Rm * m.Rm);
  const double rhoT = MT / (4.18879 * m.Rm * m.Rm * m.Rm);
  m.v = v;
  m.sinT = std::clamp(sinT, 0.1, 1.0);
  // Transient crater, then the final one: a simple bowl widened a quarter, or
  // past the simple-to-complex size (3.2 km on the Earth, by gravity) one whose
  // walls slumped into terraces round a flat floor and a central peak.
  m.Dtc = 1.161 * std::cbrt(rhoI / rhoT) * std::pow(2.0 * m.Ri, 0.78) * std::pow(m.v, 0.44) * std::pow(m.g, -0.22) * std::cbrt(m.sinT);
  const double Dc = 3200.0 * 9.81 / m.g;
  m.complex = 1.25 * m.Dtc > Dc;
  m.Df = m.complex ? 1.17 * std::pow(m.Dtc, 1.13) / std::pow(Dc, 0.13) : 1.25 * m.Dtc;
  m.alpha = std::min(m.Df / (2.0 * m.Rm), 1.0);
  m.tForm = std::max(0.8 * std::sqrt(m.Dtc / m.g), 1.0);
  m.E = 0.5 * MI * m.v * m.v;
  m.depth = m.complex ? std::clamp(0.1 * std::pow(Dc / m.Df, 0.25), 0.015, 0.1) : 0.2;
  m.rim = m.complex ? 0.2 * m.depth : 0.18 * m.depth;
  return m;
}

// One piece of thrown-out rock or vapour, on a Kepler orbit round the planet's
// middle (lengths in planet radii, time in seconds from contact): where it is
// is a function of time alone.
struct Ej { float P[3], a, Q[3], b, e, n, M0, tL, tLand, T0, s0, kind; };
static_assert(sizeof(Ej) == 16 * sizeof(float), "four vec4 attributes");

struct Impact {
  int target{-1}, impactor{-1};
  double clock0{0};                 // the simulation clock at contact, years
  Model m;
  dvec3 dirBody{};                  // the crater's middle in the target's own axes
  dvec3 site{};                     // and in world axes at contact (the frame the thrown-out orbits are in)
  float seed{0};
  double tEnd{0};                   // seconds after contact when the last piece is down
  std::vector<Ej> ej;
  GLuint vbo{0}, vao{0};
};
std::vector<Impact> gImpacts;

dvec3 cross3(const dvec3& a, const dvec3& b) { return dvec3{a.y*b.z - a.z*b.y, a.z*b.x - a.x*b.z, a.x*b.y - a.y*b.x}; }
double dot3(const dvec3& a, const dvec3& b) { return a.x*b.x + a.y*b.y + a.z*b.z; }

// c: the crater's middle (unit, world axes); down: along the ground the way the impactor was going.
void throwOut(Impact& im, const dvec3& c, const dvec3& down) {
  const Model& m = im.m;
  const dvec3 side = cross3(c, down);
  const double mu = m.g / m.Rm;                                   // GM / R^3, per s^2
  const double vEsc = std::sqrt(2.0 * m.g * m.Rm), Xr = 0.5 * m.Dtc, x0 = std::min(m.Ri, 0.5 * Xr);
  unsigned rng = 2166136261u ^ (unsigned)(im.seed * 1000.0f);
  auto uni = [&]{ rng = rng * 1664525u + 1013904223u; return (double)(rng >> 8) / 16777216.0; };
  im.ej.clear(); im.ej.reserve(kRock + kVapour);
  im.tEnd = 0.0;
  for (int k = 0; k < kRock + kVapour; ++k) {
    const bool vap = k >= kRock;
    // Rock from all through the crater, by volume (so most of it from the outer
    // part, slow, landing near); vapour and melt from round where it struck.
    const double u = uni();
    const double x = vap ? x0 * std::pow(3.0, u) : std::cbrt(u * (Xr * Xr * Xr - x0 * x0 * x0) + x0 * x0 * x0);
    const double phi = uni() * 2.0 * kPi;
    double v = vap ? (0.12 + 0.38 * uni()) * m.v
                   : std::min(0.55 * std::sqrt(m.g * Xr) * std::pow(x / Xr, -1.0 / 0.55) * std::sqrt(std::max(1.0 - x / (1.2 * Xr), 0.03)), 0.5 * m.v);
    v *= 1.0 + 0.5 * (1.0 - m.sinT) * std::cos(phi);              // more of it thrown on the way it was going
    v *= 0.85 + 0.3 * uni();
    v = std::min(v, 0.985 * vEsc);
    const double beta = (vap ? 25.0 + 45.0 * uni() : 45.0 + 16.0 * (uni() - 0.5)) * kPi / 180.0;
    const double psi = x / m.Rm;
    const dvec3 ut = down * std::cos(phi) + side * std::sin(phi);
    const dvec3 r0 = c * std::cos(psi) + ut * std::sin(psi);
    const dvec3 h  = ut * std::cos(psi) - c * std::sin(psi);
    const dvec3 v0 = (h * std::cos(beta) + r0 * std::sin(beta)) * (v / m.Rm);
    // Its orbit, from where and how fast it left.
    const dvec3 hv = cross3(r0, v0);
    const double vv = dot3(v0, v0), a = -mu / (2.0 * (0.5 * vv - mu));
    const dvec3 ev = cross3(v0, hv) * (1.0 / mu) - r0;
    const double e = std::sqrt(dot3(ev, ev));
    if (!(e > 1e-9) || !(a > 0.0)) continue;
    const dvec3 P = ev * (1.0 / e), Q = normalize(cross3(normalize(hv), P));
    const double n = std::sqrt(mu / (a * a * a));
    const double E0 = std::atan2(dot3(r0, v0) / (e * std::sqrt(mu * a)), (1.0 - 1.0 / a) / e);
    const double M0 = E0 - e * std::sin(E0), E1 = 2.0 * kPi - E0, M1 = E1 - e * std::sin(E1);
    const double tL = vap ? 0.02 * m.tForm * uni() : m.tForm * std::pow(x / Xr, 2.8);
    const double flight = std::min((M1 - M0) / n, 4.0 * 3600.0);   // what flies on for longer fades out by then
    Ej p;
    p.P[0] = (float)P.x; p.P[1] = (float)P.y; p.P[2] = (float)P.z; p.a = (float)a;
    p.Q[0] = (float)Q.x; p.Q[1] = (float)Q.y; p.Q[2] = (float)Q.z; p.b = (float)(a * std::sqrt(std::max(1.0 - e * e, 0.0)));
    p.e = (float)e; p.n = (float)n; p.M0 = (float)M0; p.tL = (float)tL; p.tLand = (float)(tL + flight);
    const double fast = std::clamp(m.v / 12e3, 0.45, 1.0);
    p.T0 = vap ? (float)((4500.0 + 4500.0 * uni()) * std::clamp(m.v / 15e3, 0.4, 1.0))
               : (float)(300.0 + 2400.0 * std::pow(x0 / x, 1.5) * fast * fast);
    p.s0 = (float)((vap ? 0.10 : 0.045 * (0.7 + 0.6 * uni())) * Xr / m.Rm);
    p.kind = vap ? 1.0f : 0.0f;
    im.ej.push_back(p);
    im.tEnd = std::max(im.tEnd, tL + flight);
  }
}

// The heat of the melt on the crater's floor and of the rock thrown round it.
double meltHeat(double age, const Model& m) { return 2100.0 * std::pow(1.0 + age / 600.0, -0.25) + 3000.0 * std::exp(-age / (0.5 * m.tForm)); }
double blanketHeat(double age) { return 1400.0 * std::pow(1.0 + age / 300.0, -0.4); }

// ---- Through the air ----------------------------------------------------
// The fall is worked out once, when the body reaches the top of the air, as in
// Collins, Melosh and Marcus (2005) with ablation added: drag slows it, the heat
// of the air in front of it boils its surface away (Ceplecha's ablation
// coefficient), and once the pressure in front of it beats its strength it
// breaks up and the pieces spread sideways as one pancake (up to 7 times as
// wide), which the air stops quickly. What is left at the ground makes the
// crater; what stops in the air is an airburst; what boils away is a meteor.
// Every glowing and smoking piece of its trail is a function of time alone.
constexpr double kLsun = 3.828e26, kLumShare = 0.1;          // a tenth of the energy it leaves in the air is light
constexpr double kTauFast = 0.1, kTauTrain = 3.0;            // seconds: the head's wake and the train that glows after it
constexpr double kSmokeLife = 3600.0;                        // seconds before its dust has spread to nothing
constexpr int    kGlowPts = 2000, kSmokePts = 2000;

double airRho0(const PhysicsObject& T) { return T.atmosphereEnabled ? (T.airDensity >= 0.0f ? (double)T.airDensity : 1.225) : 0.0; }
double gravityOf(const PhysicsObject& T) { const double Rm = (double)T.visualRadius * kAUm; return kGsi * T.data.mass * kMsunKg / (Rm * Rm); }
double scaleHeight(double g) { return 7200.0 * 9.81 / g; }  // the Earth's mean from 0 to 100 km, by gravity
double airTop(double g) { return 12.0 * scaleHeight(g); }    // where it starts to count, metres
double strengthOf(double rho) { return std::pow(10.0, 2.107 + 0.0624 * std::sqrt(rho)); }   // Pa (Collins et al.)
double plasmaHeat(double v) { return std::clamp(3500.0 + 0.2 * v, 4000.0, 8000.0); }       // K, for its colour

struct Fall {
  std::vector<double> t, phi, h, v, m, r, P;    // P: power left in the air, W
  bool ground{false};
  double vG{0}, mG{0}, sinG{1};
  double E{0}, tPeak{0};
};

Fall fallThrough(double Rm, double g, double rho0, double r0, double m0, double rhoI, double v0, double sinT0) {
  Fall f;
  // Stone boils away readily and its pieces spread to 7 times its width; iron
  // keeps more of itself and its pieces stay closer (fitted to Meteor Crater:
  // about 12 km/s at the ground, Melosh and Collins 2005).
  const double ir = std::clamp((rhoI - 4000.0) / 3000.0, 0.0, 1.0);
  const double H = scaleHeight(g), Y = strengthOf(rhoI), sig = 1.4e-8 + (0.3e-8 - 1.4e-8) * ir, Cd = 1.0, rMax = (7.0 - 3.0 * ir) * r0;
  struct S { double h, phi, v, th, m, r, rd; };
  bool broken = false;
  auto deriv = [&](const S& s, double& P) {
    const double ra = rho0 * std::exp(-std::max(s.h, 0.0) / H), A = kPi * s.r * s.r, F = 0.5 * Cd * ra * A * s.v * s.v;
    const double dm = -sig * F * s.v;
    const double gh = g * (Rm / (Rm + s.h)) * (Rm / (Rm + s.h));
    S d;
    d.h = -s.v * std::sin(s.th);
    d.phi = s.v * std::cos(s.th) / (Rm + s.h);
    d.v = -F / s.m + gh * std::sin(s.th);
    d.th = gh * std::cos(s.th) / s.v - s.v * std::cos(s.th) / (Rm + s.h);
    d.m = dm;
    d.r = s.rd;
    d.rd = broken && s.r < rMax ? Cd * ra * s.v * s.v / (rhoI * s.r) : 0.0;
    P = F * s.v - 0.5 * s.v * s.v * dm;
    return d;
  };
  S s{airTop(g), 0.0, v0, std::asin(std::clamp(sinT0, 0.02, 1.0)), m0, r0, 0.0};
  double t = 0.0, P = 0.0;
  deriv(s, P);
  auto push = [&] { f.t.push_back(t); f.phi.push_back(s.phi); f.h.push_back(s.h); f.v.push_back(s.v); f.m.push_back(s.m); f.r.push_back(s.r); f.P.push_back(P); };
  push();
  for (int it = 0; it < 400000; ++it) {
    const double ra = rho0 * std::exp(-std::max(s.h, 0.0) / H);
    if (!broken && ra * s.v * s.v > Y) broken = true;
    const double dt = std::clamp(30.0 / s.v, 1e-4, 0.01);
    double P1, P2;
    const S k1 = deriv(s, P1);
    S mid{s.h + 0.5 * dt * k1.h, s.phi + 0.5 * dt * k1.phi, s.v + 0.5 * dt * k1.v, s.th + 0.5 * dt * k1.th,
          std::max(s.m + 0.5 * dt * k1.m, 1e-9 * m0), s.r + 0.5 * dt * k1.r, s.rd + 0.5 * dt * k1.rd};
    const S k2 = deriv(mid, P2);
    S n{s.h + dt * k2.h, s.phi + dt * k2.phi, s.v + dt * k2.v, s.th + dt * k2.th,
        std::max(s.m + dt * k2.m, 1e-9 * m0), std::min(s.r + dt * k2.r, rMax), s.r + dt * k2.r >= rMax ? 0.0 : s.rd + dt * k2.rd};
    if (n.h <= 0.0) {                                         // it reaches the ground
      const double a = s.h / std::max(s.h - n.h, 1e-9);
      s = S{0.0, s.phi + a * (n.phi - s.phi), s.v + a * (n.v - s.v), s.th + a * (n.th - s.th), s.m + a * (n.m - s.m), s.r + a * (n.r - s.r), 0.0};
      t += a * dt; P = P2; push();
      f.ground = true; f.vG = s.v; f.mG = s.m; f.sinG = std::sin(s.th);
      break;
    }
    s = n; t += dt; P = P2; push();
    // Slowed to the speed of a falling stone (what is left falls dark, as meteorites),
    // boiled away, or back out into space.
    if (s.v < 1500.0 || s.m < 1e-6 * m0 || s.h > airTop(g) * 1.001 || t > 600.0) break;
  }
  double pk = 0.0;
  for (size_t k = 1; k < f.t.size(); ++k) {
    f.E += 0.5 * (f.P[k] + f.P[k - 1]) * (f.t[k] - f.t[k - 1]);
    if (f.P[k] > pk) { pk = f.P[k]; f.tPeak = f.t[k]; }
  }
  return f;
}

struct TrailPt { float P[3], tb, E, s0, w0, Tg, m, kind, pad0, pad1; };
static_assert(sizeof(TrailPt) == 12 * sizeof(float), "three vec4 attributes");

struct Entry {
  int target{-1}, impactor{-1};
  unsigned step{0};                 // the impactor's step it came in on (for one that flies on whole)
  double clock0{0};                 // the simulation clock as it came in, years
  dvec3 e0{}, u{};                  // in the target's own axes: where it came in, and the way it goes over the ground
  double Rm{0}, g{0}, rho0{0};
  Fall f;
  std::vector<double> Ls;           // light at each of f.t, W (smoothed as the wake glows on)
  double yFast{0}, yTrain{0};       // the two parts of it at the end
  bool burst{false};                // stopped in the air with enough to make a blast
  double life{0};
  std::vector<TrailPt> pts;
  GLuint vbo{0}, vao{0};
};
std::vector<Entry> gEntries;

dvec3 entryPlace(const Entry& e, double phi, double h) {      // target's axes, planet radii
  return (e.e0 * std::cos(phi) + e.u * std::sin(phi)) * (1.0 + h / e.Rm);
}

double sampleAt(const std::vector<double>& t, const std::vector<double>& y, double x) {
  if (x <= t.front()) return y.front();
  if (x >= t.back()) return y.back();
  const size_t k = (size_t)(std::upper_bound(t.begin(), t.end(), x) - t.begin());
  const double a = (x - t[k - 1]) / std::max(t[k] - t[k - 1], 1e-12);
  return y[k - 1] + a * (y[k] - y[k - 1]);
}

// The glowing head's radius at time t, metres (as its trail points are made).
double headSize(const Entry& e, double t) {
  const Fall& f = e.f;
  const double H = scaleHeight(e.g), h = sampleAt(f.t, f.h, t), p = e.rho0 * std::exp(-h / H) * e.g * H;
  const double v = std::max(sampleAt(f.t, f.v, t), 1.0);
  return std::max({3.0 * sampleAt(f.t, f.r, t), 0.05 * std::sqrt(std::max(sampleAt(f.t, f.P, t) / v, 0.0) / std::max(p, 1e-6)), 2.0});
}

void buildTrail(Entry& e, double rho0) {
  e.rho0 = rho0;
  const Fall& f = e.f;
  const size_t n = f.t.size();
  const double H = scaleHeight(e.g);
  // The light, as the points will give it out: each part of the energy glows
  // on for a moment in the wake and a little longer in the train.
  e.Ls.assign(n, 0.0);
  double y1 = 0.0, y2 = 0.0;
  for (size_t k = 1; k < n; ++k) {
    const double dt = f.t[k] - f.t[k - 1], P = kLumShare * 0.5 * (f.P[k] + f.P[k - 1]);
    const double a1 = std::exp(-dt / kTauFast), a2 = std::exp(-dt / kTauTrain);
    y1 = y1 * a1 + P * (1.0 - a1); y2 = y2 * a2 + P * (1.0 - a2);
    e.Ls[k] = 0.85 * y1 + 0.15 * y2;
  }
  e.yFast = y1; e.yTrain = y2;
  // Where it starts to show: from a millionth of what it leaves in the air in all.
  double cum = 0.0; size_t k0 = 0;
  for (size_t k = 1; k < n; ++k) { cum += 0.5 * (f.P[k] + f.P[k - 1]) * (f.t[k] - f.t[k - 1]); if (cum < 1e-6 * f.E) k0 = k; }
  const double t0 = f.t[k0], t1 = f.t.back();
  std::vector<double> cumE(n, 0.0), cumM(n, 0.0), cumS(n, 0.0);
  for (size_t k = 1; k < n; ++k) {
    cumE[k] = cumE[k - 1] + 0.5 * (f.P[k] + f.P[k - 1]) * (f.t[k] - f.t[k - 1]);
    cumM[k] = cumM[k - 1] + std::max(f.m[k - 1] - f.m[k], 0.0);
    cumS[k] = cumS[k - 1] + 0.5 * (f.v[k] + f.v[k - 1]) * (f.t[k] - f.t[k - 1]);
  }
  auto at = [&](const std::vector<double>& y, double x) { return sampleAt(f.t, y, x); };
  auto place = [&](double x) { return entryPlace(e, at(f.phi, x), at(f.h, x)); };
  // The size of the hot wake round it: the line of energy it leaves, against the air's pressure there.
  auto wake = [&](double x) {
    const double h = at(f.h, x), p = rho0 * std::exp(-h / H) * e.g * H, v = std::max(at(f.v, x), 1.0);
    return 0.1 * std::sqrt(std::max(at(f.P, x) / v, 0.0) / std::max(p, 1e-6));
  };
  e.pts.clear(); e.pts.reserve(kGlowPts + kSmokePts);
  const double dtG = (t1 - t0) / kGlowPts;
  for (int i = 0; i < kGlowPts; ++i) {
    const double ta = t0 + i * dtG, tb = ta + dtG, tm = 0.5 * (ta + tb);
    const dvec3 p = place(tm);
    TrailPt q{};
    q.P[0] = (float)p.x; q.P[1] = (float)p.y; q.P[2] = (float)p.z; q.tb = (float)tm;
    q.E = (float)(kLumShare * (at(cumE, tb) - at(cumE, ta)));
    q.s0 = (float)std::max({3.0 * at(f.r, tm), 0.5 * wake(tm), 0.6 * at(f.v, tm) * dtG, 2.0});
    q.Tg = (float)plasmaHeat(at(f.v, tm));
    q.kind = 0.0f;
    e.pts.push_back(q);
  }
  // Its dust, by length along the way: what boiled off it.
  const double s0 = at(cumS, t0), s1 = cumS.back(), dS = (s1 - s0) / kSmokePts;
  std::vector<double> tOfS(kSmokePts + 1);
  for (int i = 0; i <= kSmokePts; ++i) {
    const double want = s0 + i * dS;
    const size_t k = (size_t)(std::lower_bound(cumS.begin(), cumS.end(), want) - cumS.begin());
    if (k == 0) { tOfS[i] = f.t.front(); continue; }
    if (k >= n) { tOfS[i] = f.t.back(); continue; }
    const double a = (want - cumS[k - 1]) / std::max(cumS[k] - cumS[k - 1], 1e-12);
    tOfS[i] = f.t[k - 1] + a * (f.t[k] - f.t[k - 1]);
  }
  for (int i = 0; i < kSmokePts; ++i) {
    const double ta = tOfS[i], tb = tOfS[i + 1], tm = 0.5 * (ta + tb);
    const dvec3 p = place(tm);
    TrailPt q{};
    q.P[0] = (float)p.x; q.P[1] = (float)p.y; q.P[2] = (float)p.z; q.tb = (float)tm;
    q.m = (float)(at(cumM, tb) - at(cumM, ta));
    q.w0 = (float)std::max({at(f.r, tm), wake(tm), 0.6 * dS, 1.0});
    q.kind = 1.0f;
    if (q.m > 0.0f) e.pts.push_back(q);
  }
  e.life = std::max(t1 + 8.0 * kTauTrain, t1 + kSmokeLife);
}

void deleteGl(GLuint& vbo, GLuint& vao) {
  if (vbo) glDeleteBuffers(1, &vbo);
  if (vao) glDeleteVertexArrays(1, &vao);
  vbo = vao = 0;
}

// The crater and what it throws out, at the clock it strikes. c: where, world
// axes; down: along the ground the way it was going; dirBody: c in the target's axes.
void strike(std::vector<PhysicsObject>& objs, int i, int j, const Model& m, const dvec3& c, const dvec3& down,
            const dvec3& dirBody, double clock0) {
  Impact im;
  im.target = i; im.impactor = j; im.m = m;
  im.clock0 = clock0;
  im.seed = (float)std::fmod(std::abs(c.x * 913.7 + c.y * 271.3 + c.z * 577.1), 97.0);
  im.dirBody = dirBody;
  im.site = c;
  throwOut(im, c, down);
  std::cerr << "[impact] " << objs[(size_t)j].name << " into " << objs[(size_t)i].name << ": " << m.v / 1000.0 << " km/s at "
            << std::asin(m.sinT) * 180.0 / kPi << " deg, crater " << m.Df / 1000.0 << " km (transient " << m.Dtc / 1000.0
            << "), " << m.E << " J, opens in " << m.tForm << " s\n";
  gImpacts.push_back(std::move(im));
}

// It is part of the planet from now on, its momentum with it.
void absorb(PhysicsObject& T, PhysicsObject& I, int i) {
  T.data.velocity += (I.data.velocity - T.data.velocity) * (I.data.mass / (T.data.mass + I.data.mass));
  I.absorbedInto = i; I.absorbedStep = I.shownSteps;
}

// A blast in the air and what it does to the cloud deck (cloud_blast.glsl).
// Eair J goes into the air at ground zero gz (the body's own axes); age s.
// The front: a strong shock (Sedov-Taylor, over a hemisphere) until it slows
// to the speed of sound, then sound. Its overpressure by scaled distance
// (1 psi, 0.07 atm, at 1.1 km for a kiloton and 11 km for a megaton), which
// sets how far the air is moved and where the condensation ring shows. The hole:
// the fireball's own size (70 m x kt^0.4) three times over, the cloud burned
// off by its heat and lifted by the air rising after it, filling back in an hour.
void addBlast(RenderedObject& ro, const dvec3& gz, double Eair, double age, double Rm, double rho0, double holeMin) {
  if (ro.blastN >= 4 || Eair <= 0.0 || age < 0.0) return;
  const double Y = Eair / 4.184e12, cY = std::cbrt(Y), rho = std::max(rho0, 1e-3), cs = 340.0;
  const double k = 1.03 * std::pow(2.0 * Eair / rho, 0.2);
  const double tS = std::pow(0.4 * k / cs, 1.0 / 0.6), RS = k * std::pow(tS, 0.4);
  const double R = age < tS ? k * std::pow(std::max(age, 1e-6), 0.4) : RS + cs * (age - tS);
  const double Z = std::max(R / cY, 1.0);
  const double p = 0.07 * std::pow(1100.0 / Z, 1.3) + 3.0 * std::pow(150.0 / Z, 3.0);   // overpressure / ambient
  const double W = 0.2 * R + 300.0;
  const double D = 0.8 * W * p / (1.0 + p);
  const double ring = 0.8 * std::clamp((p - 0.02) / 0.06, 0.0, 1.0) * (1.0 - std::clamp((p - 1.0) / 3.0, 0.0, 1.0));
  const double Rf = 70.0 * std::pow(Y, 0.4);
  double hole = std::max(3.0 * Rf, holeMin) * std::min(age / std::max(0.05 * std::pow(Y, 0.4), 0.1), 1.0);
  hole *= std::exp(-std::max(age - 600.0, 0.0) / 1800.0);
  const bool front = R < kPi * Rm && p > 0.003;
  if (!front && hole < 50.0) return;
  const int n = ro.blastN++;
  float* A = &ro.blastA[n * 4]; float* B = &ro.blastB[n * 4];
  A[0] = (float)gz.x; A[1] = (float)gz.y; A[2] = (float)gz.z;
  A[3] = front ? (float)(R / Rm) : 0.0f;
  B[0] = front ? (float)(D / Rm) : 0.0f; B[1] = (float)(W / Rm); B[2] = (float)(hole / Rm); B[3] = front ? (float)ring : 0.0f;
}

dvec3 toWorld(const double R[9], const dvec3& b) { return dvec3{R[0]*b.x + R[1]*b.y + R[2]*b.z, R[3]*b.x + R[4]*b.y + R[5]*b.z, R[6]*b.x + R[7]*b.y + R[8]*b.z}; }
dvec3 toBody(const double R[9], const dvec3& w) { return dvec3{R[0]*w.x + R[3]*w.y + R[6]*w.z, R[1]*w.x + R[4]*w.y + R[7]*w.z, R[2]*w.x + R[5]*w.y + R[8]*w.z}; }
}  // namespace

namespace collision {

bool ImpactSized(const PhysicsObject& a, const PhysicsObject& b) {
  return std::min(a.visualRadius, b.visualRadius) < kImpactRatio * std::max(a.visualRadius, b.visualRadius);
}

int ImpactPace(std::vector<PhysicsObject>& objs, std::vector<std::unique_ptr<CloudObject>>& clouds, Renderer& r, int wanted, int i, int j) {
  if (objs[(size_t)i].visualRadius < objs[(size_t)j].visualRadius) std::swap(i, j);
  PhysicsObject& T = objs[(size_t)i];
  PhysicsObject& I = objs[(size_t)j];
  if (I.absorbedInto >= 0) return wanted;            // played again: it is put inside at its recorded step
  const double dt = units::kDtYears * (double)r.simSpeed;
  const dvec3 d = I.physPos() - T.physPos(), v = I.data.velocity - T.data.velocity;
  const double vv = dot3(v, v), dv = dot3(d, v);
  if (vv <= 0.0) return wanted;
  const double V = std::sqrt(vv);
  const double Ri = (double)I.visualRadius * kAUm, MI = I.data.mass * kMsunKg, rhoI = MI / (4.18879 * Ri * Ri * Ri);

  // Into the air first, where it has any.
  const double rho0 = airRho0(T);
  bool entered = false;
  for (const Entry& e : gEntries) if (e.target == i && e.impactor == j) entered = true;
  if (rho0 > 0.0 && !entered) {
    const double g = gravityOf(T), top = airTop(g);
    const double St = (double)T.visualRadius + top / kAUm + (double)I.visualRadius;
    const double discT = dv * dv - vv * (dot3(d, d) - St * St);
    if (discT < 0.0) return wanted;                   // it misses the air, and the planet with it
    const double tauE = std::max((-dv - std::sqrt(discT)) / vv, 0.0);
    const dvec3 cE = normalize(d + v * tauE);
    const double sinT = std::clamp(-dot3(v, cE) / V, 0.0, 1.0);
    if (tauE >= dt) return std::clamp((int)(tauE / dt), 1, std::max(wanted, 1));
    // It comes into the air within this step.
    Entry e;
    e.target = i; e.impactor = j; e.step = I.shownSteps;
    e.clock0 = r.simClockYears + tauE;
    e.Rm = (double)T.visualRadius * kAUm; e.g = g;
    double R[9]; EulerDegToMat3d(T.renderedObject.rotationDeg, R);
    dvec3 hz = v * (1.0 / V) - cE * (dot3(v, cE) / V);
    if (dot3(hz, hz) < 1e-12) hz = cross3(cE, std::abs(cE.y) < 0.9 ? dvec3{0, 1, 0} : dvec3{1, 0, 0});
    hz = normalize(hz);
    e.e0 = toBody(R, cE); e.u = toBody(R, hz);
    e.f = fallThrough(e.Rm, g, rho0, Ri, MI, rhoI, V * kAUm / kYrS, sinT);
    buildTrail(e, rho0);
    const Fall& f = e.f;
    const bool whole = f.ground && f.vG > 0.9 * f.v.front() && f.mG > 0.9 * MI;
    std::cerr << "[entry] " << I.name << " into the air of " << T.name << ": " << V * kAUm / kYrS / 1000.0 << " km/s at "
              << std::asin(sinT) * 180.0 / kPi << " deg, strength " << strengthOf(rhoI) << " Pa, "
              << (f.ground ? "reaches the ground at " + std::to_string(f.vG / 1000.0) + " km/s with " + std::to_string(100.0 * f.mG / MI) + "% of its mass"
                           : "stops at " + std::to_string(sampleAt(f.t, f.h, f.t.back()) / 1000.0) + " km")
              << ", " << f.E << " J left in the air, brightest at " << sampleAt(f.t, f.h, f.tPeak) / 1000.0 << " km\n";
    if (!whole) {
      // The air has it: it is drawn by its glow from now on, and the planet has its momentum.
      absorb(T, I, i);
      if (f.ground && f.vG > 2000.0) {
        const dvec3 b = normalize(entryPlace(e, f.phi.back(), 0.0));
        const dvec3 down = normalize(e.u * std::cos(f.phi.back()) - e.e0 * std::sin(f.phi.back()));
        const Model m = modelFor(T, Ri, f.mG, f.vG, rhoI, f.sinG);
        strike(objs, i, j, m, toWorld(R, b), toWorld(R, down), b, e.clock0 + f.t.back() / kYrS);
      }
      e.burst = !f.ground && f.E > 4e13;
    }
    gEntries.push_back(std::move(e));
    return wanted;
  }

  // At the ground: an airless world, or one large enough that the air hardly touched it.
  const double S = (double)T.visualRadius + (double)I.visualRadius;
  const double disc = dv * dv - vv * (dot3(d, d) - S * S);
  if (disc < 0.0) return wanted;
  const double tau = std::max((-dv - std::sqrt(disc)) / vv, 0.0);        // years to contact
  const dvec3 c = normalize(d + v * tau);
  const Model m = modelFor(T, Ri, MI, V * kAUm / kYrS, rhoI, -dot3(v, c) / V);
  if (tau >= dt) return std::clamp((int)(tau / dt), 1, std::max(wanted, 1));
  // It strikes within this step.
  double R[9]; EulerDegToMat3d(T.renderedObject.rotationDeg, R);
  dvec3 down = v * (1.0 / V) - c * (dot3(v, c) / V);
  if (dot3(down, down) < 1e-8) down = cross3(c, std::abs(c.y) < 0.9 ? dvec3{0, 1, 0} : dvec3{1, 0, 0});
  strike(objs, i, j, m, c, normalize(down), toBody(R, c), r.simClockYears + tau);
  absorb(T, I, i);
  return wanted;
}

void ImpactsCarryOn(std::vector<PhysicsObject>& objs) {
  // What came into the air: kept if it came in by the step shown, else it has not happened.
  for (size_t k = 0; k < gEntries.size();) {
    Entry& e = gEntries[k];
    if (e.impactor < 0 || e.impactor >= (int)objs.size()) { ++k; continue; }
    PhysicsObject& I = objs[(size_t)e.impactor];
    const bool keep = I.absorbedInto >= 0 ? I.shownSteps >= I.absorbedStep : I.shownSteps >= e.step;
    if (keep) { e.step = 0; if (I.absorbedInto >= 0) I.absorbedStep = 0; ++k; continue; }
    I.absorbedInto = -1;
    deleteGl(e.vbo, e.vao);
    gEntries.erase(gEntries.begin() + (long)k);
  }
  for (size_t k = 0; k < gImpacts.size();) {
    Impact& im = gImpacts[k];
    if (im.impactor < 0 || im.impactor >= (int)objs.size()) { ++k; continue; }
    PhysicsObject& I = objs[(size_t)im.impactor];
    if (I.absorbedInto >= 0 && I.shownSteps >= I.absorbedStep) { I.absorbedStep = 0; ++k; continue; }
    // Shown from before it struck, and what comes after is dropped: it has not happened.
    I.absorbedInto = -1;
    if (im.vbo) glDeleteBuffers(1, &im.vbo);
    if (im.vao) glDeleteVertexArrays(1, &im.vao);
    gImpacts.erase(gImpacts.begin() + (long)k);
  }
}

void ForgetImpacts(std::vector<PhysicsObject>& objs) {
  for (Impact& im : gImpacts) {
    if (im.vbo) glDeleteBuffers(1, &im.vbo);
    if (im.vao) glDeleteVertexArrays(1, &im.vao);
  }
  gImpacts.clear();
  for (Entry& e : gEntries) deleteGl(e.vbo, e.vao);
  gEntries.clear();
  for (auto& o : objs) o.absorbedInto = -1;
}

void Dress(std::vector<PhysicsObject>& objs, double clockYears, float hotGain) {
  for (auto& o : objs) {
    o.renderedObject.craterN = 0;
    o.renderedObject.blastN = 0;
    o.impactAir = PhysicsObject::ImpactAirState{};
    o.impactLightCol = vec3{0, 0, 0};
  }
  // On the way in: the air in front of it is squeezed into a glowing plasma.
  for (size_t i = 0; i < objs.size(); ++i) {
    PhysicsObject& T = objs[i];
    if (!T.simulateCollision || airRho0(T) <= 0.0 || T.inertSlot()) continue;
    const double top = (double)T.visualRadius + airTop(gravityOf(T)) / kAUm;
    for (size_t j = 0; j < objs.size(); ++j) {
      const PhysicsObject& I = objs[j];
      if (j == i || !I.simulateCollision || I.inertSlot() || I.physGroup() != T.physGroup() || !ImpactSized(T, I) || I.visualRadius >= T.visualRadius) continue;
      const dvec3 d = I.physPos() - T.physPos(), v = I.data.velocity - T.data.velocity;
      const double D = std::sqrt(dot3(d, d));
      if (D > top + I.visualRadius || dot3(d, v) >= 0.0) continue;
      auto& a = T.impactAir;
      a.on = true; a.other = vec3(d); a.otherR = I.visualRadius; a.hit = vec3(d * (1.0 / D)); a.since = -1.0f;
      a.band = (float)std::max(4.0 * I.visualRadius, 0.03 * (top - T.visualRadius));
      a.plasma = (float)std::clamp(std::sqrt(dot3(v, v)) * kAUm / kYrS / 20e3, 0.3, 1.0);
    }
  }
  for (const Impact& im : gImpacts) {
    if (im.target < 0 || im.target >= (int)objs.size()) continue;
    PhysicsObject& T = objs[(size_t)im.target];
    const double age = (clockYears - im.clock0) * kYrS;
    if (age < 0.0) continue;
    const Model& m = im.m;
    RenderedObject& ro = T.renderedObject;
    if (ro.craterN < 4) {
      const int n = ro.craterN++;
      float* A = &ro.craterA[n * 4]; float* B = &ro.craterB[n * 4]; float* C = &ro.craterC[n * 4];
      A[0] = (float)im.dirBody.x; A[1] = (float)im.dirBody.y; A[2] = (float)im.dirBody.z;
      A[3] = (float)(m.alpha * std::min(1.0, std::sqrt(age / m.tForm)));
      B[0] = (float)m.depth; B[1] = (float)m.rim; B[2] = (float)meltHeat(age, m); B[3] = (float)blanketHeat(age);
      C[0] = m.complex ? 1.0f : 0.0f; C[1] = im.seed; C[2] = hotGain; C[3] = gHotSqueeze;
    }
    double R[9]; EulerDegToMat3d(ro.rotationDeg, R);
    const dvec3 c{R[0]*im.dirBody.x + R[1]*im.dirBody.y + R[2]*im.dirBody.z,
                  R[3]*im.dirBody.x + R[4]*im.dirBody.y + R[5]*im.dirBody.z,
                  R[6]*im.dirBody.x + R[7]*im.dirBody.y + R[8]*im.dirBody.z};
    // The blast moves the clouds: a tenth of the blow goes into the air.
    if (T.atmosphereEnabled) addBlast(ro, im.dirBody, 0.1 * m.E, age, m.Rm, airRho0(T), 1.0 * m.Dtc);
    // The blast in the air, hot near the crater only; the air over it thrown off.
    const double Ts = std::sqrt(m.Rm * m.Rm * m.Rm / (m.g * m.Rm * m.Rm));    // the planet's own time unit, seconds
    if (T.atmosphereEnabled && age < 40.0 * Ts) {
      auto& a = T.impactAir;
      a.on = true; a.other = vec3(c * (20.0 * T.visualRadius)); a.otherR = 0.0f; a.hit = vec3(c);
      a.since = (float)(age / Ts); a.rate = (float)(2000.0 / m.Rm * Ts); a.hard = 0.6f;
      a.band = 0.0f; a.plasma = 0.0f; a.scale = (float)std::clamp(3.0 * m.alpha, 0.03, 1.0);
    }
    // The fireball: the vapour's heat over a hemisphere that grows as it rises.
    const double Tv = 300.0 + (7000.0 * std::clamp(m.v / 15e3, 0.4, 1.0) - 300.0) / (1.0 + age / (0.3 * m.tForm));
    const double rf = 0.5 * m.Dtc * std::min(0.6 + age / m.tForm, 4.0);
    const double L = 2.0 * kPi * rf * rf / kSunArea * std::exp(-25924.0 / Tv + 25924.0 / 5772.0)    // its visible light against the Sun's
                   * HotSqueezeShare(std::min(4.8e6 * std::exp(-25924.0 / Tv), 2.0e4));
    if (L > 0.0) {
      const vec3 col = bodyColour(Tv) * (float)L;
      if (col.x + col.y + col.z > T.impactLightCol.x + T.impactLightCol.y + T.impactLightCol.z) {
        T.impactLightCol = col;
        T.impactLightOff = c * (((double)T.visualRadius * kAUm + 0.5 * rf) / kAUm);
      }
    }
  }
  // Through the air: the head's light, where it is; the blast of one that burst.
  for (const Entry& e : gEntries) {
    if (e.target < 0 || e.target >= (int)objs.size()) continue;
    PhysicsObject& T = objs[(size_t)e.target];
    const double age = (clockYears - e.clock0) * kYrS;
    const Fall& f = e.f;
    if (age < 0.0 || age > e.life || f.t.size() < 2) continue;
    double R[9]; EulerDegToMat3d(T.renderedObject.rotationDeg, R);
    const double tEnd = f.t.back();
    const double W = age <= tEnd ? sampleAt(f.t, e.Ls, age)
                                 : 0.85 * e.yFast * std::exp(-(age - tEnd) / kTauFast) + 0.15 * e.yTrain * std::exp(-(age - tEnd) / kTauTrain);
    const double ta = std::min(age, tEnd), hs = headSize(e, ta);
    const double L = W / kLsun * HotSqueezeShare(W / (4.0 * kPi * hs * hs * 1361.0));
    if (L > 0.0) {
      const vec3 col = bodyColour(plasmaHeat(sampleAt(f.t, f.v, ta))) * (float)L;
      if (col.x + col.y + col.z > T.impactLightCol.x + T.impactLightCol.y + T.impactLightCol.z) {
        T.impactLightCol = col;
        T.impactLightOff = toWorld(R, entryPlace(e, sampleAt(f.t, f.phi, ta), sampleAt(f.t, f.h, ta))) * (double)T.visualRadius;
      }
    }
    const double since = age - f.tPeak;
    // A burst moves the clouds under it with what it left in the air, half of
    // which went out as light.
    if (e.burst && T.atmosphereEnabled && since >= 0.0)
      addBlast(T.renderedObject, normalize(entryPlace(e, sampleAt(f.t, f.phi, f.tPeak), 0.0)), 0.5 * f.E, since, e.Rm, e.rho0, 0.0);
    if (e.burst && T.atmosphereEnabled && since >= 0.0 && since < 1200.0) {
      const double Ts = std::sqrt(e.Rm / e.g);
      const dvec3 c = normalize(toWorld(R, entryPlace(e, sampleAt(f.t, f.phi, f.tPeak), 0.0)));
      const double Rb = 15e3 * std::cbrt(f.E / 4.184e15);      // what it flattens: 15 km for a megaton
      auto& a = T.impactAir;
      a.on = true; a.other = vec3(c * (20.0 * T.visualRadius)); a.otherR = 0.0f; a.hit = vec3(c);
      a.since = (float)(since / Ts); a.rate = (float)(2000.0 / e.Rm * Ts); a.hard = 0.6f;
      a.band = 0.0f; a.plasma = 0.0f; a.scale = (float)std::clamp(Rb / e.Rm, 0.002, 1.0);
    }
  }
}

}  // namespace collision

// The rock and vapour thrown out, as soft sprites lit by the Sun and glowing by their heat.
void Renderer::DrawImpacts(std::vector<PhysicsObject>& objs) {
  if ((gImpacts.empty() && gEntries.empty()) || rayTracerView) return;
  auto build = [](const char* v, const char* f) -> GLuint {
    GLuint vs = compileShaderFromFile(v, GL_VERTEX_SHADER), fs = compileShaderFromFile(f, GL_FRAGMENT_SHADER), p = 0;
    GLint ok = 0;
    if (vs && fs) {
      p = glCreateProgram();
      glAttachShader(p, vs); glAttachShader(p, fs); glLinkProgram(p);
      glGetProgramiv(p, GL_LINK_STATUS, &ok);
      if (!ok) { char log[2048]; glGetProgramInfoLog(p, sizeof log, nullptr, log); std::cerr << "[impact] " << log << "\n"; glDeleteProgram(p); p = 0; }
    }
    if (vs) glDeleteShader(vs);
    if (fs) glDeleteShader(fs);
    return p;
  };
  static GLuint prog = 0, trailProg = 0; static bool failed = false;
  if (failed) return;
  if (!prog) {
    prog = build("src/shaders/impactVert.glsl", "src/shaders/impactFrag.glsl");
    trailProg = build("src/shaders/trailVert.glsl", "src/shaders/trailFrag.glsl");
    if (!prog || !trailProg) { failed = true; return; }
  }
  GLint vp[4]; glGetIntegerv(GL_VIEWPORT, vp);
  float proj[16];
  bool setUp = false;
  for (Impact& im : gImpacts) {
    if (im.target < 0 || im.target >= (int)objs.size() || im.ej.empty()) continue;
    PhysicsObject& T = objs[(size_t)im.target];
    const double age = (simClockYears - im.clock0) * kYrS;
    if (age < 0.0 || age > im.tEnd) continue;
    if (!im.vbo) {
      glGenVertexArrays(1, &im.vao); glGenBuffers(1, &im.vbo);
      glBindVertexArray(im.vao);
      glBindBuffer(GL_ARRAY_BUFFER, im.vbo);
      glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(im.ej.size() * sizeof(Ej)), im.ej.data(), GL_STATIC_DRAW);
      for (int a = 0; a < 4; ++a) {
        glEnableVertexAttribArray((GLuint)a);
        glVertexAttribPointer((GLuint)a, 4, GL_FLOAT, GL_FALSE, sizeof(Ej), (const void*)(sizeof(float) * 4 * a));
      }
      glBindVertexArray(0);
    }
    const RenderedObject& ro = T.renderedObject;
    if (!setUp) {
      setUp = true;
      T.renderedObject.perspective((float)(zoom * M_PI / 180.0), fbHeight > 0 ? (float)fbWidth / (float)fbHeight : 1.0f,
                                   RenderedObject::sZNear, RenderedObject::sZFar, proj);
      glUseProgram(prog);
      glUniformMatrix4fv(glGetUniformLocation(prog, "uProj"), 1, GL_FALSE, proj);
      glUniformMatrix3fv(glGetUniformLocation(prog, "uViewRot"), 1, GL_TRUE, camMatrix);
      glUniform1f(glGetUniformLocation(prog, "uPxPerRad"), (float)((double)vp[3] / (2.0 * std::tan((double)zoom * M_PI / 360.0))));
      glUniform1f(glGetUniformLocation(prog, "uHotGain"), std::exp2(hotMatterStops));
      glUniform1f(glGetUniformLocation(prog, "uHotSqueeze"), 1.0f - hotMatterRange);
      glEnable(GL_PROGRAM_POINT_SIZE);
      glEnable(GL_BLEND);
      glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
      glDepthMask(GL_FALSE);
    }
    auto U = [&](const char* n) { return glGetUniformLocation(prog, n); };
    const double rad = (double)T.renderRadius() * (double)activeSizeExag();
    glUniform3f(U("uCentre"), (float)((ro.coordinates.x - gCamAnchor[0]) + cameraTranslate[0] + ro.localOffset.x),
                              (float)((ro.coordinates.y - gCamAnchor[1]) + cameraTranslate[1] + ro.localOffset.y),
                              (float)((ro.coordinates.z - gCamAnchor[2]) + cameraTranslate[2] + ro.localOffset.z));
    glUniform1f(U("uRad"), (float)rad);
    glUniform3f(U("uSite"), (float)im.site.x, (float)im.site.y, (float)im.site.z);
    glUniform1f(U("uAge"), (float)age);
    glUniform1f(U("uTForm"), (float)im.m.tForm);
    glUniform1f(U("uMu"), (float)(im.m.g / im.m.Rm));
    glUniform1f(U("uRadM"), (float)im.m.Rm);
    glUniform1f(U("uAtm"), T.atmosphereEnabled ? std::min(T.atmosphereHeight, 0.03f) : 0.0f);
    const vec3 alb = ro.hasMeanColor() ? ro.meanColor : T.data.color;
    glUniform3f(U("uAlbedo"), alb.x, alb.y, alb.z);
    const int nl = (int)std::min({ro.litPositions.size(), ro.litColors.size(), (size_t)8});
    glUniform1i(U("uLightCount"), nl);
    if (nl > 0) { glUniform3fv(U("uLightPositions"), nl, &ro.litPositions[0].x); glUniform3fv(U("uLightColors"), nl, &ro.litColors[0].x); }
    glBindVertexArray(im.vao);
    glDrawArrays(GL_POINTS, 0, (GLsizei)im.ej.size());
  }
  // The trails of what came through the air.
  for (Entry& e : gEntries) {
    if (e.target < 0 || e.target >= (int)objs.size() || e.pts.empty()) continue;
    PhysicsObject& T = objs[(size_t)e.target];
    const double age = (simClockYears - e.clock0) * kYrS;
    if (age < 0.0 || age > e.life) continue;
    if (!e.vbo) {
      glGenVertexArrays(1, &e.vao); glGenBuffers(1, &e.vbo);
      glBindVertexArray(e.vao);
      glBindBuffer(GL_ARRAY_BUFFER, e.vbo);
      glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(e.pts.size() * sizeof(TrailPt)), e.pts.data(), GL_STATIC_DRAW);
      for (int a = 0; a < 3; ++a) {
        glEnableVertexAttribArray((GLuint)a);
        glVertexAttribPointer((GLuint)a, 4, GL_FLOAT, GL_FALSE, sizeof(TrailPt), (const void*)(sizeof(float) * 4 * a));
      }
      glBindVertexArray(0);
    }
    const RenderedObject& ro = T.renderedObject;
    if (!setUp) {
      setUp = true;
      T.renderedObject.perspective((float)(zoom * M_PI / 180.0), fbHeight > 0 ? (float)fbWidth / (float)fbHeight : 1.0f,
                                   RenderedObject::sZNear, RenderedObject::sZFar, proj);
      glEnable(GL_PROGRAM_POINT_SIZE);
      glEnable(GL_BLEND);
      glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
      glDepthMask(GL_FALSE);
    }
    glUseProgram(trailProg);
    auto U = [&](const char* n) { return glGetUniformLocation(trailProg, n); };
    glUniformMatrix4fv(U("uProj"), 1, GL_FALSE, proj);
    glUniformMatrix3fv(U("uViewRot"), 1, GL_TRUE, camMatrix);
    double R[9]; EulerDegToMat3d(ro.rotationDeg, R);
    const float Rf[9]{(float)R[0], (float)R[1], (float)R[2], (float)R[3], (float)R[4], (float)R[5], (float)R[6], (float)R[7], (float)R[8]};
    glUniformMatrix3fv(U("uBodyRot"), 1, GL_TRUE, Rf);
    glUniform1f(U("uPxPerRad"), (float)((double)vp[3] / (2.0 * std::tan((double)zoom * M_PI / 360.0))));
    glUniform1f(U("uHotGain"), std::exp2(hotMatterStops));
    glUniform1f(U("uHotSqueeze"), 1.0f - hotMatterRange);
    const double rad = (double)T.renderRadius() * (double)activeSizeExag();
    glUniform3f(U("uCentre"), (float)((ro.coordinates.x - gCamAnchor[0]) + cameraTranslate[0] + ro.localOffset.x),
                              (float)((ro.coordinates.y - gCamAnchor[1]) + cameraTranslate[1] + ro.localOffset.y),
                              (float)((ro.coordinates.z - gCamAnchor[2]) + cameraTranslate[2] + ro.localOffset.z));
    glUniform1f(U("uRad"), (float)rad);
    glUniform1f(U("uRadM"), (float)e.Rm);
    glUniform1f(U("uAge"), (float)age);
    const int nl = (int)std::min({ro.litPositions.size(), ro.litColors.size(), (size_t)8});
    glUniform1i(U("uLightCount"), nl);
    if (nl > 0) { glUniform3fv(U("uLightPositions"), nl, &ro.litPositions[0].x); glUniform3fv(U("uLightColors"), nl, &ro.litColors[0].x); }
    glBindVertexArray(e.vao);
    glDrawArrays(GL_POINTS, 0, (GLsizei)e.pts.size());
  }
  if (setUp) {
    glBindVertexArray(0);
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
  }
}
