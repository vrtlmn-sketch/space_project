#version 460 core
out vec4 FragColor;

in vec3  vPos;
in vec3  vNormal;
in float vU;
in float vThin;
in float vFlat;
in float vSun;
in float vDust;
in float vHeat;
uniform vec3  uDustCol;      // the debris a torn ring is coated by
uniform float uHotGain;      // Hot Matter (0 on a whole ring: nothing glows)
uniform float uHotSqueeze;   // Hot Matter Range

uniform vec3  uCamera;
uniform vec3  uPointCoordinates;   // planet centre (camera-relative world)
uniform float uPlanetRadius;

uniform int   uLightCount;
uniform vec3  uLightPositions[8];
uniform vec3  uLightColors[8];

uniform vec3  uRingColorInner;
uniform vec3  uRingColorOuter;
uniform float uRingOpacity;    // optical depth at normal incidence
uniform float uRingEdgeSoft;
uniform vec4  uRingProf0;      // ringlet strength, gap count, gap width, gap depth
uniform vec4  uRingProf1;      // zone contrast, ringlet detail, seed, unused
uniform float uRingMaxPath;    // outer / thickness — where edge-on thickening stops
uniform float uRingFalloff;    // vertical falloff: 1 = physical edge-on thickening
uniform int   uRealistic;      // 0 = nav look (LDR), 1 = HDR (Cinematic Performant)

#include "rings_common.glsl"

// How bright a LAYER OF PARTICLES is, lit at cosine mu0 and seen at cosine mu
// (Lommel-Seeliger). A ring is not a painted sheet: each particle is lit like a
// small moon, and what changes with a low sun is only how much of the layer is
// in view, which the view angle shares. Lit as a sheet (brightness ~ mu0), a
// ring whose sun never climbs past 27 degrees was drawn at a third of the
// brightness of the planet beside it. 1 when the sun and the eye are equally
// high, more toward grazing views, never more than 1.6.
float ringLayer(float mu0, float mu) {
    return min(2.0 * mu0 / max(mu + mu0, 1e-4), 1.6);
}

void main()
{
    // How much of the radial profile one pixel spans. Everything finer than
    // this is filtered out rather than aliased into a crawling moire.
    float filt = fwidth(vU);

    float dens = ringDensity(vU, uRingEdgeSoft, uRingProf0, uRingProf1, filt) * vThin;
    if (dens <= 0.0005) discard;

    vec3 camPos = -uCamera;                    // spheres render camera-relative
    vec3 V      = normalize(camPos - vPos);
    vec3 N      = normalize(vNormal);

    float tau   = ringOpticalDepth(dens * uRingOpacity, dot(V, N), mix(1.0, uRingMaxPath, clamp(vFlat, 0.0, 1.0)), uRingFalloff);
    float alpha = 1.0 - exp(-tau);
    if (alpha <= 0.001) discard;

    // Colour across the ring, then desaturated where the material is thin.
    // Sparse regions are lit by fewer particles and read grey and cold, dense
    // ones keep their colour — that radial shift is most of what makes a ring
    // look like rock and ice instead of a painted sheet.
    vec3  tint = mix(uRingColorInner, uRingColorOuter, clamp(vU, 0.0, 1.0));
    float grey = dot(tint, vec3(0.299, 0.587, 0.114));
    tint = mix(vec3(grey) * 0.82, tint, smoothstep(0.0, 0.55, min(dens, 1.0)));
    tint = mix(tint, uDustCol, vDust);

    float ndv = dot(N, V);
    vec3  Lo  = vec3(0.0);
    int   nL  = min(uLightCount, 8);

    if (nL == 0) {
        // No stars — same fixed directional fallback the surface shaders use.
        vec3  L   = normalize(vec3(0.0, 1.0, 1.0));
        float ndl = dot(N, L);
        float sameSide = (ndl * ndv > 0.0) ? 1.0 : exp(-tau * 1.5) * 0.75;
        Lo = tint * ringLayer(abs(ndl), abs(ndv)) * sameSide;
    }
    float lightLevel = (nL == 0) ? 1.0 : 0.0;    // how much light reaches here at all, shadow or not
    for (int i = 0; i < nL; i++) {
        vec3  toL = uLightPositions[i] - vPos;
        vec3  L   = normalize(toL);
        lightLevel += max(uLightColors[i].r, max(uLightColors[i].g, uLightColors[i].b)) / max(dot(toL, toL), 1e-9);

        // The planet's own shadow falling across the ring.
        if (ringRaySphere(vPos, L, uPointCoordinates, uPlanetRadius) > 0.0) continue;

        float ndl = dot(N, L);
        // Lit from the viewer's side: reflected. Lit from behind: the light has
        // to come THROUGH the ring, so it arrives attenuated by the ring's own
        // optical depth — thin ringlets glow, thick ones go dark.
        float scat = (ndl * ndv > 0.0) ? 1.0 : exp(-tau * 1.5) * 0.75;
        Lo += uLightColors[i] * tint * ringLayer(abs(ndl), abs(ndv)) * scat * vSun / max(dot(toL, toL), 1e-9);
    }

    // The planet's day side lights the ring too (planetshine): a sphere of
    // albedo 0.45 seen at the phase its sun makes from here. Near the planet it
    // is a fifth of the sunlight, and it is what the night side is lit by.
    if (uPlanetRadius > 0.0) {
        vec3  toP = uPointCoordinates - vPos;
        float dP2 = max(dot(toP, toP), uPlanetRadius * uPlanetRadius);
        vec3  P   = toP * inversesqrt(dP2);
        float ndp = dot(N, P);
        // The planet's middle is in the ring's plane, so its light comes from the
        // half of its disc above the plane onto the top face and the half below
        // onto the bottom one: a flat face lit by half a disc of angular radius
        // th on its horizon gets as much as from a height of 0.21 th.
        float th  = asin(min(uPlanetRadius * inversesqrt(dP2), 1.0));
        float mu0 = max(abs(ndp), 0.21 * th);
        float sP  = (abs(ndp) < 0.21 * th || ndp * ndv > 0.0) ? 1.0 : exp(-tau * 1.5) * 0.75;
        for (int i = 0; i < nL; i++) {
            vec3  toS = uLightPositions[i] - uPointCoordinates;
            float ca  = clamp(dot(normalize(toS), -P), -1.0, 1.0);
            float a   = acos(ca);
            float phase = (sin(a) + (3.14159265 - a) * ca) / 3.14159265;
            vec3  E   = uLightColors[i] / max(dot(toS, toS), 1e-9) * 0.45 * phase * uPlanetRadius * uPlanetRadius / dP2;
            Lo += E * tint * ringLayer(mu0, abs(ndv)) * sP * vSun;
        }
    }

    // A little ambient so the shadowed side reads as dark rather than as a hole.
    // In proportion to the sunlight arriving, not a fixed amount: at Saturn's
    // real distance the sun is ninety times weaker than at 1 AU, and a fixed
    // fill was then three times BRIGHTER than the lit ring, so the planet's
    // shadow all but vanished. Unchanged at 1 AU, where the level is 1.
    Lo += tint * ((uRealistic != 0) ? 0.015 : 0.05) * lightLevel;

    // Grains heated by the vapour they went through glow, as hot rock does.
    if (vHeat > 650.0 && uHotGain > 0.0) {
        float t = clamp(vHeat, 1000.0, 6600.0) / 100.0;
        vec3  c = vec3(1.0, clamp(0.39008 * log(t) - 0.63184, 0.0, 1.0), t <= 19.0 ? 0.0 : clamp(0.54321 * log(t - 10.0) - 1.19625, 0.0, 1.0));
        float L = min(4.8e6 * exp(-25924.0 / vHeat), 2.0e4);
        if (L > 1.0) L = pow(L, 1.0 - uHotSqueeze);
        Lo += c / max(dot(c, vec3(0.2126, 0.7152, 0.0722)), 1e-3) * L * uHotGain;
    }
    // Premultiplied: blend is (ONE, ONE_MINUS_SRC_ALPHA).
    FragColor = vec4(Lo * alpha, alpha);
}
