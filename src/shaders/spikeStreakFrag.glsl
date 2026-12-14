#version 460 core
in vec2 vUV;
out vec4 FragColor;

// One directional streak pass of the à-trous ladder (see RunPostProcess).
// A spike is built in three passes along the same direction with strides 1,
// K, K^2: K taps at stride 1 cover K texels with no gaps, the next pass at
// stride K covers K^2 using that, the third K^3 — every texel along the spike
// is reached exactly once, so the streak is continuous at ANY resolution. The
// old single gather used 18 fixed taps over a length that grows with the
// buffer, so at 1080p the taps sat 4 texels apart and at 4K 8: a 1-2 texel
// star stamped every few texels — the "dotted" spikes. The exponential decay
// composes exactly across the passes: exp(-a(D1+D2+D3)) = product.
uniform sampler2D uTexture;   // previous pass (or the isolated point sources)
uniform vec2  uTexel;         // 1 / texture size
uniform vec2  uDir;           // unit direction of the streak (texel space)
uniform float uStride;        // tap spacing in texels for THIS pass
uniform int   uTaps;          // K
uniform float uDecayPerTexel; // brightness falloff per texel along the spike
uniform float uLength;        // total spike reach in texels (for the chroma ramp)
uniform float uChroma;        // chromatic tint toward the tips (0 = white)
// Post Processing -> Spike Variation. A real lens does not draw the same cross
// everywhere: toward the edges of the frame the spikes turn a little and the
// ones lying across the radius come out shorter. 0 = the same cross everywhere.
uniform float uEdgeVary;
// What each tap counts for: its falloff with distance and its tint toward the
// tip. They are the same for every pixel of a pass, so they are worked out
// once on the CPU (RunPostProcess) and not at every tap of every pixel.
uniform vec3  uTapW[16];

const float TWO_PI = 6.28318530718;

void main() {
  vec3 acc = vec3(0.0);
  vec2  dir   = uDir;
  float reach = 1.0;
  if (uEdgeVary > 0.0) {
    vec2  pc  = (vUV - 0.5) * 2.0;
    float r2  = dot(pc, pc) * 0.5;                  // 1 at the corners
    float a   = uEdgeVary * 0.30 * pc.x * pc.y;     // opposite turns in neighbouring quadrants
    dir       = vec2(dir.x * cos(a) - dir.y * sin(a), dir.x * sin(a) + dir.y * cos(a));
    vec2  rad = (r2 > 1e-6) ? normalize(pc) : vec2(1.0, 0.0);
    float across = 1.0 - abs(dot(normalize(dir), rad));
    reach     = 1.0 - 0.55 * uEdgeVary * r2 * across;
  }
  // Tap i lies i strides along the spike (same sense as the old gather).
  // Chromatic tips: a subtle spectral shift growing toward the far end. Each
  // pass tints by its own share of the distance; the product over the three
  // passes approximates the tint at the total distance (uTapW).
  vec2 stepUV = dir * uTexel * (uStride * reach);
  for (int i = 0; i < 16; i++) {
    if (i >= uTaps) break;
    acc += texture(uTexture, vUV + stepUV * float(i)).rgb * uTapW[i];
  }
  FragColor = vec4(acc, 1.0);
}
