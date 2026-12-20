#pragma once
#include <memory>
#include <vector>
#include "mathStructs.h"

class PhysicsObject;
class Renderer;
class CloudObject;

// Two planets with "Simulate collision" ticked become particles when they meet:
// smoothed particle hydrodynamics (pressure, shock heating) with self-gravity
// from the Barnes-Hut octree. It is worked out on CPU threads a few recorded
// frames ahead of what is shown, so the view never waits for it.
namespace collision {
// Once a frame, before anything steps: finds a pair about to meet, and returns
// how many of `wanted` steps may be taken now.
int  Pace(std::vector<PhysicsObject>& objects, std::vector<std::unique_ptr<CloudObject>>& clouds, Renderer& renderer, int wanted);
// The two bodies feel each other through their particles, not as points.
bool Partners(const PhysicsObject& a, const PhysicsObject& b);
// Where a body's matter is after `steps` steps, from the pair's common centre
// of mass (AU, AU/yr). False before the collision began.
bool MatterAt(const PhysicsObject& o, unsigned int steps, dvec3& offset, dvec3& velocity);
// The light the hot matter gives off, as a star: where (AU, from where the body
// is drawn) and its colour times its visible light against the Sun's.
bool Glow(const PhysicsObject& o, dvec3& offset, vec3& colour);
// The recording is dropped and things go on from where they are shown.
void CarryOn(std::vector<PhysicsObject>& objects);
void Cancel();
// How molten it is under its crust, 0 to 1: as set, or by its size and density.
// Nothing under a gas giant glows; a small world has cooled.
float InnerHeat(const PhysicsObject& o);
}
