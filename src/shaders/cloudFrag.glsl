#version 460 core
out vec4 FragColor;

uniform float uTemperature; // Kelvin (0 = default warm grey)
uniform int   uRenderMode;  // 0 = Point, 1 = Nebula
uniform int   uRealistic;   // 0 = nav look, 1 = Cinematic Performant (HDR, RT-like)
uniform int   uDMDraw;      // 1 = drawing the dark-matter tail (flat gray dots, debug only)
uniform int   uCloudPass;   // 0 = haze, 1 = core, 3 = dust (reddened extinction)
uniform int   uStarfield;   // 1 = measured catalogue (wide brightness range)
uniform float uRimFade;     // how large this cloud is in the view, against the size the lit-body edge light is right at (1 = that large or larger)
uniform int   uDensityOnly; // 1 = dust pass writes DENSITY (screen-space rim-light map)
uniform float uDustReddening;
uniform float uDustDarkest;    // transmittance of the densest dust (0 = opaque)
uniform float uDustDepth;      // per-sprite optical depth ceiling (harness A/B)
uniform float uStarLumSpread;  // stellar luminosity range: 0 = flat (old), ln(range)
uniform float uStarLumPivotC;  // core pivot: mean CORE flux unchanged at any spread
uniform float uStarLumPivotH;  // haze pivot: its base is constant, so it differs
uniform float uDustStrength;       // overall dust amount (also gates in the vert)
uniform float uUnresolvedStrength; // star-haze brightness (RT parity)
uniform float uGasStrength;        // glowing-gas emission brightness
// Far-field flux correction. A drawn point is a SAMPLE standing in for many
// stars, but its sprite has a screen-size floor and the sample count has a
// floor of its own, so once an object shrinks past a pixel neither can shrink
// any further and its light stops falling off with distance. uPointDim is the
// light each sample is still entitled to (1 = full, set by the CPU from the
// object's true angular size). Without it a galaxy 0.001 px across drew eight
// full-brightness stars and outshone everything nearby.
// It arrives through the vertex shader, which reads it from a uniform or, for
// the far-galaxy batch, from that galaxy's table entry.
flat in float vBaseT;
flat in float vPointDim;
#define uPointDim vPointDim
// Brightness of the whole star field (star points, haze, glowing gas) against
// planets, which are not drawn here. -3.6 stops = 2^-3.6 = 0.08246. FOUND BY EYE against a
// reference photograph of a sunlit planet in front of the Milky Way, with a
// temporary slider: it is a look decision, not a derived number.
//
// Everything used to be tuned to sit at the same brightness, so a sunlit planet
// and the galaxy behind it came out equally bright and no exposure could favour
// one over the other. Auto exposure only has something to choose between once
// they differ. Looking at stars alone therefore reads DARK until exposure rises
// to meet them; that is the intended behaviour, not a regression.
// Dust is multiplicative and needs no gain; bloom and spikes follow linearly.
// Uploaded per cloud from the Light & Exposure slider (default -3.6 stops), kept
// live so the ratio can be retuned once auto exposure is working.
uniform float uStarFieldGain;

in vec3  vColor;            // per-particle blackbody colour (from cloudVert)
in float vMag;              // per-particle magnitude 0..1
in float vDust;             // dust density at this particle (0 = not dusty)
uniform int   uGasSel;
uniform float uDustWeave;      // Filaments look (0 = each puff its own shape)
uniform float uDustTear;       // Torn Edges look
uniform vec2  uSoftAA;         // moving camera: x (vertex shader) least puff width; y = least half-width of a lane edge, in pixels
uniform float uFwScale;        // pixel size of this target against the full-size picture (0 or 1 = the same)
uniform float uPointSharp;     // Sharp Points look
flat in float vGasW;
flat in float vDustThin;
flat in float vDustEdge;
flat in vec3  vDustStr;
flat in vec3 vDustO;
flat in vec3 vDustU;
flat in vec3 vDustV;
uniform int uExplicit;     // this draw is real star objects (see cloudVert)
in float vDistGain;         // flux the core's size cap could not fit into area
in float vSeed;             // per-cloud seed → unique billowing FBM shape
in float vHot;
in float vRim;              // 1 = hot blue star
in float vSlabW;            // depth-slab cross-fade weight (1 = full)
in float vUnresGain;        // carries an unresolved star's core flux into its haze

// Lens frame from cloudVert (see lens_forward.glsl).
flat in vec4  vStreak;     // motion streak: direction, half length, core radius (buffer pixels); z = 0 = a plain sprite
flat in float vStreakSize;
flat in vec4  vPyrClip;    // glow pyramid: this lobe is kept to its own copy of the picture (z = 0: no limit)
flat in float vPyrSc;
// The bulge's glow over the dust was added to the scene a sprite at a time,
// and the scene holds 16-bit floats: over a bright middle the faint part of
// every sprite was under half a step of what was already there and was
// dropped, about half of all of it, while over a dark lane all of it stayed.
// That is part of the look. Drawn into the pyramid nothing is dropped, so
// each fragment drops here what the scene would have (1 = to the nearest
// step, 2 = down to a step).
uniform int       uSceneRound;
uniform sampler2D uSceneTex;
uniform vec4      uSceneRect;   // the view's part of that texture: origin, size (0..1)
uniform vec2      uPyrView;     // the light picture's size, pixels
uniform sampler2D uSceneDust;   // the dust picture still to be laid on the scene
uniform vec3      uSceneDustScale;   // its used part (0..1); z = 1 when there is one
flat in float vLfSrcRad;   // the source's UNLENSED half-size, screen space; 0 = not lensed
flat in vec2  vLfSrcS;     // where the source would sit WITHOUT the lens, screen space
flat in vec2  vLfCenterS;  // where this sprite is drawn, screen space
flat in float vLfHalfS;    // the drawn sprite's half-size, screen space
flat in vec3  vLfHoleN;    // owner hole's unit direction, view space
flat in vec3  vLfGeom;     // (delta, Dl, rs) of that hole
flat in vec2  vLfSinRange;
flat in float vLfBetaS;    // signed source angle at the sprite centre
uniform float uLfFy;       // uProj[1][1]; screen space is tan-space times this

#include "lens_forward.glsl"
#include "dust_spectrum.glsl"

// 2D value-noise FBM — carves each dust sprite into a wispy cloud (soft edges),
// so a big dust sprite is a sculpted cloud form, not a smooth disc.
float hash21(vec2 p) {
    p = fract(p * vec2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return fract(p.x * p.y);
}
float vnoise2(vec2 x) {
    vec2 i = floor(x), f = fract(x);
    f = f * f * (3.0 - 2.0 * f);
    float a = hash21(i), b = hash21(i + vec2(1,0));
    float c = hash21(i + vec2(0,1)), d = hash21(i + vec2(1,1));
    return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}
float fbm2(vec2 p) {   // 3 octaves — dust carving (down from 4; imperceptible, cheaper)
    float s = 0.0, a = 0.5;
    for (int i = 0; i < 3; i++) { s += a * vnoise2(p); p *= 2.03; a *= 0.5; }
    return s / 0.875;
}
// 3D value-noise FBM for the Filaments look: one pattern through the whole
// cloud, of which each dust sprite shows its own window (see cloudVert, pass 3).
float hash31(vec3 p) {
    p  = fract(p * 0.1031);
    p += dot(p, p.zyx + 31.32);
    return fract((p.x + p.y) * p.z);
}
float vnoise3(vec3 x) {
    vec3 i = floor(x), f = fract(x);
    f = f * f * (3.0 - 2.0 * f);
    return mix(mix(mix(hash31(i),               hash31(i + vec3(1,0,0)), f.x),
                   mix(hash31(i + vec3(0,1,0)), hash31(i + vec3(1,1,0)), f.x), f.y),
               mix(mix(hash31(i + vec3(0,0,1)), hash31(i + vec3(1,0,1)), f.x),
                   mix(hash31(i + vec3(0,1,1)), hash31(i + vec3(1,1,1)), f.x), f.y), f.z);
}
// The same noise from tables (renderedObject.cpp, bindNoiseTables): the
// corner values of a layer are worked out once into a 3D texture, and the
// filtered lookup between them, at a point moved along the same smooth step,
// is the mix the function above does by hand.
uniform int       uNoiseTex;     // 0 = work every layer out; 1 = tables; 2 = tables for the broad layers only
uniform sampler3D uNzD0, uNzD1, uNzD2, uNzG0, uNzG1, uNzP;
uniform vec4      uNzBox[5];     // each table's first corner (xyz) and how many corners a side (w)
float vnoiseT(sampler3D t, vec4 box, vec3 x) {
    vec3 i = floor(x), f = fract(x);
    vec3 r = i - box.xyz;
    if (any(lessThan(r, vec3(0.0))) || any(greaterThan(r, vec3(box.w - 2.0)))) return vnoise3(x);   // off the table
    f = f * f * (3.0 - 2.0 * f);
    return textureLod(t, (r + f + 0.5) / box.w, 0.0).r;
}
float vnoiseP(vec3 x) {          // a fine layer: the small table, repeating
    if (uNoiseTex != 1) return vnoise3(x);
    vec3 i = floor(x), f = fract(x);
    f = f * f * (3.0 - 2.0 * f);
    return textureLod(uNzP, (mod(i, 64.0) + f + 0.5) * (1.0 / 64.0), 0.0).r;
}
float fbm3w(vec3 p) {   // 4 octaves: broad lanes down to veins a sixth of a puff wide
    if (uNoiseTex != 0) {
        float s = 0.5 * vnoiseT(uNzD0, uNzBox[0], p);   p = p * 2.1 + 13.7;
        s += 0.25  * vnoiseT(uNzD1, uNzBox[1], p);      p = p * 2.1 + 13.7;
        s += 0.125 * vnoiseT(uNzD2, uNzBox[2], p);      p = p * 2.1 + 13.7;
        return (s + 0.0625 * vnoiseP(p)) / 0.9375;
    }
    float s = 0.0, a = 0.5;
    for (int i = 0; i < 4; i++) { s += a * vnoise3(p); p = p * 2.1 + 13.7; a *= 0.5; }
    return s / 0.9375;
}
float fbm3wGas(vec3 p) {   // the same four layers, where the gas reads them
    if (uNoiseTex != 0) {
        float s = 0.5 * vnoiseT(uNzG0, uNzBox[3], p);   p = p * 2.1 + 13.7;
        s += 0.25  * vnoiseT(uNzG1, uNzBox[4], p);      p = p * 2.1 + 13.7;
        s += 0.125 * vnoiseP(p);                        p = p * 2.1 + 13.7;
        return (s + 0.0625 * vnoiseP(p)) / 0.9375;
    }
    float s = 0.0, a = 0.5;
    for (int i = 0; i < 4; i++) { s += a * vnoise3(p); p = p * 2.1 + 13.7; a *= 0.5; }
    return s / 0.9375;
}
float fbm2_lite(vec2 p) {   // 2 octaves — soft gas, where fine detail doesn't read
    return (vnoise2(p) + 0.5 * vnoise2(p * 2.03)) / 1.5;
}

vec3 blackbody(float T) {
    T = clamp(T, 1000.0, 40000.0);
    float t = T / 100.0;
    float r, g, b;
    if (T <= 6600.0) r = 1.0;
    else r = clamp(1.2929362 * pow(t - 60.0, -0.1332047592), 0.0, 1.0);
    if (T <= 6600.0) g = clamp(0.39008157876 * log(t) - 0.63184144378, 0.0, 1.0);
    else g = clamp(1.1298908609 * pow(t - 60.0, -0.0755148492), 0.0, 1.0);
    if (T >= 6600.0) b = 1.0;
    else if (T <= 1900.0) b = 0.0;
    else b = clamp(0.54320678911 * log(t - 10.0) - 1.19625408914, 0.0, 1.0);
    return vec3(r, g, b);
}

// ── The lens, per pixel ─────────────────────────────────────────────────────
// The vertex shader placed this sprite where the source's IMAGE is. Here each
// pixel asks the opposite, and cheaply: given my image angle, where is my
// source? That direction of the map is EXPLICIT — beta = theta - alpha(b)*g —
// no iteration, one table fetch.
//
// This is what makes lensed material look like the same material rather than a
// smeared copy of it. The sprite's whole profile — the round envelope, and the
// FBM that carves a dust puff into a wisp — is evaluated in SOURCE space, so a
// dust lane near the hole stretches into a real arc with its internal structure
// stretched too, instead of a stretched disc with unstretched noise painted
// inside. It also means brightness and optical depth are simply carried across:
// a pixel shows exactly what its source point holds, which is conserved surface
// brightness, so bent dust is neither brighter nor darker than unbent dust.
//
// Returns the source-space equivalent of gl_PointCoord. Unlensed sprites take
// the first line and are bit-identical to the pre-lens renderer.
// How much of this fragment survives the footprint's edge. 1 everywhere except
// where a magnified arc runs off the square sprite that bounds it.
float gLfEdgeFade = 1.0;
// A long bent image is drawn as a strip along its arc, not as a point
// (cloudVert, uArcStage): where a pixel sits in the sprite's square then
// comes with the strip.
uniform int uArcStage;
noperspective in vec2 vPt;
#define PT_COORD ((uArcStage == 2) ? vPt : gl_PointCoord)
vec2 lfSourceCoord() {
    gLfEdgeFade = 1.0;
    if (vLfSrcRad <= 0.0) return PT_COORD;
    // This pixel's own view direction, reconstructed exactly from where it sits
    // in the sprite. No small-angle step anywhere below: the sprite that draws a
    // strongly magnified arc can be hundreds of pixels across, wider than the
    // photon ring itself, and every linearisation breaks at that size.
    // gl_PointCoord's origin is UPPER-LEFT: its t axis runs DOWN the sprite,
    // while screen space (NDC) y runs UP. Without this flip the footprint is
    // built mirrored top-to-bottom, so every arc curves the wrong way — an arch
    // over the hole is drawn as a hammock under it. A round sprite and a
    // symmetric ring both hide it completely, which is why the sphere test
    // passed and the disc did not.
    vec2  q     = PT_COORD * 2.0 - 1.0;
    q.y         = -q.y;
    vec2  fragS = vLfCenterS + q * vLfHalfS;
    vec3  d     = normalize(vec3(fragS / uLfFy, -1.0));
    vec3  n     = vLfHoleN;
    float c     = dot(d, n);                        // = cos(theta), free
    vec3  tv    = d - n * c;
    float st    = length(tv);                       // = sin(theta), free
    if (st < 1e-20) discard;                        // dead on the hole's axis
    if (c > 0.0 && (st < vLfSinRange.x || st > vLfSinRange.y)) discard;   // outside the arc this image can be (cloudVert)
    vec3  sdir; bool primary;
    if (!lfSourceDir(d, n, c, st, tv / st, vLfGeom.x, vLfGeom.y, vLfGeom.z, sdir, primary))
        discard;                                    // this pixel's ray is captured
    // ONE image per pixel. Which branch the pixel is on picks it, and a sprite
    // only ever draws its own, so the direct and secondary images tile the screen
    // without overlapping — which is what lets the multiplicative dust be drawn
    // twice and still never darken a pixel twice.
    if (primary != (vLfBetaS >= 0.0)) discard;
    if (sdir.z >= 0.0) discard;                     // source would be behind the camera
    vec2  srcS = (sdir.xy / -sdir.z) * uLfFy;
    vec2  pc   = (srcS - vLfSrcS) / vLfSrcRad;      // where in the sprite's own profile this is
    // Negated form so a NaN discards too: every comparison against NaN is false,
    // so `> 1.0` would let it through and the sprite would draw its whole square.
    if (!(dot(pc, pc) <= 1.0)) discard;             // outside the source disc
    // A square sprite cannot hold a long arc. Where the arc runs off the
    // footprint the profile is still strong at the boundary, and cutting it
    // there is what draws the hard-edged rectangles around the shadow. Fade the
    // last of the footprint instead. This costs nothing anywhere else: a sprite
    // whose profile has already run out by the boundary is multiplied by a fade
    // where it is aleady zero.
    gLfEdgeFade = smoothstep(1.0, 0.82, max(abs(q.x), abs(q.y)));
    pc.y = -pc.y;                                   // back into gl_PointCoord's orientation, so the
    return pc * 0.5 + 0.5;                          // profile and its FBM read the same way as unlensed
}

// ── Stellar luminosity range ────────────────────────────────────────────────
// Real stellar populations span four to six orders of magnitude. Ours spanned
// 12.7x (coreI = 0.30 + 3.5*vMag over vMag in [0,1)), which is the reason the
// renderer could not do a Milky Way band AND a JWST star cluster.
//
// Diffraction spikes are a SATURATION artefact: they appear on sources that
// overwhelm the sensor and grow with how far above saturation they are. With a
// 12.7x range there is no population sitting above a threshold while the rest
// sit below, so either every star spikes or none does. Widen the range and both
// looks fall out of ONE model at different exposures — a wide galaxy view
// saturates almost nothing, a nebula close-up saturates its O-stars.
//
// uStarLumPivot is solved on the CPU so the MEAN flux is identical at every
// spread (see Renderer::starLumPivot). Without it, widening the range would
// also change how bright every galaxy is, and this would be untunable.
float starLum(float pivot) {
    if (uStarLumSpread <= 0.0) return 1.0;
    return exp(uStarLumSpread * (vMag - pivot));
}

void main() {
    vec2 lfCoord = lfSourceCoord();
    // ── Dark-matter debug dots ──
    // Flat gray, round, faint. Only the debug view draws these (the pretty and
    // RT paths never emit DM), so no HDR/hash logic applies.
    if (uDMDraw != 0) {
        vec2 pc = lfCoord * 2.0 - 1.0;
        if (dot(pc, pc) > 1.0) discard;
        FragColor = vec4(0.32, 0.33, 0.40, 0.45);
        return;
    }
    // ── Realistic HDR path (Cinematic Performant) ──
    if (uRealistic != 0) {
        vec2  pc = lfCoord * 2.0 - 1.0; // [-1,1]
        float r2 = dot(pc, pc);
        if (vStreak.z > 0.0) {
            // A streak: the same core profile, measured from the nearest point of the line.
            vec2  p  = (PT_COORD * 2.0 - 1.0) * (0.5 * vStreakSize);
            p.y = -p.y;                                  // gl_PointCoord runs down, the screen runs up
            float al = max(abs(dot(p, vStreak.xy)) - vStreak.z, 0.0);
            float ac = dot(p, vec2(-vStreak.y, vStreak.x));
            r2 = (al * al + ac * ac) / (vStreak.w * vStreak.w);
        }
        if (r2 > 1.0) discard;

        if (uCloudPass == 3) {
            if (vDustStr.z > 1.0) {
                // A puff drawn out the way its stars were: full length, its
                // own width, and the same width all along (a rod with round
                // ends, not an ellipse): a row of ellipses has a scalloped
                // edge, a row of rods a straight one.
                float pa = max(abs(dot(pc, vDustStr.xy)) - (1.0 - 1.0 / vDustStr.z), 0.0);
                float pb = dot(pc, vec2(-vDustStr.y, vDustStr.x));
                r2 = (pa * pa + pb * pb) * vDustStr.z * vDustStr.z;
                if (r2 > 1.0) discard;
            }
            // Carve this sprite with FBM (seeded per sprite) into a wisp with a
            // soft edge — not a smooth disc. Many overlap into cloud volumes.
            float env  = smoothstep(1.0, 0.1, r2);             // round envelope
            // Low floor → the noise carves the shape (irregular wisp), not the
            // circle, so even an isolated puff never reads as a red disc.
            // With Filaments at full the result below replaces it outright.
            float dens = 0.0;
            if (uDustWeave < 1.0) {
                float n = fbm2(lfCoord * 3.8 + vSeed);    // per-sprite billow
                dens = smoothstep(0.34, 0.82, env * (0.18 + 0.95 * n));
            }
            float veil = 0.0;
            // Filaments: the puff is only a soft window, and what it shows is
            // the cloud's one shared pattern. Overlapping puffs add up to that
            // pattern times how much dust is there, so the round outlines go
            // and what is left is lanes with thin, see-through edges.
            if (uDustWeave > 0.0) {
                float pat  = fbm3w(vDustO + pc.x * vDustU + pc.y * vDustV);
                // A drawn-out puff ends where the shared pattern thins, not on
                // its own outline: neighbours read the same pattern, so the
                // edge of a lane is the pattern's and not a row of puff ends.
                if (vDustStr.z > 1.0)
                    r2 = min(r2 * (1.0 + 2.2 * clamp((vDustStr.z - 1.0) / 0.6, 0.0, 1.0) * max(0.62 - pat, 0.0)), 1.0);
                float win  = (1.0 - r2) * (1.0 - r2);
                // Veins: thin creases at a sixth of the lane scale, which only
                // show where the broad pattern is already near its edge.
                vec3  pv   = (vDustO + pc.x * vDustU + pc.y * vDustV) * 5.3 + 7.1;
                float vein = 1.0 - abs(2.0 * vnoiseP(pv) - 1.0);
                pat += 0.2 * (vein - 0.62);
                // A wide, gentle ramp: most of a lane is thin dust that only
                // warms what is behind it, and the dark part is its middle.
                // Thin Lanes: a narrower step, so a thread has a crisp edge.
                float rlo = mix(0.28, 0.44, vDustThin), rhi = mix(0.82, 0.70, vDustThin);
                // Torn Edges: fine detail breaks the edge up and the step
                // across it is narrow, so dust ends in a ragged line and not
                // a fade. Detail finer than a pixel is left out: it would
                // only shimmer.
                if (uDustTear > 0.0) {
                    float fw = length(fwidth(pv)) * 3.7 * (uFwScale > 0.0 ? uFwScale : 1.0);
                    // Each layer of detail only where it is kept: left out, it is
                    // times nothing, so not working it out changes no pixel.
                    float k1 = 1.0 - smoothstep(0.35, 0.9, fw), k2 = 1.0 - smoothstep(0.35, 0.9, fw * 2.24);
                    float hf = 0.0;
                    if (k1 > 0.0) hf  = (vnoiseP(pv * 3.7 + 2.3) - 0.5) * k1;
                    if (k2 > 0.0) hf += 0.5 * (vnoiseP(pv * 8.3 + 5.9) - 0.5) * k2;
                    pat += 0.46 * uDustTear * hf;
                    float mid = 0.5 * (rlo + rhi), hw = 0.5 * (rhi - rlo) * mix(1.0, 0.18, uDustTear);
                    rlo = mid - hw; rhi = mid + hw;
                }
                // A dust picture drawn smaller for a moving camera: the step
                // across a lane's edge is at least uSoftAA.y pixels each way.
                // Narrower, a pixel is in the lane or out of it by where its
                // centre falls, and the edge crawls as the camera moves.
                if (uSoftAA.y > 0.0) {
                    float am = 0.5 * (rlo + rhi), ah = max(0.5 * (rhi - rlo), uSoftAA.y * fwidth(pat));
                    rlo = am - ah; rhi = am + ah;
                }
                float ramp = smoothstep(rlo, rhi, pat);
                ramp = mix(ramp, ramp * ramp, 0.6);
                ramp = mix(ramp, 1.0, 0.25 * vDustEdge);
                float wove = win * ramp * 2.4 * (1.0 + 1.2 * vDustThin);   // half the width, so more depth in it
                veil = win * smoothstep(0.25, 0.60, pat);
                dens = mix(dens, wove, uDustWeave);
            }
            if (dens <= 0.001) discard;

            // Rim-light map mode: accumulate raw density (additive) instead of
            // extinction — feeds the screen-space edge-light pass in the tonemap.
            if (uDensityOnly != 0) {
                // R = density; G = density x world-lit factor. The tonemap's
                // G/R ratio tells each screen edge whether it faces the light
                // in 3D — rims stay put when the camera orbits.
                float d = vDust * dens;
                FragColor = vec4(d, d * vRim, d * uRimFade, 1.0) * gLfEdgeFade;
                return;
            }

            // Beer-Lambert extinction, drawn OVER the stars (GL_ZERO, GL_SRC_COLOR).
            // Thin dust warms the light so stars still show; where sprites pile up
            // in a lane the optical depth grows until the dust COVERS them.
            //
            // 3.5, not 1.5: at 1.5 a single maxed sprite still passed 22% of the
            // red, so one layer of dust could never block anything and darkness
            // only arrived by stacking — but dust sprites only exist where STARS
            // exist, so the pile-up was bounded by star density and a lane could
            // not go dark. uDustStrength (0-2) scales it as before.
            float t = vDust * dens * uDustStrength * uDustDepth;
            vec3 dExt  = dustExtTilt(uDustReddening);
            vec3 trans = max(exp(-t * dExt), dustFloorT(uDustDarkest, uDustReddening));
            // The veil: most dust in a galaxy is too thin to darken anything
            // and only takes the blue out of what is behind it. It reaches
            // a little beyond the dark part of a lane, as a brown stain.
            if (uDustWeave > 0.0 && veil > 0.0)
                trans *= exp(-veil * vDust * uDustStrength * 0.5 * uDustWeave * (dExt - vec3(1.0)));
            FragColor = vec4(mix(vec3(1.0), trans, vSlabW * gLfEdgeFade), 1.0);   // slab weight fades the extinction
            return;
        }

        if (uCloudPass == 4) {
            // Glowing gas (emission nebula) near hot young stars: FBM-carved
            // filaments, additive. H-alpha pink/red with a cooler blue hint from
            // the ionising star — brightest where hot stars cluster.
            float env  = smoothstep(1.0, 0.05, r2);
            // The pattern below is at most 1, so out here nothing it holds
            // could lift this pixel over the step: none of it is worked out.
            if (env * 1.12 < 0.2999) discard;
            float n    = (uDustWeave < 1.0) ? fbm2_lite(lfCoord * 3.0 + vSeed) : 0.0;
            // Filaments: carved from the cloud's shared pattern, as the dust
            // is, so gas sprites side by side join into one ragged patch.
            if (uDustWeave > 0.0)
                n = mix(n, fbm3wGas((vDustO + pc.x * vDustU + pc.y * vDustV) * 1.6 + 31.0), uDustWeave);
            float dens = smoothstep(0.30, 0.90, env * (0.22 + 0.9 * n));
            if (dens <= 0.001) discard;
            vec3 gasCol = mix(vec3(1.0, 0.30, 0.45), vec3(0.45, 0.6, 1.0), 0.25 * vHot);
            float armGas = vGasW;
            FragColor = vec4(gasCol * dens * armGas * uGasStrength * 0.02 * uPointDim * uStarFieldGain * vSlabW * gLfEdgeFade, 1.0);
            return;
        }

        vec3 c;
        if (uCloudPass == 1) {
            // Softer, anti-aliased core: smooth Gaussian + a smoothstep edge fade.
            float core  = exp(-r2 * 3.5);
            // Sharp Points: a hard centre with a faint skirt, not a soft dot.
            if (uPointSharp > 0.0 && uExplicit == 0) {
                float sp = 1.0 / (1.0 + 9.0 * r2);
                core = mix(core, sp * sp, uPointSharp);
            }
            float edge  = smoothstep(1.0, 0.5, r2);
            // A real star (uExplicit) grows with how bright it looks. Left on
            // the profile above, a large one clips to white right out to its
            // edge and reads as a ball. So its bright core grows only as the
            // root of the sprite's size, and the rest of the sprite is a glow.
            if (uExplicit != 0) {
                float rad = 0.5 * vSeed;
                if (rad > 1.3) core = exp(-r2 * 3.5 * rad / 1.3) + 0.10 * core;
            }
            // A catalogue star field needs a REAL dynamic range: a handful of
            // bright stars over a vast faint majority. The 0.30 floor below is
            // right for a procedural galaxy (where every drawn point should
            // read) but made all 8M catalogue stars equally bright, so raising
            // the budget just whited out the screen instead of adding depth.
            float coreI = (uStarfield == 1) ? (0.015 + 4.0 * vMag * vMag)
                                            : (0.30  + 3.5 * vMag);
            c = vColor * core * edge * coreI * starLum(uStarLumPivotC) * uPointDim * vDistGain * uStarFieldGain;
        } else {
            // Unresolved-star haze: wide dim lobe, brightness from uUnresolvedStrength.
            // Thousands overlap → density-driven volumetric glow the dust carves into.
            // The lobe falls to nothing AT its rim. Cut off where exp(-1.4) still
            // leaves a quarter of its peak, every lobe was a disc with an edge,
            // and where lobes are few (the rim of a galaxy seen edge on) the
            // glow ended in a row of round bumps. Raised by 1.3906 so the light
            // of a lobe is what it was (1.69063 over the unit disc, the number
            // vUnresGain is worked out from).
            if (vPyrClip.z > 0.0 && (any(lessThan(gl_FragCoord.xy, vPyrClip.xy)) || any(greaterThan(gl_FragCoord.xy, vPyrClip.zw)))) discard;
            if (vDustStr.z > 1.0) {   // a lobe spread in a flat cloud's plane: its width, and thin across the plane
                float pa = dot(pc, vDustStr.xy) * vDustStr.z, pb = dot(pc, vec2(-vDustStr.y, vDustStr.x));
                r2 = pa * pa + pb * pb;
                if (r2 > 1.0) discard;
            }
            float halo = (exp(-r2 * 1.4) - 0.246597) * 1.845769;
            // vUnresGain is 1 for a star that also draws a core, and >1 for one
            // the resolve cut skipped — so raising the cut TRADES sparkle for a
            // smooth sheet at constant total light, instead of just dimming.
            // starLum() applies here TOO: a star bright enough to blaze should
            // have a bright halo. It also cancels out of vUnresGain's core/haze
            // ratio, so the energy transfer stays exact at any spread.
            c = vColor * halo * uUnresolvedStrength * 0.008 * uPointDim * vUnresGain * starLum(uStarLumPivotH) * uStarFieldGain;
        }
        c *= vSlabW * gLfEdgeFade;   // slab weight fades the star/haze light
        if (uSceneRound != 0 && uCloudPass == 0) {
            vec2 uv  = (gl_FragCoord.xy - vPyrClip.xy) * vPyrSc / uPyrView;
            vec3 V   = textureLod(uSceneTex, uSceneRect.xy + clamp(uv, 0.0, 1.0) * uSceneRect.zw, 0.0).rgb;
            if (uSceneDustScale.z > 0.0) V *= textureLod(uSceneDust, clamp(uv, 0.0, 1.0) * uSceneDustScale.xy, 0.0).rgb;
            vec3 ulp = exp2(max(floor(log2(max(V, vec3(1e-30)))), vec3(-14.0)) - 10.0);
            c = floor(c / ulp + (uSceneRound == 1 ? 0.5 : 0.0)) * ulp;
        }
        FragColor = vec4(c, 1.0);
        return;
    }

    vec3 col;
    if (vBaseT > 100.0)
        col = blackbody(vBaseT);
    else
        col = vec3(0.75, 0.68, 0.55); // warm dusty grey fallback

    if (uRenderMode == 1) {
        // Nebula mode: soft circular glow with alpha falloff
        vec2 pc = lfCoord * 2.0 - 1.0; // [-1, 1]
        float d = dot(pc, pc);
        if (d > 1.0) discard;
        float alpha = exp(-d * 3.0) * 0.6;
        FragColor = vec4(col, alpha);
    } else {
        // Point mode: solid opaque pixel
        FragColor = vec4(col, 1.0);
    }
}
