// What a large impact does to the whole planet, worked out from the clock alone
// (impact.cpp, collision::Dress). Shared by the ground (impact_crater.glsl) and
// the air (atmosphereFrag). Functions only, no uniforms. Times are in the
// planet's own unit sqrt(R / g) (806 s on the Earth), angles from the site in
// radians, as the planet collision's shock is (collision_shock.glsl).

// The planet collision's shock strength (collision_shock.glsl shockStrength, and
// collision::ShockStrength on the CPU): one rule on both sides of the handover.
float igShock(float a, float D) { return pow(min(1.0, 1.15 * a / (a + 0.55 * D)), 1.5); }

// Thrown out at 45 degrees, how far it comes down: tan(phi / 2) = k / (1 - k),
// k = v^2 / (2 g R). Returns k, which is 1 at the antipode (escape).
float igReach(float phi) { float t = tan(min(phi, 3.0) * 0.5); return t / (1.0 + t); }
// When what comes down at phi lands: flat flight near the site, half an orbit at the far side.
float igTArr(float phi) { return sqrt(2.0 * phi) * (1.0 + 0.25 * phi / 3.14159265); }
// Of what is thrown out beyond the crater (a0), the share that comes down beyond
// phi: mass faster than v goes as v^-1.65 (Housen and Holsapple).
float igBeyond(float phi, float a0) { return min(1.0, pow(igReach(phi) / igReach(max(a0, 1e-4)), -0.825)); }
// The share that comes down per steradian at phi. Waves and ejecta both
// converge on the far side, so a little gathers at the antipode.
float igRainDens(float phi, float a0) {
  float e = 0.01 + 0.02 * phi;
  float d = max(igBeyond(phi - e, a0) - igBeyond(phi + e, a0), 0.0) / (2.0 * e) / (6.2831853 * max(sin(phi), 0.03));
  float psi = 3.14159265 - phi;
  return d + 0.12 * igBeyond(2.6, a0) * exp(-psi * psi / 0.02) / 0.0628;
}
// How fast it comes down at phi, at time s: a pulse round its arrival, of unit area.
float igRainRate(float phi, float s) { float t0 = igTArr(phi), w = 0.35 * t0 + 0.4, x = (s - t0) / w; return exp(-x * x) / (1.7725 * w); }
// How much of it is down by s.
float igRainDone(float phi, float s) { float t0 = igTArr(phi), w = 0.35 * t0 + 0.4; return smoothstep(t0 - 1.5 * w, t0 + 1.5 * w, s); }
// Is it still fast enough to glow coming in through the air: its speed against
// the planet's circular speed vc (m/s).
float igRainHot(float phi, float vc) { return smoothstep(2500.0, 4500.0, vc * sqrt(2.0 * igReach(phi))); }

// The rock vapour and dust spread round the planet a little ahead of the rain.
// la: how long it has been at this place. hold: how long it stays at the
// temperature it condenses at, radiating its heat away.
float igVapourAge(float phi, float s) { return s - 0.8 * igTArr(phi); }
float igVapourHeat(float la, float hold) {
  if (la < 0.0) return 0.0;
  return la < hold ? 2300.0 + 1200.0 * exp(-la / 0.3) : 2300.0 * pow(1.0 + (la - hold) / (0.3 * hold + 0.5), -0.33);
}

// Black-body colour of unit luminance (Krystek, as crGlow and airGlow have it).
vec3 igColour(float T) {
  float t = clamp(T, 1000.0, 6600.0) / 100.0;
  vec3 c = vec3(1.0, clamp(0.39008 * log(t) - 0.63184, 0.0, 1.0), t <= 19.0 ? 0.0 : clamp(0.54321 * log(t - 10.0) - 1.19625, 0.0, 1.0));
  return c / max(dot(c, vec3(0.2126, 0.7152, 0.0722)), 1e-3);
}
// Hot Matter: the gain, then brightness over white raised to the Range.
float igHot(float L, float gain, float squeeze) { return (L > 1.0 ? pow(L, 1.0 - squeeze) : L) * gain; }
