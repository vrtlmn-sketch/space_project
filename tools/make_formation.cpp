// Write a formation file from the REAL in-program galaxy generator.
//
//   g++ -std=c++20 -O2 -Isrc -Ivendor/include -o /tmp/make_formation \
//       tools/make_formation.cpp src/universeGen.cpp && /tmp/make_formation
//
// Formations used to come from templates/formations/generate_milky_way*.py,
// which is a SECOND galaxy model: the bulge, the measured disc scale length,
// the bar and the trailing-arm fix all landed in universeGen.cpp and none of
// them reached the baked files. This runs the generator every universe galaxy
// runs, so there is one model again.
//
// ── The one thing to be careful about: WHICH WAY IS UP ────────────────────
// The generator builds its disc in XY and spins it with angular momentum along
// -Z. The Milky Way formation has always been Y-up (disc in XZ, L along +Y),
// and projects/milky_way.json depends on that: Sol sits 26 000 ly from
// Sagittarius A* carrying a 45.109 AU/yr drift, and r x v for it comes out
// along +Y. Every planet carries the same drift. Get this backwards and the
// solar system orbits against its own galaxy.
//
//   (x, y, z) -> (x, -z, y)
//
// maps -Z onto +Y. Determinant +1, so it is a proper rotation: handedness and
// spin sense are both preserved, and Sol needs no change at all.
#include "universeGen.h"
#include <cmath>
#include <cstdlib>
#include <algorithm>
#include <cstdio>
#include <vector>

static const double LY = 63241.0;

int main(int argc, char** argv) {
  GalaxyDesc d;
  d.seed        = 20260906u;
  d.type        = GalaxyType::Spiral;
  d.radius      = 3.161e9f;      // AU — 50 000 ly, the outer radius the old file had
  d.arms        = 4;             // two major arms (Scutum-Centaurus, Perseus) and two minor (Norma, Sagittarius)
  d.inclination = 0.0f;          // built flat; the rotation below is the only reorientation
  d.roll        = 0.0f;

  GalaxyShape& s = d.shape;
  s.vFlat      = 46.0f;          // 220 km/s
  // The Milky Way is an SBbc. A bar is a PLACED pattern here, not a dynamical
  // one — its stars get the same circular velocity as everything else, so
  // differential rotation smears it over about one galactic rotation if the
  // cloud is left simulating. The spiral arms have exactly the same property,
  // so this adds no fragility that was not already there.
  s.barFrac    = 0.10f;
  s.barLength  = 0.20f;          // ~10 000 ly half-length
  s.barWidth   = 0.30f;
  s.barAngle   = 0.44f;          // ~25 deg, roughly the real bar's angle to the Sun line
  s.bulgeFrac  = 0.11f;

  // A wide disc. The measured scale length (0.146) is right and LOOKS wrong:
  // three quarters of the stars fell inside 18 500 ly, so the part that read
  // as the galaxy ended there and the Sun, correctly placed at 26 000, sat
  // outside it in the dark. Every picture of the Milky Way shows the Sun about
  // half way out of a broad disc, and that is the one to match.
  s.discScale    = (argc > 1) ? (float)std::atof(argv[1]) : 0.24f;
  s.extendedFrac = 0.20f;

  // Arms: two major and two minor, wound at about 12 degrees so they wrap the
  // disc more than once, starting at the ends of the bar.
  s.armMinor         = 2;
  s.armMinorStrength = 0.45f;
  s.armWinding       = 4.0f;     // pitch = atan(1/4.0) = 14 deg; tighter reads as rings
  s.armStrength      = 0.62f;
  s.armSpread        = 0.40f;
  s.armsFromBar      = true;
  s.armPhase         = s.barAngle - std::log(s.barLength / s.discScale + 0.01f) * s.armWinding;

  // Spurs between the arms, and one through the Sun: the Orion Arm. The Sun is
  // at (0, 0, +26 000 ly) from the centre in the file's frame, which is
  // (0, +26 000 ly) in the generator's disc (see the mapping below).
  s.spurCount   = 16;
  s.spurFrac    = 0.15f;
  s.spurLength  = 0.45f;
  s.spurWidth   = 0.028f;
  s.spurAtR     = (float)(26000.0 * LY);
  s.spurAtTheta = 1.5707963f;

  // The renderer draws dust and gas from the first kSoft of them and the glow
  // from as many as it can pay for (RenderedObject::softRef), so the count is
  // what the star points and the view from outside get; argv[2] overrides
  // it. The first 20 000 are the same stars at any count. argv[3] is the
  // number of stars its glow is worth in light (0 = all of them).
  const int kSoft = 20000;
  const int N = (argc > 2) ? std::atoi(argv[2]) : 60000;
  const int kLight = (argc > 3) ? std::atoi(argv[3]) : 0;
  std::vector<vec3> pos, vel;
  GenerateGalaxyStars(d, N, pos, &vel);
  if ((int)pos.size() != N || (int)vel.size() != N) {
    std::fprintf(stderr, "generator returned %zu/%zu, wanted %d\n", pos.size(), vel.size(), N);
    return 1;
  }

  char path[160];
  std::snprintf(path, sizeof path, "templates/formations/milky_way_real_%dk.json", N / 1000);
  FILE* f = std::fopen(path, "w");
  if (!f) { std::perror("open"); return 1; }
  std::fprintf(f, "{\n \"name\": \"Milky Way (real scale) %dK\",\n", N / 1000);
  std::fprintf(f, " \"description\": \"Spiral galaxy at REAL scale: 50,000 ly disc radius in AU units "
                  "(1 ly = 63241 AU). Barred SBbc with a bulge, two major and two minor arms and spurs between them, from the in-program generator "
                  "(universeGen.cpp, seed %u). Centre it on Sagittarius A*; the Sun then sits inside "
                  "the disc at 26,000 ly. Flat rotation curve ~46 AU/yr. %dK particles.\",\n", d.seed, N / 1000);
  if (N > kSoft)  std::fprintf(f, " \"softRef\": %d,\n", kSoft);
  if (kLight > 0) std::fprintf(f, " \"lightCount\": %d,\n", kLight);
  std::fprintf(f, " \"particleMass\": 1.0,\n \"particles\": [\n");
  for (int i = 0; i < N; ++i) {
    const vec3& p = pos[(size_t)i];
    const vec3& v = vel[(size_t)i];
    std::fprintf(f,
      "  {\"position\": [%.9g, %.9g, %.9g], \"velocity\": [%.4f, %.4f, %.4f]}%s\n",
      (double)p.x, -(double)p.z, (double)p.y,        // (x, y, z) -> (x, -z, y)
      (double)v.x, -(double)v.z, (double)v.y,
      (i + 1 < N) ? "," : "");
  }
  std::fprintf(f, " ]\n}\n");
  std::fclose(f);

  // ── Report, so the file is never written on trust ──
  double Lx=0, Ly=0, Lz=0, r2=0, z2=0, rmax=0;
  for (int i = 0; i < N; ++i) {
    const double x =  (double)pos[(size_t)i].x, y = -(double)pos[(size_t)i].z, z = (double)pos[(size_t)i].y;
    const double vx = (double)vel[(size_t)i].x, vy = -(double)vel[(size_t)i].z, vz = (double)vel[(size_t)i].y;
    Lx += y*vz - z*vy; Ly += z*vx - x*vz; Lz += x*vy - y*vx;
    const double rr = std::sqrt(x*x + z*z);         // in-plane is XZ once rotated
    r2 += rr*rr; z2 += y*y; if (rr > rmax) rmax = rr;
  }
  const double Ln = std::sqrt(Lx*Lx + Ly*Ly + Lz*Lz);
  std::printf("wrote %d particles to %s\n", N, path);
  std::printf("  L axis        %.3f %.3f %.3f   (must be 0 1 0 to match Sol)\n", Lx/Ln, Ly/Ln, Lz/Ln);
  std::printf("  outer radius  %.0f ly\n", rmax / LY);
  std::printf("  rms radius    %.0f ly\n", std::sqrt(r2/N) / LY);
  std::printf("  rms height    %.0f ly\n", std::sqrt(z2/N) / LY);
  { std::vector<double> rr; rr.reserve(N);
    for (int i = 0; i < N; ++i) rr.push_back(std::sqrt((double)pos[(size_t)i].x*pos[(size_t)i].x + (double)pos[(size_t)i].y*pos[(size_t)i].y) / LY);
    std::sort(rr.begin(), rr.end());
    std::printf("  stars inside  50%% %.0f ly, 75%% %.0f ly, 90%% %.0f ly\n", rr[N/2], rr[N*3/4], rr[N*9/10]); }
  std::printf("  halo keys     haloVFlat %.3f  haloRCore %.0f\n",
              (double)s.vFlat, (double)(s.rCoreFrac * d.radius));
  return 0;
}
