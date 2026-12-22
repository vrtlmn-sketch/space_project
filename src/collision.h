#pragma once
#include <cmath>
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
// A planet's air while it comes apart. Offsets in AU from where the body is
// drawn: its matter's middle and the other planet's. `hit` points from it to
// where they touched (unit, world axes), `since` is the time since (sim units;
// below 0 before), `rate` how fast the shock in the ground runs (its radii a
// unit of time, straight through the planet), `torn` how much of it is torn.
struct Air { dvec3 centre, other; float otherR{0}; vec3 hit{}; float since{-1}, rate{1}, hard{1}, torn{0}, blow{1}; float shape[6]{1, 1, 1, 0, 0, 0}; };
bool AirOf(const PhysicsObject& o, int lockObj, Air& a);
// A planet in pieces: its matter as drawn now (up to ~600 points), as offsets
// from its position, for the outline round it. False when it is whole.
bool Outline(const PhysicsObject& o, int lockObj, std::vector<dvec3>& off);   // lockObj: the object the camera goes along with
// The recording is dropped and things go on from where they are shown.
void CarryOn(std::vector<PhysicsObject>& objects);

// A body under this share of the other's radius does not come apart with it: it
// strikes, the planet stays whole and gets a crater (impact.cpp).
constexpr double kImpactRatio = 0.15;
bool ImpactSized(const PhysicsObject& a, const PhysicsObject& b);
// From Pace, for a pair of that kind about to meet: how many steps may be taken.
int  ImpactPace(std::vector<PhysicsObject>& objects, std::vector<std::unique_ptr<CloudObject>>& clouds, Renderer& renderer, int wanted, int i, int j);
void ImpactsCarryOn(std::vector<PhysicsObject>& objects);   // from CarryOn
void ForgetImpacts(std::vector<PhysicsObject>& objects);    // a reset, a project loaded, a body removed
// Once a frame, after the bodies are stepped: craters, air and fireball light
// for the frame (on the bodies, see PhysicsObject::impactAir).
void Dress(std::vector<PhysicsObject>& objects, double clockYears, float hotGain);
void Cancel();
// How molten it is under its crust, 0 to 1: as set, or by its size and density.
// Nothing under a gas giant glows; a small world has cooled.
float InnerHeat(const PhysicsObject& o);
// How strong a planet collision's shock is a straight distance D (radii) from
// where it struck, for a blow a (collision_shock.glsl's shockStrength).
inline float ShockStrength(float a, float D) { return std::pow(std::min(1.0f, 1.15f * a / (a + 0.55f * D)), 1.5f); }
// Hot Matter Range: 0 = true brightness. A brightness against sunlit white
// ground above 1 is raised to the power (1 - squeeze), so the brightest parts
// come down most and dim red is as it was. The shaders do the same
// (uHotSqueeze), and so does the light the hot matter casts.
inline float gHotSqueeze = 0.0f;
inline double HotSqueeze(double white) { return white > 1.0 ? std::pow(white, 1.0 - (double)gHotSqueeze) : white; }
inline double HotSqueezeShare(double white) { return white > 1.0 ? HotSqueeze(white) / white : 1.0; }
}
