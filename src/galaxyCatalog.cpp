#include "galaxyCatalog.h"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <map>
#include "json.hpp"

namespace {
constexpr double kLyAU = 63241.077;

// The same name gives the same galaxy on any machine.
uint32_t hashName(const std::string& s) {
  uint32_t h = 2166136261u;
  for (unsigned char c : s) { h ^= c; h *= 16777619u; }
  return h ? h : 1u;
}

struct Draw {
  uint64_t s;
  float uni(float a, float b) {
    s += 0x9E3779B97F4A7C15ull;
    uint64_t z = s;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    z ^= z >> 31;
    return a + (b - a) * (float)((double)(z >> 11) / 9007199254740992.0);
  }
};

// The Hubble stage T runs from -5 (elliptical) over 0 (lenticular), 1 (Sa),
// 3 (Sb), 5 (Sc) and 7 (Sd) to 10 (irregular). Along it the bulge shrinks, the
// arms open, and the stars get younger and bluer.
float along(float T, std::initializer_list<std::pair<float, float>> p) {
  auto a = p.begin();
  if (T <= a->first) return a->second;
  for (auto b = a + 1; b != p.end(); a = b, ++b)
    if (T <= b->first) return a->second + (b->second - a->second) * (T - a->first) / (b->first - a->first);
  return a->second;
}

RealGalaxy build(const nlohmann::json& j) {
  RealGalaxy g;
  g.name  = j.at("name").get<std::string>();
  g.about = j.value("about", std::string());
  g.light = j.value("light", 1.0f);
  const float T   = j.value("T", 4.0f);
  const float bar = j.value("bar", 0.0f);
  const float c   = j.value("c", 0.13f);
  const nlohmann::json ex = j.value("extra", nlohmann::json::object());
  const bool floc = ex.contains("floc"), grand = ex.contains("grand"), lane = ex.contains("lane");

  GalaxyDesc& d = g.desc;
  const auto& p = j.at("pos");
  d.position = dvec3{ p[0].get<double>() * kLyAU, p[1].get<double>() * kLyAU, p[2].get<double>() * kLyAU };
  d.seed     = hashName(j.at("id").get<std::string>());
  // GenerateGalaxyStars leans the disc about X and then turns it about Z,
  // which takes its +Z to (sin i sin r, -sin i cos r, cos i).
  const auto& n = j.at("N");
  const double nx = n[0].get<double>(), ny = n[1].get<double>(), nz = n[2].get<double>();
  d.inclination = (float)std::acos(std::clamp(nz, -1.0, 1.0));
  d.roll        = (float)std::atan2(nx, -ny);

  Draw r{ (uint64_t)d.seed * 0x9E3779B97F4A7C15ull };
  GalaxyShape& s = d.shape;
  const double edge = j.at("r").get<double>() * kLyAU;       // where a photograph of it ends
  // A photograph's edge is not the last star.
  double R = edge * 1.15;

  if (T <= -3.0f) {
    d.type = GalaxyType::Elliptical;
    R = edge * 1.4;
    s.ellipB      = 1.0f;                                    // flattened along its axis only: the tilt and the outline agree
    s.ellipC      = c;
    s.ellipSersic = g.light < 0.3f ? r.uni(1.0f, 1.2f) : r.uni(1.9f, 2.5f);   // the faint dwarfs have no bright middle
  } else if (T >= 10.0f) {
    d.type = GalaxyType::Irregular;
    R = edge;
    s.irrLumps  = 3 + (int)r.uni(0.0f, 4.99f);
    s.irrSpread = std::clamp(c / 0.83f * 0.8f, 0.10f, 0.22f);
  } else {
    d.type = GalaxyType::Spiral;
    s.thickness     = std::clamp(0.030f - 0.0015f * T, 0.014f, 0.032f);
    s.flare         = r.uni(0.3f, 0.6f);
    s.discScale     = r.uni(0.22f, 0.28f);
    s.extendedFrac  = r.uni(0.12f, 0.22f);
    s.bulgeFrac     = along(T, {{-2, 0.46f}, {0, 0.40f}, {1, 0.32f}, {3, 0.20f}, {4, 0.14f}, {5, 0.08f}, {7, 0.04f}, {9, 0.02f}}) * r.uni(0.85f, 1.15f);
    s.bulgeRadius   = along(T, {{-2, 0.10f}, {1, 0.085f}, {3, 0.065f}, {5, 0.045f}, {9, 0.035f}});
    s.bulgeFlat     = r.uni(0.60f, 0.85f);
    s.bulgeSersic   = r.uni(1.9f, 2.5f);
    // winding = 1 / tan(pitch): about 12 degrees at Sa to 26 at Sd. The real Sa
    // value is tighter still, and reads as rings here.
    s.armWinding    = along(T, {{1, 4.8f}, {3, 4.1f}, {5, 3.0f}, {7, 2.1f}, {9, 1.8f}}) * r.uni(0.88f, 1.12f);
    s.armSpread     = r.uni(0.28f, 0.40f);
    s.armStrength   = r.uni(0.55f, 0.75f);
    s.armPhase      = r.uni(0.0f, 6.2831853f);
    s.clusterFrac   = along(T, {{0, 0.03f}, {3, 0.14f}, {6, 0.24f}});
    s.clusterCount  = 40 + (int)r.uni(0.0f, 40.0f);
    s.spurWidth     = r.uni(0.022f, 0.040f);
    s.spurLength    = r.uni(0.30f, 0.60f);
    s.spurCount     = 10 + (int)r.uni(0.0f, 14.0f);
    s.spurFrac      = r.uni(0.06f, 0.14f);
    d.arms = ex.value("arms", r.uni(0.0f, 1.0f) < 0.45f ? 2 : 4);
    if (d.arms >= 4) { s.armMinor = d.arms / 2; s.armMinorStrength = r.uni(0.3f, 0.6f); }
    if (grand) { s.armStrength = 0.80f; s.armSpread = 0.28f; s.spurFrac = 0.05f; }
    if (floc || T >= 8.0f || (!grand && !ex.contains("arms") && r.uni(0.0f, 1.0f) < 0.25f)) {
      s.armStrength *= 0.40f;
      s.spurCount = 24 + (int)r.uni(0.0f, 24.0f);
      s.spurFrac  = r.uni(0.20f, 0.32f);
    }
    // The Magellanic kind: a bar and one loose arm.
    if (T >= 8.0f) { d.arms = 1; s.armMinor = 0; s.armStrength = 0.16f; s.armSpread = 0.9f; s.bulgeFrac = 0.0f; s.discScale = 0.28f;
                     s.spurFrac = 0.0f; s.spurCount = 0; s.clusterFrac = 0.12f; }   // spurs all leave the one arm, and drew it as a solid arc
    if (T <= 0.0f) { s.armStrength = 0.0f; s.spurCount = 0; s.spurFrac = 0.0f; }   // a lenticular has a disc and no arms
    if (bar > 0.0f) {
      s.barFrac   = (T >= 8.0f ? 0.16f : 0.13f) * (0.4f + 0.6f * bar);
      s.barLength = T >= 8.0f ? r.uni(0.32f, 0.42f) : r.uni(0.18f, 0.30f);
      s.barWidth  = T >= 8.0f ? 0.60f : r.uni(0.24f, 0.38f);
      s.barAngle  = r.uni(0.0f, 6.2831853f);
      if (T > 0.0f && T < 8.0f) {
        s.armsFromBar = true;
        s.armPhase    = s.barAngle - std::log(s.barLength / s.discScale + 0.01f) * s.armWinding;
      }
    }
    if (lane) {
      // A great ball of old stars with a thin dusty disc through it, seen
      // nearly along the disc: the dark band across Centaurus A, the Sombrero's brim.
      s.bulgeFrac = 0.62f; s.bulgeRadius = 0.24f; s.bulgeFlat = 0.90f; s.bulgeSersic = 2.0f;
      s.barFrac = 0.0f; s.armsFromBar = false;
      s.thickness = 0.012f; s.flare = 0.2f;
    }
  }
  d.radius = (float)R;
  // Rotation speed goes with size, as for the generated ones.
  s.vFlat = std::clamp(46.0f * std::sqrt(d.radius / (50000.0f * 63241.0f)), 5.0f, 78.0f);

  g.temperature = along(T, {{-5, 4300.0f}, {-2, 4600.0f}, {1, 5600.0f}, {3, 7500.0f}, {4, 9000.0f}, {6, 11000.0f}, {9, 13000.0f}}) * r.uni(0.93f, 1.07f);
  // Old galaxies have used their gas and dust up.
  if (T <= -3.0f)               { g.look.set(CloudLook::DustStrength, 0.0f); g.look.set(CloudLook::GasStrength, 0.0f); }
  else if (T <= 0.0f && !lane)  { g.look.set(CloudLook::DustStrength, 0.3f); g.look.set(CloudLook::GasStrength, 0.2f); }
  else if (T >= 8.0f)           { g.look.set(CloudLook::DustStrength, 0.3f); g.look.set(CloudLook::GasStrength, 2.6f); }
  else if (T >= 5.0f)           { g.look.set(CloudLook::GasStrength, 2.6f); }
  return g;
}
}

const std::vector<RealGalaxy>& LoadGalaxyCatalog(const std::string& path) {
  static std::map<std::string, std::vector<RealGalaxy>> kept;
  auto it = kept.find(path);
  if (it != kept.end()) return it->second;
  std::vector<RealGalaxy>& out = kept[path];
  std::ifstream f(path);
  if (!f) { std::cerr << "[universe] no galaxy catalogue at " << path << "\n"; return out; }
  try {
    const nlohmann::json root = nlohmann::json::parse(f);
    for (const auto& j : root.at("galaxies")) out.push_back(build(j));
  } catch (const std::exception& e) {
    std::cerr << "[universe] galaxy catalogue " << path << ": " << e.what() << "\n";
    out.clear();
  }
  return out;
}
