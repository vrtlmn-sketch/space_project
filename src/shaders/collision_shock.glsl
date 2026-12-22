// The shock running out from where the planets met: through the planet in
// straight lines, so over the ground it arrives by the straight distance.
uniform vec4  uHit[2];       // where each was struck (its own axes, radius 1), how hard
uniform vec2  uFront;        // how fast it goes in each, in its radii per unit of time
uniform float uSince;        // time since they met; under 0 = not yet

// How strong the shock is a straight distance D from where it struck, for a
// blow a (how hard x the striking planet's radius over this one's). It spreads
// through the planet and weakens: a planet-sized blow is strong everywhere, a
// small or slow one only near where it struck. Mirrored on the CPU
// (collision::ShockStrength): change both.
float shockStrength(float a, float D) { return pow(min(1.0, 1.15 * a / (a + 0.55 * D)), 1.5); }
// x: time since it came by here, y: how strong it was, z: how far behind the front this is
vec3 shockAt(vec3 at, int body) {
  float D = distance(at, uHit[body].xyz), c = body == 0 ? uFront.x : uFront.y, a = abs(uHit[body].w);
  if (uSince < 0.0 || a <= 0.0) return vec3(-1.0, 0.0, -1.0);
  return vec3(uSince - D / c, shockStrength(a, D), uSince * c - D);
}
// The ground jumps as it comes by and falls back behind it.
float shockLift(vec3 s) { float x = s.z / 0.13; return x > 0.0 ? s.y * x * exp(1.0 - x) : 0.0; }
