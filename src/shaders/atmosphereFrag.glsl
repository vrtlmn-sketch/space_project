#version 460 core
out vec4 FragColor;

in vec3 vPos;

uniform vec3  uCamera;
uniform mat3  uViewRot;            // world -> view (camera looks down -Z)
uniform mat4  uProj;
uniform vec3  uPointCoordinates;   // planet centre (world space)
uniform float uPlanetRadius;
uniform float uAtmosphereRadius;
uniform float uDensityFalloff;     // altitude density exponent
uniform float uIntensity;          // overall in-scatter brightness
uniform float uShow;               // how much of the shell is drawn: less where the ground view's own sky draws the air
uniform vec3  uScatterColor;       // per-channel scattering ratio (Rayleigh-like)

// Dynamic star lighting (same uniforms as defaultFrag)
uniform int   uLightCount;
uniform vec3  uLightPositions[8];
uniform vec3  uLightColors[8];

// Planets coming apart (collision.cpp): the other one's middle from this one's,
// its radius, the way to where they touched, and (since, how many radians the
// blast runs a unit of time, how hard they met, Hot Matter).
uniform float uColl;
uniform vec3  uCollOther;
uniform float uCollOtherR;
uniform vec3  uCollHit;
uniform vec4  uCollT;
uniform mat3  uShape, uShapeInv;   // a planet coming apart: the stretch of its air about its middle (identity when round)
uniform float uCollS;       // a planet collision: how hard this planet was struck (collision_shock.glsl)
uniform float uHotSqueeze;   // Hot Matter Range (collision_light.glsl)
uniform float uCollF;       // a small body's impact: how strong the squeezed air at its blast front is (0 = none)
uniform vec3  uCollP;       // a small body's impact: plasma band, plasma heat, how far the blast stays hot (0 / -1 / 0 = a planet)
// A large impact's effects on the whole planet (impact_global.glsl; zero = none):
uniform vec4  uImpG;        // time since (sqrt(R/g) units), the crater's angle, how bright the rain of rock is, air thrown off over the site (rad)
uniform vec4  uImpH;        // the vapour and dust: optical depth over the planet, how long it holds its heat, the height the rain glows at, the air's scale height (radii)
uniform vec4  uImpK;        // the planet's circular speed (m/s), how long the dust takes to settle (time units)
uniform vec4  uImpS;        // its site (unit, world axes): its own, not the last blast's (uCollHit)

#include "impact_global.glsl"

const int VIEW_SAMPLES  = 24;
const int LIGHT_SAMPLES = 8;

// Ray-sphere: returns (tNear, tFar); miss when tNear > tFar
vec2 raySphere(vec3 ro, vec3 rd, vec3 c, float r)
{
    vec3  oc = ro - c;
    float b  = dot(oc, rd);
    float q  = dot(oc, oc) - r * r;
    float d  = b * b - q;
    if (d < 0.0) return vec2(1e9, -1e9);
    float s = sqrt(d);
    return vec2(-b - s, -b + s);
}

// Density 1 at the surface, exponential falloff, exactly 0 at the shell edge
float densityAt(vec3 p)
{
    float alt = (length(p - uPointCoordinates) - uPlanetRadius)
              / (uAtmosphereRadius - uPlanetRadius);
    alt = clamp(alt, 0.0, 1.0);
    return exp(-alt * uDensityFalloff) * (1.0 - alt);
}

// Optical depth along a segment, normalised by shell thickness (dimensionless)
float opticalDepth(vec3 ro, vec3 rd, float len, float thickness)
{
    float stepLen = len / float(LIGHT_SAMPLES);
    vec3  p  = ro + rd * stepLen * 0.5;
    float od = 0.0;
    for (int i = 0; i < LIGHT_SAMPLES; i++)
    {
        od += densityAt(p) * stepLen;
        p  += rd * stepLen;
    }
    return od / thickness;
}

// The air at p as the planets meet: x how hot, y how much of it is left, z the
// plasma pushed up in front of the other planet, w how much of it is still a
// clear sky (behind the blast it is lofted and full of dust and vapour: it
// glows, it no longer scatters blue light as a sky).
vec4 airShock(vec3 p)
{
    vec3  r     = p - uPointCoordinates;
    float since = uCollT.x, rate = uCollT.y, hard = uCollT.z;
    float thick = uAtmosphereRadius - uPlanetRadius;
    // The other planet runs into this air at kilometres a second: in front of
    // it the air is squeezed and heated past the glow of a returning capsule.
    vec3  q      = p - (uPointCoordinates + uCollOther);
    float dO     = length(q) - uCollOtherR;
    float facing = max(dot(q, -uCollOther) * inversesqrt(max(dot(q, q) * dot(uCollOther, uCollOther), 1e-30)), 0.0);
    float band   = uCollP.x > 0.0 ? uCollP.x : 0.4 * thick;
    float plasma = exp(-dO * dO / (band * band)) * facing * (uCollP.y >= 0.0 ? uCollP.y : hard) * (since < 0.0 ? 1.0 : exp(-since / 0.6));
    float T = 11000.0 * plasma;
    float left = 1.0, clear = 1.0;
    if (since > 0.0 && uCollP.y < 0.0) {
        // Planets meeting: the air goes with the shock in the ground, the same
        // front the ground is drawn with (collision_shock.glsl): from where they
        // met, by the straight distance through the planet, at its speed (rate,
        // radii a unit of time). As the wall of ground comes by, the air over it
        // flares and is thrown up and off: nothing of it is left behind.
        // How strong it still is here decides whether it takes the air: a
        // small or slow blow clears it only near where it struck.
        float D    = length(r * inversesqrt(max(dot(r, r), 1e-30)) - uCollHit);
        float age  = since - D / rate;
        float y    = pow(min(1.0, 1.15 * uCollS / (uCollS + 0.55 * D)), 1.5);       // shockStrength (collision_shock.glsl)
        float take = smoothstep(0.10, 0.30, y);
        if (age > -0.02 && y > 0.03) {
            float a    = max(age, 0.0);
            float peak = mix(9000.0, 2400.0, smoothstep(0.0, 1.6, D)) * (0.45 + 0.55 * hard) * smoothstep(0.03, 0.30, y);
            T = max(T, peak * exp(-a / 0.25) * smoothstep(-0.02, 0.01, age));
            left  = mix(1.0, exp(-a / 0.3), take);
            clear = 1.0 - smoothstep(-0.02, 0.04, age) * take;
        }
    } else if (since > 0.0) {
        float ang   = acos(clamp(dot(r, uCollHit) * inversesqrt(max(dot(r, r), 1e-30)), -1.0, 1.0));
        float reach = since * rate;
        // A small body's blast runs out through the air from the crater; behind
        // it the air is hot, hottest near the crater, and cools: fast from a
        // white heat, then slowly from red.
        if (ang < reach) {
            float age  = since - ang / rate;
            float peak = mix(9000.0, 2400.0, smoothstep(0.0, 2.4, ang)) * (0.45 + 0.55 * hard);
            float t    = peak * (0.35 + 0.65 * exp(-age / 0.8)) * exp(-age / 10.0);
            if (uCollP.z > 0.0) t *= exp(-ang / uCollP.z);
            T = max(T, t * (1.0 + 0.25 * exp(-age / 0.12)));
        }
        // The sky goes with the blast, a soft edge round its front.
        float behind = smoothstep(-0.12, 0.05, reach - ang) * (1.0 - exp(-max(since - ang / rate, 0.0) / 0.2));
        if (uCollP.z > 0.0) behind *= exp(-ang / uCollP.z);
        clear = 1.0 - behind;
        // Over the crater the air is thrown off into space.
        float strip = min(reach, (0.35 + 0.6 * hard) * (uCollP.z > 0.0 ? min(3.0 * uCollP.z, 1.0) : 1.0));
        left = 1.0 - hard * smoothstep(strip, strip * 0.4, ang) * smoothstep(0.0, 0.4, since);
        // The front itself: a band of squeezed air running out over the planet,
        // denser, so it scatters more light (and, where it is moist, condenses).
        if (uCollF > 0.0) {
            float w = 0.04 * reach + 0.002;
            left *= 1.0 + 2.5 * uCollF * exp(-(ang - reach) * (ang - reach) / (w * w));
        }
    }
    return vec4(T, left, plasma, clear);
}

// Hot air gives off light: cool air hardly any, as it is thin; past a few
// thousand degrees it is a plasma, glowing violet-white with the lines of
// nitrogen and oxygen. Against sunlit white ground = 1, as hot rock is.
vec3 airGlow(float T)
{
    if (T < 900.0) return vec3(0.0);
    float t  = clamp(T, 1000.0, 6600.0) / 100.0;
    vec3  bb = vec3(1.0, clamp(0.39008 * log(t) - 0.63184, 0.0, 1.0), t <= 19.0 ? 0.0 : clamp(0.54321 * log(t - 10.0) - 1.19625, 0.0, 1.0));
    vec3  c  = mix(bb, vec3(0.95, 0.78, 1.0), smoothstep(5500.0, 10000.0, T));
    float L  = min(4.8e6 * exp(-25924.0 / T), 2.0e4);
    float e  = 0.04 + 0.5 * smoothstep(3500.0, 9000.0, T);
    float Le = L * e;
    if (Le > 1.0) Le = pow(Le, 1.0 - uHotSqueeze);
    return c / max(dot(c, vec3(0.2126, 0.7152, 0.0722)), 1e-3) * (Le * uCollT.w);
}

void main()
{
    // Everything below is worked out where the planet is round again: a planet
    // drawn out or squashed (collision.cpp shapeOf) has its air the same shape.
    vec3 center = uPointCoordinates;
    vec3 camW   = -uCamera;
    vec3 camPos = center + uShapeInv * (camW - center);
    vec3 rd     = normalize(center + uShapeInv * (vPos - center) - camPos);

    // Segment of the view ray inside the atmosphere shell
    vec2 hit = raySphere(camPos, rd, center, uAtmosphereRadius);
    float t0 = max(hit.x, 0.0);
    float t1 = hit.y;

    // Stop at the planet surface
    vec2 ph = raySphere(camPos, rd, center, uPlanetRadius);
    if (ph.x < ph.y && ph.y > 0.0 && ph.x > 0.0) t1 = min(t1, ph.x);

    if (t1 <= t0) discard;

    // Depth of the point where the ray ENTERS the shell, so the draw can be
    // depth-tested: a body in front of the atmosphere hides it (Earth's glow
    // used to show straight through the Moon), while the planet underneath,
    // always behind the entry point, never does. Reversed-Z, as
    // RenderedObject::perspective builds it: depth = out14 / d - out10. Inside
    // the shell the entry point is the camera, which clamps to the near plane.
    // The floor stays just ABOVE 0: the buffer is cleared to 0 and the test is
    // GL_GREATER, so a far atmosphere sitting exactly at 0 would vanish.
    float dView = -(uViewRot * (center + uShape * (camPos + rd * t0 - center) - camW)).z;
    gl_FragDepth = (dView > 0.0) ? clamp(uProj[3][2] / dView - uProj[2][2], 1e-7, 1.0) : 1.0;

    float thickness = uAtmosphereRadius - uPlanetRadius;
    float stepLen   = (t1 - t0) / float(VIEW_SAMPLES);
    // Per-pixel dither on the first sample so residual step banding scatters into
    // fine noise (invisible after bloom/tonemap) instead of hard concentric rings.
    float dither    = fract(sin(dot(gl_FragCoord.xy, vec2(12.9898, 78.233))) * 43758.5453);
    vec3  p         = camPos + rd * (t0 + stepLen * dither);

    vec3  coeffs    = uScatterColor * 3.0;   // stronger extinction → sharper, redder terminator
    vec3  inScatter = vec3(0.0);
    vec3  dustLit   = vec3(0.0);
    vec3  emit      = vec3(0.0);
    float viewOD    = 0.0;
    float vapOD     = 0.0;                     // rock vapour and dust in front (grey)
    bool  global    = uColl > 0.0 && uImpG.x > 0.0;

    for (int i = 0; i < VIEW_SAMPLES; i++)
    {
        float dens = densityAt(p);
        if (uColl > 0.0) {
            vec4 sh = airShock(p);
            dens *= sh.y;
            float hot = dens + sh.z * 0.3;
            if (sh.x > 900.0) emit += airGlow(sh.x) * hot * (stepLen / thickness) * exp(-viewOD * coeffs);
            viewOD += sh.z * 0.3 * stepLen / thickness;
            dens *= sh.w;
        }
        // A large impact throws off the air over its site, out to where it had
        // more vapour than air above the horizon.
        if (global && uImpG.w > 0.0) {
            float ag = acos(clamp(dot(normalize(p - center), uImpS.xyz), -1.0, 1.0));
            dens *= 1.0 - smoothstep(uImpG.w, 0.4 * uImpG.w, ag) * smoothstep(0.0, 0.4, uImpG.x);
        }
        viewOD += dens * stepLen / thickness;

        // A large impact, over the whole planet: the thrown-out rock coming
        // back in glows as a sheet of meteors high in the air, and the rock
        // vapour and dust spread round it, glowing while hot, then a dark veil.
        float dVap = 0.0;
        if (global) {
            vec3  rn  = (p - center) / uPlanetRadius;
            float rl  = length(rn), alt = rl - 1.0;
            float phi = acos(clamp(dot(rn / rl, uImpS.xyz), -1.0, 1.0)), s = uImpG.x;
            float tr  = exp(-vapOD);
            if (uImpG.z > 0.0 && phi > uImpG.y) {
                float B = uImpG.z * igRainDens(phi, uImpG.y) * igRainRate(phi, s) * igRainHot(phi, uImpK.x);
                float w = 4.0 * uImpH.w, x = (alt - uImpH.z) / w;
                float prof = exp(-x * x) / (1.7725 * w);
                float L = B * prof * stepLen / uPlanetRadius;
                if (L > 0.0) emit += igColour(2300.0) * igHot(min(B, 2.0e4), uCollT.w, uHotSqueeze) * (L / max(B, 1e-20)) * tr * exp(-viewOD * coeffs);
            }
            if (uImpH.x > 0.0) {
                float la = igVapourAge(phi, s);
                float Hv = 4.0 * uImpH.w;
                float tau = uImpH.x * (1.0 + 2.0 * exp(-phi / 0.3)) * smoothstep(0.0, 0.4, la) * exp(-max(la - uImpH.y, 0.0) / max(uImpK.y, 1.0));
                dVap = tau * exp(-max(alt, 0.0) / Hv) / Hv * stepLen / uPlanetRadius;
                float T = igVapourHeat(la, uImpH.y);
                if (T > 900.0 && dVap > 0.0)
                    emit += igColour(T) * igHot(min(4.8e6 * exp(-25924.0 / T), 2.0e4), uCollT.w, uHotSqueeze) * dVap * tr * exp(-viewOD * coeffs);
            }
        }

        int nl = min(uLightCount, 8);
        if (nl == 0)
        {
            // No stars — fixed directional fallback (matches defaultFrag)
            vec3  ldir  = normalize(vec3(0.0, 1.0, 1.0) - p);
            float mu    = dot(rd, ldir);
            float phase = 0.75 * (1.0 + mu * mu) + 1.5 * pow(max(mu, 0.0), 8.0);
            float lightOD = opticalDepth(p, ldir,
                raySphere(p, ldir, center, uAtmosphereRadius).y, thickness);
            inScatter += exp(-(viewOD + lightOD) * coeffs)
                       * dens * (stepLen / thickness) * phase;
        }
        for (int L = 0; L < nl; L++)
        {
            vec3 ldir = normalize(center + uShapeInv * (uLightPositions[L] - center) - p);

            // Planet shadow: skip when the light ray hits the planet body
            vec2 lp = raySphere(p, ldir, center, uPlanetRadius);
            if (lp.x < lp.y && lp.x > 0.0) continue;

            float lLen    = raySphere(p, ldir, center, uAtmosphereRadius).y;
            float lightOD = opticalDepth(p, ldir, lLen, thickness);

            float mu    = dot(rd, ldir);
            float phase = 0.75 * (1.0 + mu * mu) + 1.5 * pow(max(mu, 0.0), 8.0);   // Rayleigh phase

            inScatter += uLightColors[L]
                       * exp(-(viewOD + lightOD) * coeffs)
                       * dens * (stepLen / thickness) * phase * exp(-vapOD);
            // Dust lit by the sun: grey-brown, mostly forward.
            if (dVap > 0.0) dustLit += uLightColors[L] * dVap * exp(-vapOD) * exp(-viewOD * coeffs) * (0.08 + 0.25 * pow(max(mu, 0.0), 4.0));
        }
        vapOD += dVap;
        p += rd * stepLen;
    }

    vec3 color = inScatter * coeffs * uIntensity + emit + dustLit * vec3(0.55, 0.48, 0.40);

    // Scalar view transmittance for compositing (blend: ONE, ONE_MINUS_SRC_ALPHA)
    float alpha = 1.0 - exp(-viewOD * dot(coeffs, vec3(0.299, 0.587, 0.114)) - vapOD);
    // A planet coming apart: the fire is not behind its air but in it and past
    // it, and a sphere that dims what is behind it drew a dark ring round the fire.
    if (uColl > 0.0 && uCollP.y < 0.0) alpha = 0.0;

    FragColor = vec4(color, clamp(alpha, 0.0, 1.0)) * uShow;
}
