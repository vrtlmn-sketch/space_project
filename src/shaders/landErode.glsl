#version 460 core
// ─── Droplet erosion, one step for every droplet ────────────────────────────
// Each droplet runs downhill, picks up ground while it is fast and under its
// carrying capacity, and drops it when it slows. Every droplet advances ONE
// step per dispatch and writes its changes to an integer buffer with atomic
// adds; the height map itself is only changed between dispatches (landGenFrag
// mode 2). Running whole lifetimes in parallel races on the height map and
// gives a different terrain every run.
//
// Heights are handled in TEXEL units (metres / spacing), so one set of
// constants behaves the same at every level of the site.
layout (local_size_x = 256) in;

struct Drop { vec2 pos; vec2 dir; float speed; float water; float sed; float alive; };
layout (std430, binding = 0) buffer Drops { Drop drops[]; };
layout (binding = 0, r32i) uniform iimage2D uDelta;    // height change, 1/65536 texel
layout (binding = 1, r32i) uniform iimage2D uFlow;     // water that passed, 1/65536

uniform sampler2D uH;
uniform float uSpacing;
uniform int   uInit;        // 1 = (re)spawn every droplet
uniform int   uRound;
uniform float uSeedE;
uniform vec4  uP;           // inertia, capacity, erode rate, deposit rate
uniform vec4  uQ;           // evaporation, gravity, min capacity, max slope used

float h11(float n) { return fract(sin(n * 127.1 + uSeedE) * 43758.5453); }
vec2  h21(float n) { return vec2(h11(n), h11(n + 57.31)); }

float H(ivec2 p) {
  ivec2 mx = textureSize(uH, 0) - 1;
  return texelFetch(uH, clamp(p, ivec2(0), mx), 0).r / uSpacing;
}
// Height and gradient at a point, bilinear between the four cells round it.
vec3 sampleHG(vec2 pos) {
  ivec2 c = ivec2(floor(pos));
  vec2  f = pos - vec2(c);
  float a = H(c), b = H(c + ivec2(1, 0)), d = H(c + ivec2(0, 1)), e = H(c + ivec2(1, 1));
  vec2  g = vec2(mix(b - a, e - d, f.y), mix(d - a, e - b, f.x));
  return vec3(mix(mix(a, b, f.x), mix(d, e, f.x), f.y), g);
}
void add(ivec2 p, float v) {
  ivec2 sz = imageSize(uDelta);
  if (p.x < 0 || p.y < 0 || p.x >= sz.x || p.y >= sz.y) return;
  imageAtomicAdd(uDelta, p, int(v * 65536.0));
}

void main() {
  uint id = gl_GlobalInvocationID.x;
  if (id >= uint(drops.length())) return;
  vec2 sz = vec2(textureSize(uH, 0));
  if (uInit == 1) {
    Drop n;
    n.pos = h21(float(id) + float(uRound) * 7919.0) * (sz - 3.0) + 1.0;
    n.dir = vec2(0.0); n.speed = 1.0; n.water = 1.0; n.sed = 0.0; n.alive = 1.0;
    drops[id] = n;
    return;
  }
  Drop d = drops[id];
  if (d.alive < 0.5) return;

  vec3  hg = sampleHG(d.pos);
  vec2  g  = hg.yz;
  float gl = length(g);
  if (gl > uQ.w) g *= uQ.w / gl;                 // a cliff is not infinitely fast
  d.dir = d.dir * uP.x - g * (1.0 - uP.x);
  float dl = length(d.dir);
  if (dl < 1e-5) { d.alive = 0.0; drops[id] = d; return; }   // a pit: stop here
  d.dir /= dl;
  vec2 np = d.pos + d.dir;
  if (np.x < 1.0 || np.y < 1.0 || np.x > sz.x - 2.0 || np.y > sz.y - 2.0) {
    d.alive = 0.0; drops[id] = d; return;
  }
  float dh = sampleHG(np).x - hg.x;              // negative = downhill
  dh = clamp(dh, -uQ.w, uQ.w);
  float cap = max(-dh * d.speed * d.water * uP.y, uQ.z);

  ivec2 c = ivec2(floor(d.pos));
  vec2  f = d.pos - vec2(c);
  if (d.sed > cap || dh > 0.0) {
    // Going uphill fills the hole behind; otherwise drop part of the surplus.
    float amt = (dh > 0.0) ? min(dh, d.sed) : (d.sed - cap) * uP.w;
    d.sed -= amt;
    add(c,               amt * (1.0 - f.x) * (1.0 - f.y));
    add(c + ivec2(1, 0), amt * f.x * (1.0 - f.y));
    add(c + ivec2(0, 1), amt * (1.0 - f.x) * f.y);
    add(c + ivec2(1, 1), amt * f.x * f.y);
  } else {
    // Take ground from a small disc, never more than the drop to the next cell.
    float amt = min((cap - d.sed) * uP.z, -dh);
    const float R = 2.5;
    float wsum = 0.0;
    for (int j = -2; j <= 3; ++j) for (int i = -2; i <= 3; ++i)
      wsum += max(0.0, R - length(vec2(i, j) - f));
    for (int j = -2; j <= 3; ++j) for (int i = -2; i <= 3; ++i) {
      float w = max(0.0, R - length(vec2(i, j) - f));
      if (w > 0.0) add(c + ivec2(i, j), -amt * w / wsum);
    }
    d.sed += amt;
  }
  imageAtomicAdd(uFlow, c, int(d.water * 65536.0));

  d.speed = sqrt(max(d.speed * d.speed - dh * uQ.y, 0.01));
  d.water *= (1.0 - uP.x * 0.0 - uQ.x);
  d.pos = np;
  if (d.water < 0.02) d.alive = 0.0;
  drops[id] = d;
}
