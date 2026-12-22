#pragma once
#include <vector>
#include "mathStructs.h"
#include "physicsObject.h"

// A planet's rings under the pull of what passes by (ringDyn.cpp). For planets
// with "Simulate collision": a fixed shape until a passing body raises a tide
// on them, then points that orbit, recorded with the planet's steps.
namespace rings {
// Once a frame, after the bodies have been stepped. dtYears: one recorded step.
void Step(std::vector<PhysicsObject>& objects, double dtYears, bool paused);
// A collision taking a ring's points over: each ring's sheet, places and speeds
// from the planet (AU, AU a year), how far across the ring each began, alive.
struct TakeSheet { int nr{0}, nt{0}; PlanetRing ring; std::vector<dvec3> pos, vel; std::vector<float> u; std::vector<uint8_t> live; };
bool Take(const PhysicsObject& o, std::vector<TakeSheet>& out);
void Forget();          // a project loaded
// For a sheet of nr rows of nt points (records of 8 int16, starts as x y z u):
// how many points each row has slid round against the first, appended to out.
void RowShifts(const int16_t* rec, const float* from, int first, int nr, int nt, std::vector<int>& out);
}
