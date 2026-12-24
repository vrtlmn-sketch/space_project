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
constexpr int    kCurtX = 48, kCurtP = 256, kFrag = 4000;   // the curtain's grid (rings x azimuths); small fast pieces drawn as streaks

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

// The fireball of a blow in the air, rising into a mushroom, drawn as a
// ray-marched volume (fireballFrag.glsl) in the nebulae's reduced-size pass.
// Nuclear-test scaling, by energy left in the air: fireball 70 m x kt^0.4, cloud
// top 20 km x Mt^0.25 (1 Mt 20 km, 10 Mt 36, 50 Mt 53), rising for ~5 minutes.
// That holds only while the fireball is smaller than the air is deep: past
// about 100 Mt (a fireball a scale height across) it does not float up, it
// BLOWS OUT of the top of the air, and on a world without air there is nothing
// to float in at all. Then it is a plume: hot rock vapour expanding at
// kilometres a second, rising above the air and spreading over the planet as
// it thins, then falling back. Its optical depth goes with its mass over the
// area it covers, so it thins as it spreads.
struct Mush {
  bool on{false}, plume{false};
  dvec3 up{};                                   // ground zero, the body's own axes
  double h0{0}, H{0}, Rf{0}, Rc{0}, tRise{1}, tGlow{1}, stem{0}, life{0};   // metres, seconds
  double vp{0}, tTop{1}, kM{0}, Rm{1}, g{1}, T0{6000};   // plume: speed, time to its top, kappa x mass / pi (m^2)
  dvec3 down{};                                 // plume: downrange along the ground, the body's own axes
  double asym{0};                               // plume: cos^2 of the impact angle, 0 straight down
  float seed{0};
};

double scaleHeight(double g);
Mush makeMush(const dvec3& upBody, double E, double h0, double g, double Rm, float seed) {
  Mush M;
  const double Y = E / 4.184e15;                 // megatons
  if (!(Y > 1e-3)) return M;
  const double k = scaleHeight(g) / 7200.0;
  double H = std::min(20e3 * std::pow(Y, 0.25), 120e3) * k;
  M.Rc = std::min(0.9 * H * std::pow(Y, 0.1), 0.1 * Rm);
  M.Rf = std::min(70.0 * std::pow(1000.0 * Y, 0.4), 0.6 * M.Rc);
  H = std::max(H, h0 + 3.0 * M.Rf);
  M.Rc = std::max(M.Rc, 1.5 * M.Rf);
  M.on = true; M.up = upBody; M.h0 = std::max(h0, 0.0); M.H = H;
  M.tRise = std::clamp(300.0 * std::pow(Y, 0.1), 90.0, 1800.0);
  // Luminous for about ten times its second thermal pulse, 0.032 sqrt(kt) s (Glasstone and Dolan).
  M.tGlow = std::clamp(0.32 * std::sqrt(1000.0 * Y), 0.3, 300.0);
  M.stem = h0 <= 0.0 ? 1.0 : std::clamp(1.0 - h0 / (0.8 * H), 0.0, 1.0);
  M.life = 14.0 * M.tRise;
  M.seed = seed;
  return M;
}
// The plume of a blow too large for the air (or on an airless world). R0: the
// impactor's radius; mV: its mass; v: how fast it struck; tForm: the crater's
// opening time.
Mush makePlume(const dvec3& upBody, const dvec3& downBody, double sinT, double E, double R0, double mV, double v, double g, double Rm, double tForm, float seed) {
  Mush M;
  if (!(E / 4.184e15 > 1e-3)) return M;
  M.on = M.plume = true; M.up = upBody; M.seed = seed; M.Rm = Rm; M.g = g;
  // The vapour leaves in the first instant, before the shock has evened out,
  // and keeps the impactor's sideways motion (Pierazzo and Melosh 2000): at
  // 45 degrees it leans and runs long downrange, grazing it is a fan.
  M.down = downBody; M.asym = 1.0 - std::clamp(sinT, 0.0, 1.0) * std::clamp(sinT, 0.0, 1.0);
  M.vp = std::min(std::max(0.3 * v, 2000.0), 0.9 * std::sqrt(2.0 * g * Rm));
  M.tTop = M.vp / g;
  M.Rf = 2.0 * R0;
  M.tGlow = std::max(0.25 * tForm, 2.0);
  M.T0 = 300.0 + 5700.0 * std::clamp(v / 15e3, 0.5, 1.0);
  M.kM = 0.5 * 3.0 * mV / kPi;              // vapour and melt, a few times the impactor, as millimetre drops (0.5 m^2/kg)
  M.life = 2.2 * M.tTop;
  return M;
}
// Which of the two a blow of E joules makes in the air.
Mush makeVolume(const dvec3& upBody, const dvec3& downBody, double sinT, double E, double h0, double g, double Rm, float seed, bool air,
                double R0, double mV, double v, double tForm) {
  const double k = scaleHeight(g) / 7200.0;
  if (air && E / 4.184e15 < 100.0 * std::pow(k, 2.5)) return makeMush(upBody, E, h0, g, Rm, seed);
  return makePlume(upBody, downBody, sinT, E, R0, mV, v, g, Rm, tForm, seed);
}

// Its shape at t seconds (metres): a ball that rises, flattens into a cap
// rolling as a ring, on a stem of the ground's dust with a skirt at its foot.
struct MushNow { bool on{false}, plume{false}; dvec3 up{}, down{}; double hc, Rh, Rv, Rr, Rs, skirtR, skirtH, Tc, fade, grey, evo, K{18}, surf{0};
                 double asym{0}, shear{0}, jet{0}, fall{0}, airTop{0}, hB{0}, coneS{0}, coneC{1}; };
MushNow mushNow(const Mush& M, double t, const double R[9]) {
  MushNow n;
  if (!M.on || t < 0.0 || t > M.life) return n;
  const dvec3 b = M.up;
  n.up = normalize(dvec3{R[0]*b.x + R[1]*b.y + R[2]*b.z, R[3]*b.x + R[4]*b.y + R[5]*b.z, R[6]*b.x + R[7]*b.y + R[8]*b.z});
  auto ss0 = [](double x) { x = std::clamp(x, 0.0, 1.0); return x * x * (3.0 - 2.0 * x); };
  if (M.plume) {
    // Blown out: the air stops what goes sideways, so the vapour leaves up the
    // hole the impactor bored, a column through the air, and fans out above
    // it. Each bit flies on its own: at t they are in a ball of radius vp t
    // round a centre that has fallen 1/2 g t^2 below the top of the column,
    // cut to the cone they left in (38 degrees round the axis, as
    // Shoemaker-Levy 9's plumes on Jupiter). The
    // axis leans downrange by the impact angle. The rim comes down into the
    // upper air far out, and glows there.
    n.plume = true;
    const double H = scaleHeight(M.g);
    n.hB = 5.0 * H;                                         // where the column opens out
    n.Rh = std::min(M.Rf + M.vp * t, 0.8 * M.Rm);
    n.hc = n.hB - 0.5 * M.g * t * t;
    n.Rv = n.hB; n.Rr = 0.0;
    n.Rs = M.Rf;                                            // the column, as wide as the fireball
    n.coneS = std::sin(38.0 * kPi / 180.0); n.coneC = std::cos(38.0 * kPi / 180.0);
    const dvec3 d = M.down;
    n.down = normalize(dvec3{R[0]*d.x + R[1]*d.y + R[2]*d.z, R[3]*d.x + R[4]*d.y + R[5]*d.z, R[6]*d.x + R[7]*d.y + R[8]*d.z});
    n.asym = M.asym; n.shear = 0.8 * M.asym;
    n.jet = 1.0 - ss0((t - 0.3 * M.tTop) / (0.9 * M.tTop));
    n.fall = ss0((t - 0.3 * M.tTop) / (0.4 * M.tTop));
    n.airTop = 120e3 * H / 7200.0;
    n.skirtR = 0.0; n.skirtH = 0.0;
    n.Tc = 300.0 + (M.T0 - 300.0) / (1.0 + std::pow(t / M.tGlow, 1.3));
    n.surf = 1.0 / (1.0 + std::pow(t / (1.5 * M.tGlow), 2.0));
    // gone once the whole ball has fallen back under the top of the column (2 tTop)
    n.fade = ss0(t / std::max(0.05 * M.tGlow, 0.05)) * (1.0 - ss0((t - 1.6 * M.tTop) / (0.5 * M.tTop)));
    n.grey = 0.45;
    n.evo = 0.04 * t / M.tGlow;
    const double fan = n.Rh * n.coneS;
    n.K = std::clamp(M.kM / (fan * fan), 0.6, 26.0);       // optical depth a ball radius: its mass over the fan's area
    n.on = n.fade > 1e-3;
    return n;
  }
  const double tau = t / M.tRise, tf = std::max(0.02 * M.tRise, 0.3);
  const double Rb = M.Rf * std::min(std::pow(t / tf + 0.02, 0.4), 1.0);
  const double s1 = 1.0 - std::exp(-2.2 * tau), sm = s1 * s1 * (3.0 - 2.0 * s1);
  const double fl = std::clamp((s1 - 0.1) / 0.7, 0.0, 1.0), flat = fl * fl * (3.0 - 2.0 * fl);
  auto ss = [](double x) { x = std::clamp(x, 0.0, 1.0); return x * x * (3.0 - 2.0 * x); };
  n.hc = M.h0 + (M.H - M.h0) * s1;
  n.Rh = Rb + (M.Rc - Rb) * sm;
  n.Rv = n.Rh * (1.0 - 0.58 * flat);
  n.Rr = 0.55 * n.Rh * flat;
  const double grow = ss((tau - 0.03) / 0.22);
  n.Rs = M.stem > 0.0 && n.hc - n.Rv > 0.0 ? 0.2 * n.Rh * M.stem * grow : 0.0;
  // The base surge: dust thrown out low rolls over the ground, fast at first, slowing.
  n.skirtR = n.Rs > 0.0 ? n.Rh * (0.5 + 1.7 * (1.0 - std::exp(-tau / 0.3))) : 0.0;
  n.skirtH = 0.12 * n.Rh * (1.0 + 0.6 * ss(tau / 0.5));
  n.Tc = 300.0 + 5700.0 / (1.0 + std::pow(t / M.tGlow, 1.3));
  n.surf = 1.0 / (1.0 + std::pow(t / M.tGlow, 2.0));      // the young fireball glows all over; smoke comes as it cools
  n.fade = ss(t / (0.5 * tf)) * (1.0 - ss((tau - 5.0) / 9.0));
  n.grey = 0.22 + 0.25 * s1;                                       // soot first, then lighter dust and condensed water
  n.evo = 0.15 * tau + 0.02 * t / tf;
  n.on = n.fade > 1e-3;
  return n;
}

struct Impact {
  int target{-1}, impactor{-1};
  double clock0{0};                 // the simulation clock at contact, years
  Model m;
  dvec3 dirBody{};                  // the crater's middle in the target's own axes
  dvec3 downBody{};                 // downrange there, the same axes
  double R0[9]{1,0,0, 0,1,0, 0,0,1};    // the target's turn at contact: world = R0 body
  dvec3 site{};                     // and in world axes at contact (the frame the thrown-out orbits are in)
  float seed{0};
  double tEnd{0};                   // seconds after contact when the last piece is down
  std::vector<Ej> ej;
  GLuint vbo{0}, vao{0};
  std::vector<Ej> sp;               // fragments and sparks, drawn as streaks along their paths
  GLuint spVbo{0}, spVao{0};
  Mush mush;
};
std::vector<Impact> gImpacts;

dvec3 cross3(const dvec3& a, const dvec3& b) { return dvec3{a.y*b.z - a.z*b.y, a.z*b.x - a.x*b.z, a.x*b.y - a.y*b.x}; }
double dot3(const dvec3& a, const dvec3& b) { return a.x*b.x + a.y*b.y + a.z*b.z; }

// c: the crater's middle (unit, world axes); down: along the ground the way the impactor was going.
// What is thrown out is a CURTAIN: a sheet of rock leaving the crater, ring by
// ring from the middle out, as an inverted cone that runs out over the ground.
// It is sampled on a grid (kCurtX rings by where in the crater they leave from,
// log-spaced so the fast inner part that flies far has its share; kCurtP
// azimuths), each point on its own orbit, and drawn as ONE sheet between them
// (impactCurtainVert): thousands of separate puffs stood for a continuous
// sheet as dots, and piled on each other they cost tens of millions of pixels.
// The small pieces that fly out of it are streaks.
Ej orbitFrom(const dvec3& r0, const dvec3& v0, double mu, double tL) {
  Ej p{};
  const dvec3 hv = cross3(r0, v0);
  const double vv = dot3(v0, v0), a = -mu / (2.0 * (0.5 * vv - mu));
  const dvec3 ev = cross3(v0, hv) * (1.0 / mu) - r0;
  const double e = std::sqrt(dot3(ev, ev));
  p.tL = (float)tL;
  if (!(e > 1e-9) || !(a > 0.0) || !(e < 1.0)) {          // stays where it is
    p.P[0] = (float)r0.x; p.P[1] = (float)r0.y; p.P[2] = (float)r0.z; p.a = 1.0f; p.b = 1.0f; p.tLand = (float)tL;
    return p;
  }
  const dvec3 P = ev * (1.0 / e), Q = normalize(cross3(normalize(hv), P));
  const double n = std::sqrt(mu / (a * a * a));
  const double E0 = std::atan2(dot3(r0, v0) / (e * std::sqrt(mu * a)), (1.0 - 1.0 / a) / e);
  const double M0 = E0 - e * std::sin(E0), E1 = 2.0 * kPi - E0, M1 = E1 - e * std::sin(E1);
  const double flight = std::min((M1 - M0) / n, 4.0 * 3600.0);   // what flies on for longer fades out by then
  p.P[0] = (float)P.x; p.P[1] = (float)P.y; p.P[2] = (float)P.z; p.a = (float)a;
  p.Q[0] = (float)Q.x; p.Q[1] = (float)Q.y; p.Q[2] = (float)Q.z; p.b = (float)(a * std::sqrt(std::max(1.0 - e * e, 0.0)));
  p.e = (float)e; p.n = (float)n; p.M0 = (float)M0; p.tLand = (float)(tL + flight);
  return p;
}

void throwOut(Impact& im, const dvec3& c, const dvec3& down) {
  const Model& m = im.m;
  const dvec3 side = cross3(c, down);
  const double mu = m.g / m.Rm;                                   // GM / R^3, per s^2
  const double vEsc = std::sqrt(2.0 * m.g * m.Rm), Xr = 0.5 * m.Dtc, x0 = std::min(m.Ri, 0.5 * Xr);
  unsigned rng = 2166136261u ^ (unsigned)(im.seed * 1000.0f);
  auto uni = [&]{ rng = rng * 1664525u + 1013904223u; return (double)(rng >> 8) / 16777216.0; };
  const double fast = std::clamp(m.v / 12e3, 0.45, 1.0);
  // Speed out of the crater by where it left (Housen and Holsapple), faster on
  // the way the impactor was going.
  auto speed = [&](double x, double phi) {
    double v = std::min(0.55 * std::sqrt(m.g * Xr) * std::pow(x / Xr, -1.0 / 0.55) * std::sqrt(std::max(1.0 - x / (1.2 * Xr), 0.03)), 0.5 * m.v);
    return v * (1.0 + 0.5 * (1.0 - m.sinT) * std::cos(phi));
  };
  auto launch = [&](double x, double phi, double v, double beta, double tL) {
    const double psi = x / m.Rm;
    const dvec3 ut = down * std::cos(phi) + side * std::sin(phi);
    const dvec3 r0 = c * std::cos(psi) + ut * std::sin(psi);
    const dvec3 h  = ut * std::cos(psi) - c * std::sin(psi);
    return orbitFrom(r0, (h * std::cos(beta) + r0 * std::sin(beta)) * (std::min(v, 0.985 * vEsc) / m.Rm), mu, tL);
  };
  im.ej.clear(); im.ej.reserve((size_t)(kCurtX * kCurtP));
  im.sp.clear(); im.sp.reserve(kFrag);
  im.tEnd = 0.0;
  // A ragged curtain: speed and angle vary smoothly round it and across it.
  double ph[6]; for (double& q : ph) q = uni() * 2.0 * kPi;
  for (int i = 0; i < kCurtX; ++i) {
    const double s = (double)i / (kCurtX - 1);
    const double x = x0 * std::pow(Xr / x0, s);
    const double tL = m.tForm * std::pow(x / Xr, 2.8);
    for (int j = 0; j < kCurtP; ++j) {
      const double phi = 2.0 * kPi * j / kCurtP;
      const double w = std::sin(3.0 * phi + ph[0] + 4.0 * s) * 0.5 + std::sin(7.0 * phi + ph[1] - 6.0 * s) * 0.3 + std::sin(13.0 * phi + ph[2]) * 0.2;
      const double v = speed(x, phi) * (1.0 + 0.12 * w);
      const double beta = (45.0 + 6.0 * std::sin(5.0 * phi + ph[3] + 3.0 * s)) * kPi / 180.0;
      Ej p = launch(x, phi, v, beta, tL);
      p.T0 = (float)(300.0 + 2400.0 * std::pow(x0 / x, 1.5) * fast * fast);
      im.ej.push_back(p);
      im.tEnd = std::max(im.tEnd, (double)p.tLand);
    }
  }
  // Sparks of melt and clods of rock: from the inner part, faster and lower.
  for (int k = 0; k < kFrag; ++k) {
    const double u = uni();
    const double x = x0 + (0.6 * Xr - x0) * u * u, phi = uni() * 2.0 * kPi;
    const double v = speed(x, phi) * (1.1 + 0.9 * uni()) * (0.85 + 0.3 * uni());
    const double beta = (20.0 + 55.0 * uni()) * kPi / 180.0;
    Ej p = launch(x, phi, v, beta, m.tForm * std::pow(x / Xr, 2.8));
    p.T0 = uni() < 0.45 ? (float)(1500.0 + 1600.0 * uni() * fast) : 300.0f;
    p.kind = 2.0f;
    im.sp.push_back(p);
    im.tEnd = std::max(im.tEnd, (double)p.tLand);
  }
}

// The heat of the melt on the crater's floor and of the rock thrown round it.
// A thicker sheet cools slower: the time goes with the crater's size past 5 km.
double meltHeat(double age, const Model& m) { return 2100.0 * std::pow(1.0 + age / (600.0 * std::max(1.0, m.Dtc / 5000.0)), -0.25) + 3000.0 * std::exp(-age / (0.5 * m.tForm)); }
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
  Mush mush;                        // a burst's fireball, its clock from the burst (f.tPeak)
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
    // A wake wider than the air is deep blows out upward (that is the plume),
    // it does not spread the dust sideways. The dust is the wake's core.
    q.w0 = (float)std::max({at(f.r, tm), std::min(0.5 * wake(tm), 2.0 * H), 0.6 * dS, 1.0});
    q.pad0 = (float)(at(cumS, tm) - s0);                // metres along the way (trailVert: twist and clumps)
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
            const dvec3& dirBody, const dvec3& downBody, double clock0) {
  Impact im;
  im.target = i; im.impactor = j; im.m = m;
  im.clock0 = clock0;
  im.seed = (float)std::fmod(std::abs(c.x * 913.7 + c.y * 271.3 + c.z * 577.1), 97.0);
  im.dirBody = dirBody;
  im.site = c;
  throwOut(im, c, down);
  im.downBody = downBody;
  {
    const dvec3 sw = cross3(c, down), sb = cross3(dirBody, downBody);
    const dvec3 W[3] = {c, down, sw}, B[3] = {dirBody, downBody, sb};
    for (int r = 0; r < 3; ++r)
      for (int q = 0; q < 3; ++q) {
        auto comp = [](const dvec3& v, int i) { return i == 0 ? v.x : i == 1 ? v.y : v.z; };
        im.R0[r * 3 + q] = comp(W[0], r) * comp(B[0], q) + comp(W[1], r) * comp(B[1], q) + comp(W[2], r) * comp(B[2], q);
      }
  }
  im.mush = makeVolume(dirBody, downBody, m.sinT, 0.25 * m.E, 0.0, m.g, m.Rm, im.seed, airRho0(objs[(size_t)i]) > 0.0, m.Ri, m.mI, m.v, m.tForm);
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
struct Front { double R, p, Rhot; };
double overpressure(double Z) { Z = std::max(Z, 1.0); return 0.07 * std::pow(1100.0 / Z, 1.3) + 3.0 * std::pow(150.0 / Z, 3.0); }   // / ambient, Z in m / kt^(1/3)
Front blastFront(double Eair, double age, double rho0) {
  const double Y = Eair / 4.184e12, cY = std::cbrt(Y), rho = std::max(rho0, 1e-3), cs = 340.0;
  const double k = 1.03 * std::pow(2.0 * Eair / rho, 0.2);
  const double tS = std::pow(0.4 * k / cs, 1.0 / 0.6), RS = k * std::pow(tS, 0.4);
  Front f;
  f.R = age < tS ? k * std::pow(std::max(age, 1e-6), 0.4) : RS + cs * (age - tS);
  f.p = overpressure(f.R / cY);
  double lo = 1.0, hi = 1e7;                          // where it is half an atmosphere: the air there was set glowing
  for (int i = 0; i < 40; ++i) { const double m = std::sqrt(lo * hi); (overpressure(m) > 0.5 ? lo : hi) = m; }
  f.Rhot = lo * cY;
  return f;
}

void addBlast(RenderedObject& ro, const dvec3& gz, double Eair, double age, double Rm, double rho0, double holeMin) {
  if (ro.blastN >= 4 || Eair <= 0.0 || age < 0.0) return;
  const double Y = Eair / 4.184e12;
  const Front fr = blastFront(Eair, age, rho0);
  const double R = fr.R, p = fr.p;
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

// What the fireball's light burns (impact_crater.glsl): out to where its heat
// is 0.42 MJ/m^2 (10 cal/cm^2, what sets wood alight), no further than the
// fireball can see over the horizon from the top it rises to, and only on a
// world with air to burn in. Eth: J of light; hB: how high it went off (m).
// It burns as the light comes (over the fireball's glow), and the fires go on
// for hours. D: radius (rad), heat of the fires (K), how charred (0..1).
void scorch(float* D, bool air, double Eth, double hB, double top, double tGlow, double age, double Rm) {
  D[0] = D[1] = D[2] = D[3] = 0.0f;
  if (!air || Eth <= 0.0 || age < 0.0) return;
  const double rT = std::sqrt(Eth / (2.0 * kPi * 4.2e5));
  if (rT <= hB) return;
  const double horizon = std::sqrt(2.0 * Rm * std::max(top, 1000.0));
  const double r = std::min({std::sqrt(rT * rT - hB * hB), horizon, 0.5 * kPi * Rm});
  if (r < 200.0) return;
  D[0] = (float)(r / Rm * (1.0 - std::exp(-age / std::max(1.5 * tGlow, 0.5))));
  D[1] = (float)(1150.0 * std::exp(-age / 10800.0) * std::min(age / 60.0, 1.0));
  D[2] = (float)std::min(age / std::max(3.0 * tGlow, 1.0), 1.0);
}

// The blast in the air seen from outside (atmosphereFrag, airShock): its front
// at the radius blastFront gives, a band of squeezed air there while it is
// still over 0.3% of an atmosphere, hot air behind it out to half an
// atmosphere. The shader takes a constant speed, so it is given the mean speed
// that puts the front where it is now. c: world axes.
void airFront(PhysicsObject& T, const dvec3& c, double Eair, double age, double Rm, double g, double rho0, double hotMin) {
  if (Eair <= 0.0 || age <= 0.0) return;
  const Front fr = blastFront(Eair, age, rho0);
  const double ang = fr.R / Rm, hot = std::max(fr.Rhot / Rm, hotMin);
  const bool front = ang < kPi && fr.p > 0.003;
  const double Ts = std::sqrt(Rm / g);
  if (!front && age > 40.0 * Ts) return;
  auto& a = T.impactAir;
  a.on = true; a.other = vec3(c * (20.0 * T.visualRadius)); a.otherR = 0.0f; a.hit = vec3(c);
  a.since = (float)(age / Ts); a.rate = (float)(std::min(ang, kPi) / (age / Ts)); a.hard = 0.6f;
  a.band = 0.0f; a.plasma = 0.0f; a.scale = (float)std::clamp(hot, 0.002, 1.0);
  a.front = front ? (float)(fr.p / (fr.p + 0.3)) : 0.0f;
}

// What a large impact does to the whole planet (impact_global.glsl), from its
// size alone, so it grows smoothly into what a planet collision draws:
// - the shock through the planet, by the collision's own rule (how hard x the
//   impactor's radius over the planet's), at the collision's speed;
// - a wave over the sea at the speed of deep water (4 km), as high as a tenth
//   of the crater's depth at its rim, falling off with distance;
// - the sea boiled off: a third of the blow into 4 km of water;
// - a melt sheet: 0.3 of the blow melts rock (5.6 MJ/kg), a tenth of the
//   crater deep, larger than the crater only for the largest;
// - the fast part of what is thrown out (5% of the blow) comes back in all
//   over the planet as meteors (Chicxulub: about 10 kW/m^2 for an hour);
// - rock vapour and dust round the whole planet: the impactor's mass and as
//   much of the target again by speed, 0.3 m^2/kg; it holds at 2300 K while it
//   radiates the heat of condensing, then cools, and settles in two months;
// - the air above the site's horizon is thrown off when there is more vapour
//   than air over it (Vickery and Melosh).
struct Global { float E[4]{}, F[4]{}, G[4]{}, H[4]{}, airG[4]{}, airH[4]{}, airK[4]{}; bool air{false}; };
Global globalOf(const Model& m, const dvec3& dirBody, double age, double rho0) {
  Global o;
  if (m.E <= 0.0 || age <= 0.0) return o;
  const double Ts = std::sqrt(m.Rm / m.g), s = age / Ts, vc = std::sqrt(m.g * m.Rm);
  const double hard = std::clamp(m.v / (1.2 * vc), 0.15, 1.0), blow = hard * m.Ri / m.Rm;
  o.E[0] = (float)s; o.E[1] = (float)blow; o.E[2] = (float)(2.1 * (0.5 + 0.5 * std::sqrt(std::min(1.0, blow))));
  o.E[3] = (float)(std::sqrt(m.g * 4000.0) * Ts / m.Rm);
  double u = std::atan2(dirBody.z, dirBody.x) / (2.0 * kPi); if (u < 0.0) u += 1.0;
  o.F[0] = (float)u; o.F[1] = (float)(std::acos(std::clamp(dirBody.y, -1.0, 1.0)) / kPi);
  const bool air = rho0 > 0.0;
  if (air) {
    const double rs = std::sqrt(0.3 * m.E / 2.6e6 / (1000.0 * 4000.0) / kPi);
    if (rs > 0.5 * m.Df) {
      o.F[2] = (float)(rs / m.Rm * std::min(1.0, age / (rs / 1000.0)));
      o.F[3] = (float)(std::min(1.0, age / 120.0) * std::exp(-age / 2.6e5));
    }
    o.H[0] = (float)(std::min(0.1 * m.Dtc, 2000.0) * m.alpha);
    o.H[1] = (float)(10800.0 / Ts);
  }
  const double melt = std::sqrt(0.3 * m.E / 5.6e6 / (2700.0 * 0.1 * m.Dtc) / kPi) / m.Rm;
  o.G[0] = (float)(0.05 * m.E / (m.Rm * m.Rm));
  o.G[1] = (float)m.alpha;
  o.G[2] = (float)std::min(melt * std::min(1.0, std::sqrt(age / m.tForm)), 1.2);
  o.G[3] = (float)vc;
  if (!air || m.E < 1e21) return o;
  o.air = true;
  const double Mv = m.mI * std::clamp(std::pow(m.v / 12e3, 2.0), 0.3, 4.0), sig = Mv / (4.0 * kPi * m.Rm * m.Rm), tau = 0.3 * sig;
  const double H = scaleHeight(m.g), mTan = 2.0 * kPi * m.Rm * H * H * rho0;
  o.airG[0] = (float)s; o.airG[1] = (float)m.alpha; o.airG[2] = (float)(0.05 * m.E / (2.0 * 1361.0 * m.Rm * m.Rm * Ts));
  o.airG[3] = (float)std::min(std::sqrt(2.0 * H / m.Rm) * std::pow(Mv / mTan, 0.25), 1.0);
  o.airH[0] = (float)std::min(tau, 2.5);        // past that it only hides the burning ground under it
  o.airH[1] = (float)(sig * 1.7e7 / (5.67e-8 * std::pow(2300.0, 4.0) * std::max(1.0 - std::exp(-tau), 1e-3)) / Ts);
  o.airH[2] = (float)(10.0 * H / m.Rm); o.airH[3] = (float)(H / m.Rm);
  o.airK[0] = (float)vc; o.airK[1] = (float)(5.2e6 / Ts); o.airK[2] = (float)m.E;
  return o;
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
        strike(objs, i, j, m, toWorld(R, b), toWorld(R, down), b, down, e.clock0 + f.t.back() / kYrS);
      }
      e.burst = !f.ground && f.E > 4e13;
      if (e.burst)
        e.mush = makeMush(normalize(entryPlace(e, sampleAt(f.t, f.phi, f.tPeak), 0.0)), f.E, sampleAt(f.t, f.h, f.tPeak), g, e.Rm,
                          (float)std::fmod(std::abs(e.e0.x * 913.7 + e.e0.y * 271.3), 97.0));
    }
    gEntries.push_back(std::move(e));
    // Hardly touched, it reaches the ground a few seconds later: test for that
    // now, or a whole frame's steps carry it through the planet.
    if (!whole) return wanted;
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
  strike(objs, i, j, m, c, normalize(down), toBody(R, c), toBody(R, normalize(down)), r.simClockYears + tau);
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
    deleteGl(im.spVbo, im.spVao);
    gImpacts.erase(gImpacts.begin() + (long)k);
  }
}

void ForgetImpacts(std::vector<PhysicsObject>& objs) {
  for (Impact& im : gImpacts) {
    if (im.vbo) glDeleteBuffers(1, &im.vbo);
    if (im.vao) glDeleteVertexArrays(1, &im.vao);
    deleteGl(im.spVbo, im.spVao);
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
      // The fireball's heat burns what it can see (Collins et al.: 0.3% of the
      // blow goes out as light from an impact).
      const double top = im.mush.on ? im.mush.H : m.Dtc;
      scorch(&ro.craterD[n * 4], T.atmosphereEnabled, 3e-3 * m.E, 0.0, top, im.mush.on ? im.mush.tGlow : 1.0, age, m.Rm);
      const Global gl = globalOf(m, im.dirBody, age, T.atmosphereEnabled ? airRho0(T) : 0.0);
      for (int k = 0; k < 4; ++k) {
        ro.craterE[n * 4 + k] = gl.E[k]; ro.craterF[n * 4 + k] = gl.F[k];
        ro.craterG[n * 4 + k] = gl.G[k]; ro.craterH[n * 4 + k] = gl.H[k];
      }
    }
    double R[9]; EulerDegToMat3d(ro.rotationDeg, R);
    const dvec3 c{R[0]*im.dirBody.x + R[1]*im.dirBody.y + R[2]*im.dirBody.z,
                  R[3]*im.dirBody.x + R[4]*im.dirBody.y + R[5]*im.dirBody.z,
                  R[6]*im.dirBody.x + R[7]*im.dirBody.y + R[8]*im.dirBody.z};
    // The blast moves the clouds: a tenth of the blow goes into the air.
    if (T.atmosphereEnabled) addBlast(ro, im.dirBody, 0.1 * m.E, age, m.Rm, airRho0(T), 1.0 * m.Dtc);
    // The blast in the air, hot near the crater only; the air over it thrown off.
    // It runs on the same front as the push on the clouds, as far as the
    // energy carries it; hot out to where it was half an atmosphere.
    if (T.atmosphereEnabled) {
      const Global gl = globalOf(m, im.dirBody, age, airRho0(T));
      auto& a = T.impactAir;
      airFront(T, c, 0.1 * m.E, age, m.Rm, m.g, airRho0(T), std::max(3.0 * m.alpha, 0.0));
      // The strongest impact's whole-planet terms, with their own site and
      // clock: the blast fields above are whichever blast came last.
      if (gl.air && (double)a.impK[2] < m.E) {
        for (int k = 0; k < 4; ++k) { a.impG[k] = gl.airG[k]; a.impH[k] = gl.airH[k]; a.impK[k] = gl.airK[k]; }
        a.impS[0] = (float)c.x; a.impS[1] = (float)c.y; a.impS[2] = (float)c.z;
        if (!a.on) { a.on = true; a.since = -1.0f; a.plasma = 0.0f; a.band = 0.0f; }   // no blast of its own drawn: nothing but these
      }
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
    // A burst low enough burns the ground under it (a tenth of its energy is light).
    if (e.burst && T.atmosphereEnabled && since >= 0.0 && T.renderedObject.craterN < 4) {
      RenderedObject& ro = T.renderedObject;
      const double hB = sampleAt(f.t, f.h, f.tPeak);
      float D[4]{};
      scorch(D, true, kLumShare * f.E, hB, e.mush.on ? e.mush.H : hB, e.mush.on ? e.mush.tGlow : 1.0, since, e.Rm);
      if (D[0] > 0.0f) {
        const int n = ro.craterN++;
        const dvec3 b = normalize(entryPlace(e, sampleAt(f.t, f.phi, f.tPeak), 0.0));
        float* A = &ro.craterA[n * 4]; float* B = &ro.craterB[n * 4]; float* C = &ro.craterC[n * 4];
        A[0] = (float)b.x; A[1] = (float)b.y; A[2] = (float)b.z; A[3] = 0.0f;     // no bowl
        B[0] = B[1] = B[2] = B[3] = 0.0f;
        C[0] = 0.0f; C[1] = (float)std::fmod(std::abs(e.e0.x * 913.7 + e.e0.y * 271.3), 97.0); C[2] = hotGain; C[3] = gHotSqueeze;
        for (int k = 0; k < 4; ++k) {
          ro.craterD[n * 4 + k] = D[k];
          ro.craterE[n * 4 + k] = ro.craterF[n * 4 + k] = ro.craterG[n * 4 + k] = ro.craterH[n * 4 + k] = 0.0f;
        }
      }
    }
    // A burst moves the clouds under it with what it left in the air, half of
    // which went out as light.
    if (e.burst && T.atmosphereEnabled && since >= 0.0)
      addBlast(T.renderedObject, normalize(entryPlace(e, sampleAt(f.t, f.phi, f.tPeak), 0.0)), 0.5 * f.E, since, e.Rm, e.rho0, 0.0);
    if (e.burst && T.atmosphereEnabled && since >= 0.0)
      airFront(T, normalize(toWorld(R, entryPlace(e, sampleAt(f.t, f.phi, f.tPeak), 0.0))), 0.5 * f.E, since, e.Rm, e.g, e.rho0, 0.0);
  }
}

}  // namespace collision

namespace {
// Billows for the puffs: tileable cellular noise (one minus the distance to the
// nearest of a scatter of points, three sizes), so a puff reads as rounded heads
// with creases between, as rising hot air does. 64^3, made once.
GLuint billowTexture() {
  static GLuint tex = 0;
  if (tex) return tex;
  constexpr int N = 64;
  std::vector<float> v((size_t)N * N * N, 0.0f);
  const int cellsOf[3] = {4, 8, 16};
  const float wOf[3] = {0.5f, 0.3f, 0.2f};
  auto h = [](int x, int y, int z, int k) { unsigned u = (unsigned)(x * 73856093) ^ (unsigned)(y * 19349663) ^ (unsigned)(z * 83492791) ^ ((unsigned)k * 2654435761u);
                                           u ^= u >> 13; u *= 0x5bd1e995u; u ^= u >> 15; return (float)(u & 0xffffff) / 16777216.0f; };
  for (int o = 0; o < 3; ++o) {
    const int C = cellsOf[o]; const float cs = (float)N / (float)C;
    for (int z = 0; z < N; ++z) for (int y = 0; y < N; ++y) for (int x = 0; x < N; ++x) {
      const float px = ((float)x + 0.5f) / cs, py = ((float)y + 0.5f) / cs, pz = ((float)z + 0.5f) / cs;
      const int cx = (int)px, cy = (int)py, cz = (int)pz;
      float best = 9.0f;
      for (int dz = -1; dz <= 1; ++dz) for (int dy = -1; dy <= 1; ++dy) for (int dx = -1; dx <= 1; ++dx) {
        const int gx = cx + dx, gy = cy + dy, gz = cz + dz;
        const int wx = (gx % C + C) % C, wy = (gy % C + C) % C, wz = (gz % C + C) % C;
        const float fx = (float)gx + h(wx, wy, wz, 3 * o) - px, fy = (float)gy + h(wx, wy, wz, 3 * o + 1) - py, fz = (float)gz + h(wx, wy, wz, 3 * o + 2) - pz;
        best = std::min(best, fx * fx + fy * fy + fz * fz);
      }
      v[((size_t)z * N + y) * N + x] += wOf[o] * (1.0f - std::min(std::sqrt(best), 1.0f));
    }
  }
  float lo = 1e9f, hi = -1e9f;
  for (float f : v) { lo = std::min(lo, f); hi = std::max(hi, f); }
  std::vector<unsigned char> b(v.size());
  for (size_t i = 0; i < v.size(); ++i) b[i] = (unsigned char)std::lround(255.0f * (v[i] - lo) / std::max(hi - lo, 1e-6f));
  glGenTextures(1, &tex);
  glBindTexture(GL_TEXTURE_3D, tex);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  glTexImage3D(GL_TEXTURE_3D, 0, GL_R8, N, N, N, 0, GL_RED, GL_UNSIGNED_BYTE, b.data());
  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
  glGenerateMipmap(GL_TEXTURE_3D);
  glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
  glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  for (GLenum w : {GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T, GL_TEXTURE_WRAP_R}) glTexParameteri(GL_TEXTURE_3D, w, GL_REPEAT);
  glBindTexture(GL_TEXTURE_3D, 0);
  return tex;
}
}  // namespace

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
  static GLuint prog = 0, trailProg = 0, streakProg = 0; static bool failed = false;
  if (failed) return;
  if (!prog) {
    prog = build("src/shaders/impactCurtainVert.glsl", "src/shaders/impactCurtainFrag.glsl");
    streakProg = build("src/shaders/impactStreakVert.glsl", "src/shaders/impactStreakFrag.glsl");
    trailProg = build("src/shaders/trailVert.glsl", "src/shaders/impactFrag.glsl");
    if (!prog || !trailProg || !streakProg) { failed = true; return; }
  }
  // Everything here goes into the nebulae's reduced-size pass: the fireballs
  // first, then what is drawn round them, depth-tested against them, so dust in
  // front of a fireball covers it (the pass is laid over the scene in one step).
  // Cheaper too: the curtain and trails are soft and need no more pixels.
  bool inNeb = false;
  GLint vp[4]{};
  float proj[16];
  bool setUp = false;
  auto begin = [&](PhysicsObject& T) {
    if (setUp) return;
    setUp = true;
    T.renderedObject.perspective((float)(zoom * M_PI / 180.0), fbHeight > 0 ? (float)fbWidth / (float)fbHeight : 1.0f,
                                 RenderedObject::sZNear, RenderedObject::sZFar, proj);
    glEnable(GL_PROGRAM_POINT_SIZE);
    glEnable(GL_BLEND);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_GREATER);
    // premultiplied over; in the pass its alpha is transmittance, which multiplies
    if (inNeb) glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE_MINUS_SRC_ALPHA);
    else glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glDepthMask(GL_FALSE);
  };
  auto centreOf = [&](const RenderedObject& ro) {
    return dvec3{(ro.coordinates.x - gCamAnchor[0]) + cameraTranslate[0] + ro.localOffset.x,
                 (ro.coordinates.y - gCamAnchor[1]) + cameraTranslate[1] + ro.localOffset.y,
                 (ro.coordinates.z - gCamAnchor[2]) + cameraTranslate[2] + ro.localOffset.z};
  };
  struct Vol { MushNow n; PhysicsObject* T; double Rm; float seed; double dist; double t; };
  std::vector<Vol> vols;
  auto drawMush = [&](Mush& M, PhysicsObject& T, double t, double Rm) {
    double R[9]; EulerDegToMat3d(T.renderedObject.rotationDeg, R);
    const MushNow n = mushNow(M, t, R);
    if (!n.on) return;
    const double rad = (double)T.renderRadius() * (double)activeSizeExag();
    const dvec3 g = centreOf(T.renderedObject) + n.up * rad;
    vols.push_back({n, &T, Rm, M.seed, std::sqrt(dot3(g, g)) * Rm / rad, t});
  };
  for (Impact& im : gImpacts) {
    if (im.target < 0 || im.target >= (int)objs.size()) continue;
    const double age = (simClockYears - im.clock0) * kYrS;
    if (age >= 0.0) drawMush(im.mush, objs[(size_t)im.target], age, im.m.Rm);
  }
  for (Entry& e : gEntries) {                       // a burst's fireball
    if (!e.mush.on || e.target < 0 || e.target >= (int)objs.size()) continue;
    drawMush(e.mush, objs[(size_t)e.target], (simClockYears - e.clock0) * kYrS - e.f.tPeak, e.Rm);
  }
  // Craters stay in the list for good: open the pass only while something flies.
  bool busy = !vols.empty();
  for (const Impact& im : gImpacts) {
    const double age = (simClockYears - im.clock0) * kYrS;
    busy = busy || (age >= 0.0 && age <= im.tEnd);
  }
  for (const Entry& e : gEntries) {
    const double age = (simClockYears - e.clock0) * kYrS;
    busy = busy || (age >= 0.0 && age <= e.life && !e.pts.empty());
  }
  if (!busy) return;
  BeginNebulaPass();
  inNeb = nebPassActive;
  glGetIntegerv(GL_VIEWPORT, vp);
  // Fireballs and mushrooms: marched as volumes in the nebulae's reduced-size
  // pass (its target, its depth, its composite), far ones first.
  static GLuint volProg = 0; static bool volFailed = false;
  if (!volFailed && !volProg && !(volProg = build("src/shaders/fireballVert.glsl", "src/shaders/fireballFrag.glsl"))) volFailed = true;
  if (inNeb && !vols.empty() && volProg) {
  std::sort(vols.begin(), vols.end(), [](const Vol& x, const Vol& y) { return x.dist > y.dist; });
  // Each pixel writes the depth where the volume has hidden half of what is
  // behind it (else where its ray ends), so the curtain and trails drawn into
  // the same pass afterwards are hidden behind a fireball and drawn over it in
  // front; and a body in front of the fireball hides it.
  glEnable(GL_DEPTH_TEST);
  glDepthFunc(GL_GREATER);
  glDepthMask(GL_TRUE);
  glEnable(GL_BLEND);
  glBlendFuncSeparate(GL_ONE, GL_SRC_ALPHA, GL_ZERO, GL_SRC_ALPHA);   // colour composites, transmittance multiplies
  glUseProgram(volProg);
  auto V = [&](const char* n) { return glGetUniformLocation(volProg, n); };
  glActiveTexture(GL_TEXTURE5); glBindTexture(GL_TEXTURE_3D, billowTexture()); glActiveTexture(GL_TEXTURE0);
  glUniform1i(V("uBillow"), 5);
  glUniformMatrix3fv(V("uViewRot"), 1, GL_TRUE, camMatrix);
  const double th = std::tan((double)zoom * M_PI / 360.0);
  glUniform2f(V("uTan"), (float)(th * (fbHeight > 0 ? (double)fbWidth / (double)fbHeight : 1.0)), (float)th);
  glUniform2f(V("uRes"), (float)nebFboW, (float)nebFboH);
  glUniform1f(V("uHotGain"), std::exp2(hotMatterStops));
  glUniform1f(V("uHotSqueeze"), 1.0f - hotMatterRange);
  glUniform2f(V("uNF"), RenderedObject::sZNear, RenderedObject::sZFar);
  glBindVertexArray(blitVAO);
  for (const Vol& v : vols) {
    const MushNow& n = v.n;
    const RenderedObject& ro = v.T->renderedObject;
    const double rad = (double)v.T->renderRadius() * (double)activeSizeExag();
    const double L = n.Rh, k = v.Rm / rad / L;                     // AU to local units (the cap's radius)
    const dvec3 pc = centreOf(ro) * k, g = (centreOf(ro) + n.up * rad) * k;
    glUniform3f(V("uPC"), (float)pc.x, (float)pc.y, (float)pc.z);
    glUniform3f(V("uG"), (float)g.x, (float)g.y, (float)g.z);
    glUniform1f(V("uPR"), (float)(v.Rm / L));
    glUniform1f(V("uLen"), (float)(rad * L / v.Rm));
    glUniform3f(V("uUp"), (float)n.up.x, (float)n.up.y, (float)n.up.z);
    if (n.plume) {
      glUniform4f(V("uShape0"), (float)(n.hc / L), 1.0f, (float)(n.hB / L), (float)(n.Rs / L));
      glUniform4f(V("uShape1"), (float)n.coneS, (float)n.coneC, 0.0f, 0.0f);
    } else {
      glUniform4f(V("uShape0"), (float)(n.hc / L), 1.0f, (float)(n.Rv / L), (float)(n.Rr / L));
      glUniform4f(V("uShape1"), (float)(n.Rs / L), n.Rs > 0.0 ? 1.0f : 0.0f, (float)(std::max(n.skirtR, 1.0) / L), (float)(n.skirtH / L));
    }
    glUniform4f(V("uHeat"), (float)n.Tc, (float)n.fade, (float)n.grey, (float)n.evo);
    glUniform1f(V("uK"), (float)n.K);
    glUniform1f(V("uSurf"), (float)n.surf);
    glUniform1f(V("uSeed"), v.seed);
    glUniform1f(V("uPlOn"), n.plume ? 1.0f : 0.0f);
    glUniform3f(V("uDown"), (float)n.down.x, (float)n.down.y, (float)n.down.z);
    glUniform4f(V("uPl"), (float)n.asym, (float)n.shear, (float)n.fall, (float)(n.airTop / L));
    glUniform1f(V("uJet"), (float)n.jet);
    // Lightning: cells of about 3 km of the dusty cloud, in seconds since it went off.
    glUniform2f(V("uBolt"), (float)std::fmod(v.t, 3600.0), (float)std::clamp(3000.0 / L, 0.08, 0.6));
    {   // what it is made of: the ground round where it struck
      double Rb[9]; EulerDegToMat3d(ro.rotationDeg, Rb);
      float Rf[9]; for (int q = 0; q < 9; ++q) Rf[q] = (float)Rb[q];
      glUniformMatrix3fv(V("uBodyR"), 1, GL_TRUE, Rf);
      const GLuint tex = n.plume ? ro.textureHandle() : 0;
      glActiveTexture(GL_TEXTURE6); glBindTexture(GL_TEXTURE_2D, tex); glActiveTexture(GL_TEXTURE0);
      glUniform1i(V("uPic"), 6);
      glUniform1f(V("uPicOn"), tex ? 1.0f : 0.0f);
      const vec3 mc = ro.hasMeanColor() ? ro.meanColor : v.T->data.color;
      glUniform3f(V("uRockMean"), mc.x, mc.y, mc.z);
    }
    // What bounds it: the ground up to the cap's top, the cap's width and its billows
    // (a plume's lean and its long downrange side too).
    double top = (n.hc + n.Rv) / L, half = 0.5 * top + 0.3, wide = std::max(1.0, n.skirtR / L) + 0.6;
    dvec3 bc = g + n.up * (half - 0.3);
    double Br = std::sqrt(half * half + wide * wide);
    if (n.plume) {                 // the ball round its fallen centre, leaned and stretched, and the column under it
      const double hc = n.hc / L, reach = (1.0 + 0.6 * n.asym) * (1.0 + n.shear) + 0.4;
      top = std::max(hc + 1.0, n.hB / L);
      const double lo = std::max(hc - 1.0, 0.0);
      half = 0.5 * (top - lo);
      bc = g + n.up * (lo + half) + n.down * (0.5 * n.shear * top);
      Br = std::sqrt(half * half + reach * reach) + 0.3;
    }
    glUniform3f(V("uBc"), (float)bc.x, (float)bc.y, (float)bc.z);
    glUniform1f(V("uBr"), (float)Br);
    // The strongest light, as the puffs take it.
    vec3 sunDir{0, 1, 0}, sunLit{0, 0, 0}; float best = -1.0f;
    const size_t nl = std::min({ro.litPositions.size(), ro.litColors.size(), (size_t)8});
    const dvec3 gw = centreOf(ro) + n.up * rad;
    for (size_t i = 0; i < nl; ++i) {
      const dvec3 Lv{ro.litPositions[i].x - gw.x, ro.litPositions[i].y - gw.y, ro.litPositions[i].z - gw.z};
      const double d2 = std::max(dot3(Lv, Lv), 1e-30);
      const vec3 lc = ro.litColors[i] * (float)(1.0 / d2);
      const float kk = 0.2126f * lc.x + 0.7152f * lc.y + 0.0722f * lc.z;
      if (kk > best) { best = kk; sunLit = lc * 0.6f; sunDir = vec3(normalize(Lv)); }
    }
    glUniform3f(V("uSunDir"), sunDir.x, sunDir.y, sunDir.z);
    glUniform3f(V("uSunLit"), sunLit.x, sunLit.y, sunLit.z);
    // Only the pixels its bounds can cover: the corners of a box round the
    // bounding sphere, in view; the whole pass if any is behind the camera.
    float rect[4] = {-1.0f, -1.0f, 1.0f, 1.0f};
    {
      double x0 = 1e30, y0 = 1e30, x1 = -1e30, y1 = -1e30; bool behind = false;
      for (int cI = 0; cI < 8 && !behind; ++cI) {
        const dvec3 w{bc.x + ((cI & 1) ? Br : -Br), bc.y + ((cI & 2) ? Br : -Br), bc.z + ((cI & 4) ? Br : -Br)};
        const double vx = camMatrix[0] * w.x + camMatrix[1] * w.y + camMatrix[2] * w.z;
        const double vy = camMatrix[3] * w.x + camMatrix[4] * w.y + camMatrix[5] * w.z;
        const double vz = camMatrix[6] * w.x + camMatrix[7] * w.y + camMatrix[8] * w.z;
        if (vz > -1e-6 * Br) { behind = true; break; }
        const double nx = vx / -vz / (th * (fbHeight > 0 ? (double)fbWidth / (double)fbHeight : 1.0)), ny = vy / -vz / th;
        x0 = std::min(x0, nx); x1 = std::max(x1, nx); y0 = std::min(y0, ny); y1 = std::max(y1, ny);
      }
      if (!behind) {
        if (x1 < -1.0 || x0 > 1.0 || y1 < -1.0 || y0 > 1.0) continue;          // not in view
        rect[0] = (float)std::max(x0, -1.0); rect[1] = (float)std::max(y0, -1.0);
        rect[2] = (float)std::min(x1, 1.0);  rect[3] = (float)std::min(y1, 1.0);
      }
    }
    glUniform4fv(V("uRect"), 1, rect);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
  }
  glBindVertexArray(0);
  glDepthMask(GL_FALSE);
  setUp = false;                                    // the draws below set their own state again
  }
  for (Impact& im : gImpacts) {
    if (im.target < 0 || im.target >= (int)objs.size() || im.ej.empty()) continue;
    PhysicsObject& T = objs[(size_t)im.target];
    const double age = (simClockYears - im.clock0) * kYrS;
    if (age < 0.0) continue;
    if (age > im.tEnd) continue;
    begin(T);
    const RenderedObject& ro = T.renderedObject;
    const dvec3 cc = centreOf(ro);
    const float rad = (float)((double)T.renderRadius() * (double)activeSizeExag());
    const vec3 alb = ro.hasMeanColor() ? ro.meanColor : T.data.color;
    const int nl = (int)std::min({ro.litPositions.size(), ro.litColors.size(), (size_t)8});
    const float atm = T.atmosphereEnabled ? std::min(T.atmosphereHeight, 0.03f) : 0.0f;
    auto common = [&](GLuint pr) {
      auto L = [&](const char* n) { return glGetUniformLocation(pr, n); };
      glUniformMatrix4fv(L("uProj"), 1, GL_FALSE, proj);
      glUniformMatrix3fv(L("uViewRot"), 1, GL_TRUE, camMatrix);
      glUniform3f(L("uCentre"), (float)cc.x, (float)cc.y, (float)cc.z);
      glUniform1f(L("uRad"), rad);
      glUniform1f(L("uAge"), (float)age);
      glUniform1f(L("uTForm"), (float)im.m.tForm);
      glUniform1f(L("uMu"), (float)(im.m.g / im.m.Rm));
      glUniform1f(L("uRadM"), (float)im.m.Rm);
      glUniform1f(L("uAtm"), atm);
      glUniform1f(L("uHotGain"), std::exp2(hotMatterStops));
      glUniform1f(L("uHotSqueeze"), 1.0f - hotMatterRange);
      glUniform3f(L("uAlbedo"), alb.x, alb.y, alb.z);
      glUniform1i(L("uLightCount"), nl);
      if (nl > 0) { glUniform3fv(L("uLightPositions"), nl, &ro.litPositions[0].x); glUniform3fv(L("uLightColors"), nl, &ro.litColors[0].x); }
      return L;
    };
    // The curtain: one sheet over the grid, its points read from a buffer.
    static GLuint gridVao = 0, gridEbo = 0; static GLsizei gridN = 0;
    if (!gridVao) {
      std::vector<GLuint> idx;
      const GLuint cols = kCurtP + 1;
      for (GLuint i = 0; i + 1 < (GLuint)kCurtX; ++i)
        for (GLuint j = 0; j < (GLuint)kCurtP; ++j) {
          const GLuint a = i * cols + j, b = a + 1, c = a + cols, d = c + 1;
          idx.insert(idx.end(), {a, c, b, b, c, d});
        }
      glGenVertexArrays(1, &gridVao); glGenBuffers(1, &gridEbo);
      glBindVertexArray(gridVao);
      glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, gridEbo);
      glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(idx.size() * sizeof(GLuint)), idx.data(), GL_STATIC_DRAW);
      glBindVertexArray(0);
      gridN = (GLsizei)idx.size();
    }
    if (!im.vbo) {
      glGenBuffers(1, &im.vbo);
      glBindBuffer(GL_SHADER_STORAGE_BUFFER, im.vbo);
      glBufferData(GL_SHADER_STORAGE_BUFFER, (GLsizeiptr)(im.ej.size() * sizeof(Ej)), im.ej.data(), GL_STATIC_DRAW);
      glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    }
    glUseProgram(prog);
    {
      auto L = common(prog);
      glUniform1i(L("uNX"), kCurtX); glUniform1i(L("uNP"), kCurtP);
      glUniform1f(L("uTau0"), 6.0f);
      glUniform1f(L("uSeed"), std::fmod(im.seed * 0.137f, 1.0f));
      glActiveTexture(GL_TEXTURE5); glBindTexture(GL_TEXTURE_3D, billowTexture()); glActiveTexture(GL_TEXTURE0);
      glUniform1i(L("uBillow"), 5);
      // its rock: the ground each part of it was thrown from, read over a
      // wider patch than the crater so the ground's own patterns show in it
      float R0f[9]; for (int q = 0; q < 9; ++q) R0f[q] = (float)im.R0[q];
      glUniformMatrix3fv(L("uToBody0"), 1, GL_TRUE, R0f);
      glUniform3f(L("uSite"), (float)im.site.x, (float)im.site.y, (float)im.site.z);
      glUniform1f(L("uWide"), (float)(0.04 * im.m.Rm / (0.5 * im.m.Dtc)));
      const GLuint tex = ro.textureHandle();
      glActiveTexture(GL_TEXTURE6); glBindTexture(GL_TEXTURE_2D, tex); glActiveTexture(GL_TEXTURE0);
      glUniform1i(L("uPic"), 6);
      glUniform1f(L("uPicOn"), tex ? 1.0f : 0.0f);
    }
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 23, im.vbo);
    glBindVertexArray(gridVao);
    glDrawElements(GL_TRIANGLES, gridN, GL_UNSIGNED_INT, nullptr);
    // The small pieces, as streaks along their paths.
    if (!im.sp.empty()) {
      if (!im.spVbo) {
        glGenVertexArrays(1, &im.spVao); glGenBuffers(1, &im.spVbo);
        glBindVertexArray(im.spVao);
        glBindBuffer(GL_ARRAY_BUFFER, im.spVbo);
        glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(im.sp.size() * sizeof(Ej)), im.sp.data(), GL_STATIC_DRAW);
        for (int a = 0; a < 4; ++a) {
          glEnableVertexAttribArray((GLuint)a);
          glVertexAttribPointer((GLuint)a, 4, GL_FLOAT, GL_FALSE, sizeof(Ej), (const void*)(sizeof(float) * 4 * a));
          glVertexAttribDivisor((GLuint)a, 1);
        }
      }
      glUseProgram(streakProg);
      auto S = common(streakProg);
      glUniform1f(S("uBlur"), (float)(0.2 * im.m.tForm));
      glUniform2f(S("uRes"), (float)vp[2], (float)vp[3]);
      glUniform1f(S("uPxPerRad"), (float)((double)vp[3] / (2.0 * std::tan((double)zoom * M_PI / 360.0))));
      glUniform1f(S("uDust"), (float)(0.03 * im.m.Dtc));
      glBindVertexArray(im.spVao);
      glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 2 * (10 + 1), (GLsizei)im.sp.size());   // kN segments (impactStreakVert.glsl)
    }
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
    begin(T);
    glUseProgram(trailProg);
    auto Ut = [&](const char* n) { return glGetUniformLocation(trailProg, n); };
    glActiveTexture(GL_TEXTURE5); glBindTexture(GL_TEXTURE_3D, billowTexture()); glActiveTexture(GL_TEXTURE0);
    glUniform1i(Ut("uBillow"), 5);
    glUniformMatrix4fv(Ut("uProj"), 1, GL_FALSE, proj);
    glUniformMatrix3fv(Ut("uViewRot"), 1, GL_TRUE, camMatrix);
    double R[9]; EulerDegToMat3d(ro.rotationDeg, R);
    const float Rf[9]{(float)R[0], (float)R[1], (float)R[2], (float)R[3], (float)R[4], (float)R[5], (float)R[6], (float)R[7], (float)R[8]};
    glUniformMatrix3fv(Ut("uBodyRot"), 1, GL_TRUE, Rf);
    glUniform1f(Ut("uPxPerRad"), (float)((double)vp[3] / (2.0 * std::tan((double)zoom * M_PI / 360.0))));
    glUniform1f(Ut("uHotGain"), std::exp2(hotMatterStops));
    glUniform1f(Ut("uHotSqueeze"), 1.0f - hotMatterRange);
    const double rad = (double)T.renderRadius() * (double)activeSizeExag();
    glUniform3f(Ut("uCentre"), (float)((ro.coordinates.x - gCamAnchor[0]) + cameraTranslate[0] + ro.localOffset.x),
                              (float)((ro.coordinates.y - gCamAnchor[1]) + cameraTranslate[1] + ro.localOffset.y),
                              (float)((ro.coordinates.z - gCamAnchor[2]) + cameraTranslate[2] + ro.localOffset.z));
    glUniform1f(Ut("uRad"), (float)rad);
    glUniform1f(Ut("uRadM"), (float)e.Rm);
    glUniform1f(Ut("uAge"), (float)age);
    glUniform3f(Ut("uAlong"), (float)e.u.x, (float)e.u.y, (float)e.u.z);
    glUniform1f(Ut("uSeed"), (float)std::fmod(std::abs(e.e0.x * 913.7 + e.e0.z * 271.3), 97.0));
    glUniform1f(Ut("uEndS"), e.pts.empty() ? 0.0f : e.pts.back().pad0);
    // The end of the trail is drawn up into the fireball that rises there.
    {
      double rise = 0.0;
      if (e.mush.on && !e.mush.plume) {
        const MushNow mn = mushNow(e.mush, age - e.f.tPeak, R);
        if (mn.on) rise = std::max(mn.hc - e.mush.h0, 0.0);
      }
      for (const Impact& im : gImpacts)
        if (im.target == e.target && im.impactor == e.impactor && im.mush.on && !im.mush.plume) {
          const MushNow mn = mushNow(im.mush, (simClockYears - im.clock0) * kYrS, R);
          if (mn.on) rise = std::max(rise, mn.hc);
        }
      glUniform1f(Ut("uRise"), (float)rise);
    }
    const int nl = (int)std::min({ro.litPositions.size(), ro.litColors.size(), (size_t)8});
    glUniform1i(Ut("uLightCount"), nl);
    if (nl > 0) { glUniform3fv(Ut("uLightPositions"), nl, &ro.litPositions[0].x); glUniform3fv(Ut("uLightColors"), nl, &ro.litColors[0].x); }
    glBindVertexArray(e.vao);
    glDrawArrays(GL_POINTS, 0, (GLsizei)e.pts.size());
  }
  if (setUp) {
    glBindVertexArray(0);
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
  }
  EndNebulaPass();
}

