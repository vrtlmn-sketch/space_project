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

Model modelFor(const PhysicsObject& T, const PhysicsObject& I, double vAUyr, double sinT) {
  Model m;
  m.Rm = (double)T.visualRadius * kAUm; m.Ri = (double)I.visualRadius * kAUm;
  const double MT = T.data.mass * kMsunKg, MI = I.data.mass * kMsunKg;
  m.mI = MI;
  m.g = kGsi * MT / (m.Rm * m.Rm);
  const double rhoT = MT / (4.18879 * m.Rm * m.Rm * m.Rm), rhoI = MI / (4.18879 * m.Ri * m.Ri * m.Ri);
  m.v = vAUyr * kAUm / kYrS;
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
  const double S = (double)T.visualRadius + (double)I.visualRadius, vv = dot3(v, v), dv = dot3(d, v);
  const double disc = dv * dv - vv * (dot3(d, d) - S * S);
  if (vv <= 0.0 || disc < 0.0) return wanted;
  const double tau = std::max((-dv - std::sqrt(disc)) / vv, 0.0);        // years to contact
  const dvec3 c = normalize(d + v * tau);
  const double V = std::sqrt(vv);
  const Model m = modelFor(T, I, V, -dot3(v, c) / V);
  // Over in minutes: at a step of hours it would never be seen, so the pace
  // comes down to a fortieth of the time the crater takes to open.
  const double fine = m.tForm / 40.0 / kYrS;
  if (dt > 1.5 * fine && tau < std::max(6.0 * S / V, 3.0 * dt * wanted)) {
    r.ForgetRecording(objs, clouds, true);
    if (r.stepBeforeCollision <= 0.0f) r.stepBeforeCollision = r.simSpeed;
    r.simSpeed = r.pendingSimSpeed = r.stepForCollision = (float)(fine / units::kDtYears);
    return 0;
  }
  if (tau >= dt) return std::clamp((int)(tau / dt), 1, std::max(wanted, 1));
  // It strikes within this step.
  Impact im;
  im.target = i; im.impactor = j; im.m = m;
  im.clock0 = r.simClockYears + tau;
  im.seed = (float)std::fmod(std::abs(c.x * 913.7 + c.y * 271.3 + c.z * 577.1), 97.0);
  double R[9]; EulerDegToMat3d(T.renderedObject.rotationDeg, R);
  im.dirBody = dvec3{R[0]*c.x + R[3]*c.y + R[6]*c.z, R[1]*c.x + R[4]*c.y + R[7]*c.z, R[2]*c.x + R[5]*c.y + R[8]*c.z};
  dvec3 down = v * (1.0 / V) - c * (dot3(v, c) / V);
  if (dot3(down, down) < 1e-8) down = cross3(c, std::abs(c.y) < 0.9 ? dvec3{0, 1, 0} : dvec3{1, 0, 0});
  throwOut(im, c, normalize(down));
  // Its momentum goes into the planet; it is part of it from now on.
  T.data.velocity += (I.data.velocity - T.data.velocity) * (I.data.mass / (T.data.mass + I.data.mass));
  I.absorbedInto = i; I.absorbedStep = I.shownSteps;
  std::cerr << "[impact] " << I.name << " into " << T.name << ": " << m.v / 1000.0 << " km/s at " << std::asin(m.sinT) * 180.0 / kPi
            << " deg, crater " << m.Df / 1000.0 << " km (transient " << m.Dtc / 1000.0 << "), " << m.E << " J, opens in " << m.tForm << " s\n";
  gImpacts.push_back(std::move(im));
  return wanted;
}

void ImpactsCarryOn(std::vector<PhysicsObject>& objs) {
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
  for (auto& o : objs) o.absorbedInto = -1;
}

void Dress(std::vector<PhysicsObject>& objs, double clockYears, float hotGain) {
  for (auto& o : objs) {
    o.renderedObject.craterN = 0;
    o.impactAir = PhysicsObject::ImpactAirState{};
    o.impactLightCol = vec3{0, 0, 0};
  }
  // On the way in: the air in front of it is squeezed into a glowing plasma.
  for (size_t i = 0; i < objs.size(); ++i) {
    PhysicsObject& T = objs[i];
    if (!T.simulateCollision || !T.atmosphereEnabled || T.inertSlot()) continue;
    const double top = (double)T.visualRadius * (1.0 + (double)T.atmosphereHeight);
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
      C[0] = m.complex ? 1.0f : 0.0f; C[1] = im.seed; C[2] = hotGain; C[3] = 0.0f;
    }
    double R[9]; EulerDegToMat3d(ro.rotationDeg, R);
    const dvec3 c{R[0]*im.dirBody.x + R[1]*im.dirBody.y + R[2]*im.dirBody.z,
                  R[3]*im.dirBody.x + R[4]*im.dirBody.y + R[5]*im.dirBody.z,
                  R[6]*im.dirBody.x + R[7]*im.dirBody.y + R[8]*im.dirBody.z};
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
    const double L = 2.0 * kPi * rf * rf / kSunArea * std::exp(-25924.0 / Tv + 25924.0 / 5772.0);   // its visible light against the Sun's
    if (L > 0.0) {
      const vec3 col = bodyColour(Tv) * (float)L;
      if (col.x + col.y + col.z > T.impactLightCol.x + T.impactLightCol.y + T.impactLightCol.z) {
        T.impactLightCol = col;
        T.impactLightOff = c * (((double)T.visualRadius * kAUm + 0.5 * rf) / kAUm);
      }
    }
  }
}

}  // namespace collision

// The rock and vapour thrown out, as soft sprites lit by the Sun and glowing by their heat.
void Renderer::DrawImpacts(std::vector<PhysicsObject>& objs) {
  if (gImpacts.empty() || rayTracerView) return;
  static GLuint prog = 0; static bool failed = false;
  if (failed) return;
  if (!prog) {
    GLuint vs = compileShaderFromFile("src/shaders/impactVert.glsl", GL_VERTEX_SHADER);
    GLuint fs = compileShaderFromFile("src/shaders/impactFrag.glsl", GL_FRAGMENT_SHADER);
    GLint ok = 0;
    if (vs && fs) {
      prog = glCreateProgram();
      glAttachShader(prog, vs); glAttachShader(prog, fs); glLinkProgram(prog);
      glGetProgramiv(prog, GL_LINK_STATUS, &ok);
      if (!ok) { char log[2048]; glGetProgramInfoLog(prog, sizeof log, nullptr, log); std::cerr << "[impact] " << log << "\n"; glDeleteProgram(prog); prog = 0; }
    }
    if (vs) glDeleteShader(vs);
    if (fs) glDeleteShader(fs);
    if (!prog) { failed = true; return; }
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
  if (setUp) {
    glBindVertexArray(0);
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
  }
}
