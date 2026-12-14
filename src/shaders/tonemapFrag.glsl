#version 460 core
in vec2 vUV;
out vec4 FragColor;

uniform sampler2D uScene;        // HDR raytracer output
uniform sampler2D uBloom;        // blurred bright pass
uniform sampler2D uSpike;        // diffraction-spike streaks
uniform sampler2D uDustDens;     // screen-space dust density (sharp: wisp texture)
uniform sampler2D uSolidDepth;   // the scene's depth (reversed: 0 = nothing drawn there)
uniform float     uSolidOn;
uniform int       uHoleCount;    // black holes' shadows: the depth rule is not used inside them
uniform vec4      uHoleDiscs[4];
uniform sampler2D uLandCover;    // the ground under a landed camera: alpha over 0.5 = ground or water
uniform float     uLandCoverOn;  // 0 = none, else how solid that ground is drawn
uniform sampler2D uLandSky;      // the sky over that ground: alpha = how much of space its air hides (all of it by day)
uniform float     uLandSkyOn;
uniform vec4      uDensK;        // the part of uDustDens in use: xy = its share of the texture, zw = the last texel centre in it
uniform float     uEdgeLight;    // thin rim-light strength (0 = off)
uniform vec3      uEdgeVol;      // x > 0: dust is lit as a body, not only along its outline; y = how far the light is followed (texels), z = how fast it dies inside the dust
uniform vec2      uTexelD;       // texel of the density/bloom maps
uniform int       uOccCount;     // solid-body screen discs (planets + atmo)
uniform vec4      uOccDiscs[8];  // (px, py, radius_px, used) — glow suppressed inside
uniform vec2      uSceneSize;    // render-target pixels (disc math)
uniform float     uExposure;     // manual exposure: the look of a frame of stars
// ── Auto exposure ──
// The exposure itself is computed once per frame by aeExposureFrag from an exact
// meter (overall light AND the brightest region of a minimum size) and stored in
// a 1x1 texture, so this pass and the spike pass read the same number. The whole
// image is multiplied by it; the sky is dimmed at its source (ClearSceneTarget).
uniform int       uAutoExposure; // 0 = manual only (original path), 1 = metered
uniform sampler2D uAeExposure;   // 1x1 R32F: this frame's exposure
uniform float     uBloomStrength;
uniform float     uSpikeStrength; // 0 = spikes off
// ── Post Processing: what a real camera adds. All 0 = off, and then every
// line below is the identity. ──
uniform float     uGrain;        // sensor noise
uniform float     uSkyGlow;      // warm gradient toward the bottom of the frame
uniform float     uVignette;     // darker corners
uniform float     uAberration;   // colour fringing toward the edges
uniform float     uEdgeSoft;     // points smear outward toward the edges
uniform float     uShadow;       // dim light is brought up
uniform float     uColour;       // weak colours strengthened
uniform float     uContrast;     // darks darker, brights brighter
uniform float     uClip;         // the brightest light burns out to white
uniform float     uPointSoft;    // a point bleeds into the pixels beside it
uniform float     uFloor;        // black sky sits above zero
uniform float     uGrainSeed;    // changes every frame

float ppHash(vec3 p) {
  p  = fract(p * 0.1031);
  p += dot(p, p.zyx + 31.32);
  return fract((p.x + p.y) * p.z);
}
// The light of the frame is read at many points for every pixel (fringing,
// edge softness, point softness), and each read used to be three lookups:
// scene, bloom, spikes. They are added up once into one texture first
// (Renderer::RunPostProcess), so a read is one lookup, or two when the
// spikes are kept apart (uCombined 1).
uniform sampler2D uLight;
uniform int       uCombined;     // 0 = three lookups, as before; 1 = scene + bloom in uLight; 2 = spikes in it too
vec3 ppLight(vec2 uv) {
  if (uCombined == 2) return texture(uLight, uv).rgb;
  if (uCombined == 1) {
    vec3 lc = texture(uLight, uv).rgb;
    if (uSpikeStrength > 0.0) lc += texture(uSpike, uv).rgb * uSpikeStrength;
    return lc;
  }
  vec3 l = texture(uScene, uv).rgb + texture(uBloom, uv).rgb * uBloomStrength;
  if (uSpikeStrength > 0.0) l += texture(uSpike, uv).rgb * uSpikeStrength;
  return l;
}

// The dust map at a place in the view. It is drawn into a corner of its
// texture while the camera moves; with the whole texture in use this is the
// plain lookup, edge clamp included.
vec4 densAt(vec2 uv) { return texture(uDustDens, min(clamp(uv, 0.0, 1.0) * uDensK.xy, uDensK.zw)); }

// ACES filmic tonemap (Narkowicz fit): filmic S-curve, bright cores roll to white.
vec3 aces(vec3 x) {
  const float a = 2.51, b = 0.03, c = 2.43, d = 0.59, e = 0.14;
  return clamp((x * (a * x + b)) / (x * (c * x + d) + e), 0.0, 1.0);
}

// The frame's light as it leaves the lens, with the edge light on the dust:
// everything up to the exposure. Its parts are sums of lookups in pictures of
// the scene's size or smaller, so when the view is larger than the scene it
// is worked out once at the scene's size (uStage 1) and read back (uStage 2).
uniform int uStage;              // 0 = one pass; 1 = this half alone, written out; 2 = the rest, reading it from uLight
vec3 lensLight(float pr) {
  vec3 bloom = texture(uBloom, vUV).rgb;
  // ── Screen-space rim-lit dust ─────────────────────────────────────────────
  // Real nebulae glow at their edges where nearby stars light them. Cheap 2D
  // version: the dust-density map's gradient marks cloud EDGES (and acts as a
  // pseudo-normal), the blurred bloom IS the aggregated starlight field, and
  // its gradient points toward the light. Edge facing light × starlight there
  // = the JWST "lit pillar edge" — no per-star loops, a handful of taps.
  // Scale-stable starlight: Reinhard-normalized bloom. Keeps WHERE the light
  // is (locality/direction) but cancels the per-pixel brightness falloff that
  // made the whole lit-dust effect dim on approach — extinction is a ratio
  // and survives proximity, so the light must too or the 3D read collapses.
  vec3 slight = bloom / (0.30 + dot(bloom, vec3(0.333)));

  vec3 rim = vec3(0.0);
  if (uEdgeLight > 0.0 && uEdgeVol.x > 0.0) {
    // Dust lit as a BODY. The outline version below draws a thin line where
    // an edge faces the light. A lit cloud is bright on the side the light
    // comes from and shades off into itself, and a clump behind another (as
    // the light goes) stays dark. So: which way the light lies is taken from
    // the starlight over a wide step, so every clump in a region is lit from
    // the same side; the dust between this pixel and the light is added up
    // along that way in the dust map (four taps, all in the picture's plane);
    // and the light that is left falls on the dust that is here. Red gets
    // further in than blue, so the lit side warms as it deepens.
    vec3  dc   = densAt(vUV).rgb;
    float dens = 1.0 - exp(-dc.r * 0.6);
    if (dens > 0.002 && dc.b > 0.0) {
      vec2  wt    = uTexelD * 6.0;
      float lum_l = dot(texture(uBloom, vUV - vec2(wt.x, 0.0)).rgb, vec3(0.333));
      float lum_r = dot(texture(uBloom, vUV + vec2(wt.x, 0.0)).rgb, vec3(0.333));
      float lum_b = dot(texture(uBloom, vUV - vec2(0.0, wt.y)).rgb, vec3(0.333));
      float lum_t = dot(texture(uBloom, vUV + vec2(0.0, wt.y)).rgb, vec3(0.333));
      vec2  gradL = vec2(lum_r - lum_l, lum_t - lum_b);   // points toward the light
      float gl    = length(gradL);
      float wdir  = smoothstep(0.04, 0.30, gl / (0.25 * (lum_l + lum_r + lum_b + lum_t) + 1e-6));
      const vec3 ext = vec3(0.75, 1.0, 1.35);
      // Light from all round (no side is brighter): only thin dust glows.
      vec3 sh = exp(-2.5 * dens * ext);
      // Every distance here is in pixels, and a cloud that is small in the
      // view has lanes a few pixels wide: the lit side then covered the
      // whole lane and filled it with light. Each cloud says how large it is
      // against the size this is right at (B over R of the dust map). A
      // smaller one has the light followed that much less far, so the lit
      // side keeps its share of the lane, and it fades, gone at a quarter of
      // that size.
      float sizeK = clamp(dc.b / max(dc.r, 1e-4), 0.0, 1.0);
      if (wdir > 0.0) {
        vec2  st = gradL / gl * uTexelD * uEdgeVol.y * sizeK;
        float t  = 0.15 * (1.0 - exp(-densAt(vUV + st *  2.0).r * 0.6))
                 + 0.20 * (1.0 - exp(-densAt(vUV + st *  5.0).r * 0.6))
                 + 0.28 * (1.0 - exp(-densAt(vUV + st * 10.0).r * 0.6))
                 + 0.37 * (1.0 - exp(-densAt(vUV + st * 18.0).r * 0.6));
        sh = mix(sh, exp(-uEdgeVol.z * t * ext), wdir);
      }
      float worldLit = clamp(dc.g / max(dc.r, 1e-4), 0.0, 1.0);
      // The shadow above already says which side is lit, so the baked
      // surface term (near zero for most dust) only shades it, and does not
      // gate it as it does the outline: gated, the lit side was a quarter of
      // the outline's strength and could not be seen.
      rim = slight * dens * sh * (0.45 + 0.55 * worldLit) * uEdgeLight * 1.6 * vec3(1.0, 0.86, 0.72);
      rim *= smoothstep(0.25, 1.0, sizeK);
    }
  } else if (uEdgeLight > 0.0) {
    // Overlapping sprites SUM in the density map (values 0..20+); compress to
    // 0..1 so edges/shell work on optical thickness, not raw sprite count.
    // Multi-scale gradient: up close a cloud edge widens over many texels and
    // a 1-texel difference starves — sample at 1x and 3x steps and keep the
    // stronger, so rims survive approach instead of fading out.
    float dl = 1.0 - exp(-densAt(vUV - vec2(uTexelD.x, 0.0)).r * 0.6);
    float dr = 1.0 - exp(-densAt(vUV + vec2(uTexelD.x, 0.0)).r * 0.6);
    float db = 1.0 - exp(-densAt(vUV - vec2(0.0, uTexelD.y)).r * 0.6);
    float dt = 1.0 - exp(-densAt(vUV + vec2(0.0, uTexelD.y)).r * 0.6);
    vec2  grad1 = vec2(dr - dl, dt - db);
    float dl3 = 1.0 - exp(-densAt(vUV - vec2(uTexelD.x * 3.0, 0.0)).r * 0.6);
    float dr3 = 1.0 - exp(-densAt(vUV + vec2(uTexelD.x * 3.0, 0.0)).r * 0.6);
    float db3 = 1.0 - exp(-densAt(vUV - vec2(0.0, uTexelD.y * 3.0)).r * 0.6);
    float dt3 = 1.0 - exp(-densAt(vUV + vec2(0.0, uTexelD.y * 3.0)).r * 0.6);
    vec2  grad3 = vec2(dr3 - dl3, dt3 - db3) * 0.5;
    vec2  gradD = (dot(grad1, grad1) >= dot(grad3, grad3)) ? grad1 : grad3;  // points INTO the cloud
    float edge  = length(gradD);
    if (edge > 1e-4) {
      float lum_l = dot(texture(uBloom, vUV - vec2(uTexelD.x, 0.0)).rgb, vec3(0.333));
      float lum_r = dot(texture(uBloom, vUV + vec2(uTexelD.x, 0.0)).rgb, vec3(0.333));
      float lum_b = dot(texture(uBloom, vUV - vec2(0.0, uTexelD.y)).rgb, vec3(0.333));
      float lum_t = dot(texture(uBloom, vUV + vec2(0.0, uTexelD.y)).rgb, vec3(0.333));
      vec2 gradL = vec2(lum_r - lum_l, lum_t - lum_b);   // points toward the light
      float gl2  = dot(gradL, gradL);
      if (gl2 > 1e-10) {
        // Outward edge normal = -gradD; lit when it faces the light direction.
        float facing = max(dot(normalize(-gradD), normalize(gradL)), 0.0);
        vec2  dc     = densAt(vUV).rg;
        // 3D correctness: G/R = average world-lit factor of the dust here
        // (precomputed per particle from the density-grid normal vs the light
        // direction). Kills rims on faces pointing AWAY from the light, no
        // matter the camera angle.
        float worldLit = clamp(dc.g / max(dc.r, 1e-4), 0.0, 1.0);
        float dens   = 1.0 - exp(-dc.r * 0.6);
        // Silhouette shell: rim lives on the edge band, not deep interiors.
        float shell  = smoothstep(0.03, 0.15, dens) * (1.0 - smoothstep(0.75, 0.98, dens));
        rim = slight * (facing * facing) * min(edge * 8.0, 1.0) * shell
              * (0.15 + 0.85 * worldLit)
              * uEdgeLight * vec3(1.0, 0.86, 0.72);
      }
    }
  }

  // No dust glow on top of solid bodies: fade the whole rim/fringe term
  // out inside each planet disc (padded to its atmosphere shell).
  for (int oi = 0; oi < uOccCount; oi++) {
    if (uOccDiscs[oi].w < 0.5) continue;
    float dpx = distance(vUV * uSceneSize, uOccDiscs[oi].xy);
    rim *= smoothstep(uOccDiscs[oi].z * 0.92, uOccDiscs[oi].z * 1.18, dpx);
  }

  // The discs are a guess at where a body is. The scene's depth says it to
  // the pixel: anything solid drawn here is in front of the glow.
  if (uSolidOn > 0.5 && texture(uSolidDepth, vUV).r > 0.0) {
    bool inHole = false;
    for (int hi = 0; hi < uHoleCount; hi++)
      if (distance(vUV * uSceneSize, uHoleDiscs[hi].xy) < uHoleDiscs[hi].z) inHole = true;
    if (!inHole) rim = vec3(0.0);
  }
  // Nor on the ground you stand on: it is in front of all of it.
  // Nor through its sky by day, which hides the stars and the dust themselves.
  if (uLandCoverOn > 0.0) {
    float hid = step(0.5, texture(uLandCover, vUV).a);
    if (uLandSkyOn > 0.5) hid = max(hid, clamp(texture(uLandSky, vUV).a, 0.0, 1.0));
    rim *= 1.0 - uLandCoverOn * hid;
  }

  vec3  light;
  if (uCombined != 0) light = ppLight(vUV);
  else {
    vec3 hdr   = texture(uScene, vUV).rgb;
    vec3 spike = (uSpikeStrength > 0.0) ? texture(uSpike, vUV).rgb : vec3(0.0);
    light = hdr + bloom * uBloomStrength + spike * uSpikeStrength;
  }
  if (uAberration > 0.0) {
    // Red lands a little further out than green, blue a little nearer.
    vec2 off = (vUV - 0.5) * (pr * pr) * 0.012 * uAberration;
    light = vec3(ppLight(vUV - off).r, light.g, ppLight(vUV + off).b);
  }
  if (uEdgeSoft > 0.0) {
    // Coma: toward the edges a point is drawn out along the radius, more on
    // its outer side than its inner one.
    vec2 st = (vUV - 0.5) * (pr * pr) * 0.0022 * uEdgeSoft;
    light = (light * 2.0 + ppLight(vUV - st) * 1.5 + ppLight(vUV - 2.0 * st)
             + ppLight(vUV - 3.0 * st) * 0.5 + ppLight(vUV + st)) / 6.0;
  }
  if (uPointSoft > 0.0) {
    // What optics do to a point: most of its light stays put, some lands on
    // the pixels beside it. Total light is unchanged.
    vec2 tx = 1.0 / max(uSceneSize, vec2(1.0));
    vec3 nb = ppLight(vUV + vec2(tx.x, 0.0)) + ppLight(vUV - vec2(tx.x, 0.0))
            + ppLight(vUV + vec2(0.0, tx.y)) + ppLight(vUV - vec2(0.0, tx.y));
    light = mix(light, light * 0.44 + nb * 0.14, uPointSoft);
  }
  return light + rim;
}

void main() {
  // Distance from the frame centre, 1 at the corners.
  vec2  pc = (vUV - 0.5) * 2.0;
  float pr = length(pc) * 0.70710678;
  if (uStage == 1) { FragColor = vec4(lensLight(pr), 1.0); return; }
  float exposure = (uAutoExposure == 0) ? uExposure
                                        : texelFetch(uAeExposure, ivec2(0), 0).r;   // same value for every pixel
  vec3 lit;
  if (uStage == 2) lit = texture(uLight, vUV).rgb;
  else             lit = lensLight(pr);
  vec3 c = lit * exposure;
  if (uVignette > 0.0) {
    float f = 1.0 / (1.0 + pr * pr);
    c *= mix(1.0, f * f, uVignette);
  }
  if (uShadow > 0.0) {
    // A gain that is largest on the dimmest light and gone by the midtones.
    // It multiplies, so sky with nothing in it stays where it was.
    float sl = dot(c, vec3(0.299, 0.587, 0.114));
    c *= 1.0 + 3.0 * uShadow * 0.08 / (sl + 0.08);
  }
  if (uSkyGlow > 0.0) {
    float g = 0.2 + 0.8 * (1.0 - vUV.y) * (1.0 - vUV.y);
    c += vec3(1.0, 0.78, 0.55) * (0.03 * uSkyGlow * g);
  }
  if (uClip > 0.0) {
    // A sensor has little room above its midtones: light well over them
    // fills every channel and reads as white, whatever its colour was.
    float m = max(c.r, max(c.g, c.b));
    c *= 1.0 + 6.0 * uClip * smoothstep(0.5, 2.5, m);
  }
  c = aces(c);
  if (uContrast > 0.0) {
    // A curve through a fixed dark-grey point: below it tones sink, above
    // it they rise, and black and white stay where they are.
    const float p = 0.25;
    float g  = 1.0 + 0.6 * uContrast;
    // Each channel is on one side of the point: only that side's power is
    // worked out (three, where both sides for every channel was six).
    vec3  up = step(vec3(p), c);
    vec3  y  = pow(mix(c / p, (1.0 - c) / (1.0 - p), up), vec3(g));
    c = mix(p * y, 1.0 - (1.0 - p) * y, up);
  }
  if (uColour > 0.0) {
    float cl = dot(c, vec3(0.299, 0.587, 0.114));
    float cs = max(c.r, max(c.g, c.b)) - min(c.r, min(c.g, c.b));
    c = clamp(cl + (c - cl) * (1.0 + 1.6 * uColour * (1.0 - cs)), 0.0, 1.0);
  }
  if (uFloor > 0.0) c += uFloor * vec3(0.020, 0.024, 0.031) * (1.0 - c);
  if (uGrain > 0.0) {
    // Read noise on black plus shot noise that grows with the root of the light.
    vec3 px = vec3(gl_FragCoord.xy, uGrainSeed);
    float n  = ppHash(px) + ppHash(px + 17.7) - 1.0;
    vec3  nc = vec3(ppHash(px + 3.1), ppHash(px + 5.3), ppHash(px + 7.9)) - 0.5;
    float lum = dot(c, vec3(0.299, 0.587, 0.114));
    // A colour sensor's noise is per channel, and red and blue carry more of
    // it than green: with Sensor Floor the speckle is coloured, not grey.
    float cf = min(uFloor, 1.0);
    vec3  ns = n * (1.0 - 0.7 * cf) + nc * mix(vec3(0.35), vec3(2.6, 1.1, 2.6), cf);
    c = clamp(c + ns * uGrain * (0.02 + 0.06 * sqrt(lum)), 0.0, 1.0);
  }
  FragColor = vec4(c, 1.0);
}
