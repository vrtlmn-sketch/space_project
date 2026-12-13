#version 460 core
in vec2 vUV;
out vec4 FragColor;

// Post Processing -> Deep Sky. What is behind everything in a real exposure:
// a great many stars too faint to count, and a faint uneven glow (dust lit by
// the galaxy as a whole, unresolved light) that keeps empty sky from being one
// flat value. Drawn once, straight after the sky is cleared and added to it, so
// every body, cloud and nebula is drawn over it and exposure, bloom and dust
// treat it as sky. It is a function of the view DIRECTION only, so it turns
// with the camera and stays put when the camera moves, like anything very far.
uniform mat3  uViewToWorld;   // transpose of the view rotation
uniform vec2  uTan;           // tan(half fov): x horizontal, y vertical
uniform float uPixAngle;      // angle one pixel covers, radians
uniform float uAmount;        // 0..1
uniform float uGain;          // the star-field scale (Renderer::StarScaleGain)
uniform float uStars;         // share of the faint stars drawn (fewer out in the open)
// The three noise values below depend on the direction and nothing else, so
// they are worked out once into a cube map (Renderer::DrawSkybox) and looked
// up here: 120 hashes a pixel became one fetch. uBaked 0 works them out here.
// The functions h31 / vnoise / fbm are repeated in that bake: change both.
uniform samplerCube uNoise;
uniform int   uBaked;

float h31(vec3 p) {
  p  = fract(p * 0.1031);
  p += dot(p, p.zyx + 31.32);
  return fract((p.x + p.y) * p.z);
}
float vnoise(vec3 p) {
  vec3 i = floor(p), f = fract(p);
  f = f * f * (3.0 - 2.0 * f);
  return mix(mix(mix(h31(i),                 h31(i + vec3(1,0,0)), f.x),
                 mix(h31(i + vec3(0,1,0)),   h31(i + vec3(1,1,0)), f.x), f.y),
             mix(mix(h31(i + vec3(0,0,1)),   h31(i + vec3(1,0,1)), f.x),
                 mix(h31(i + vec3(0,1,1)),   h31(i + vec3(1,1,1)), f.x), f.y), f.z);
}
float fbm(vec3 p) {
  float a = 0.5, s = 0.0;
  for (int i = 0; i < 5; i++) { s += a * vnoise(p); p = p * 2.03 + 17.1; a *= 0.5; }
  return s;
}

// One layer of faint stars: the direction is put on a cube face, the face is
// cut into n x n cells and a cell may hold one star anywhere inside it. The
// pixel looks at the four cells nearest to it, so a star near a cell's edge is
// whole and the cells themselves never show.
vec3 starLayer(vec3 d, float n, float seed, float share) {
  vec3  a = abs(d);
  vec2  uv; float face;
  if (a.x >= a.y && a.x >= a.z)      { uv = d.yz / a.x; face = (d.x > 0.0) ? 0.0 : 1.0; }
  else if (a.y >= a.z)               { uv = d.xz / a.y; face = (d.y > 0.0) ? 2.0 : 3.0; }
  else                               { uv = d.xy / a.z; face = (d.z > 0.0) ? 4.0 : 5.0; }
  vec2  g    = (uv * 0.5 + 0.5) * n;
  vec2  base = floor(g - 0.5);
  // cells -> radians (a face spans 2 across n cells, foreshortened off-centre) -> pixels
  float toPx = (2.0 / n) / (1.0 + dot(uv, uv)) / max(uPixAngle, 1e-9);
  vec3  sum  = vec3(0.0);
  for (int j = 0; j < 2; j++) for (int i = 0; i < 2; i++) {
    vec2  cell = base + vec2(float(i), float(j));
    vec3  key  = vec3(cell, face * 7.0 + seed);
    if (h31(key + 3.7) > share) continue;
    vec2  p    = vec2(h31(key + 11.3), h31(key + 23.9));
    float px   = length(g - (cell + p)) * toPx;
    if (px > 2.5) continue;
    float m    = h31(key + 41.1);
    float b    = 0.02 + 0.9 * m * m * m * m * m * m;         // nearly all of them very faint
    float t    = h31(key + 57.7);                            // warm to cool
    sum += mix(vec3(1.0, 0.78, 0.60), vec3(0.72, 0.84, 1.0), t) * b * exp(-px * px * 1.6);
  }
  return sum;
}

void main() {
  if (uAmount <= 0.0) { FragColor = vec4(0.0); return; }
  vec2 ndc = vUV * 2.0 - 1.0;
  vec3 d   = normalize(uViewToWorld * vec3(ndc.x * uTan.x, ndc.y * uTan.y, -1.0));

  // The uneven glow: broad patches with finer wisps inside them, a little
  // warmer where it is thick.
  vec3  nz    = (uBaked != 0) ? texture(uNoise, d).rgb
                              : vec3(fbm(d * 1.7 + 4.0), fbm(d * 6.5 + 9.0), fbm(d * 3.1 + 1.0));
  float broad = nz.r;
  float wisp  = nz.g;
  float glow  = smoothstep(0.38, 0.75, broad) * (0.35 + 0.65 * wisp) + 0.25 * broad;
  vec3  gcol  = mix(vec3(0.55, 0.62, 1.0), vec3(1.0, 0.80, 0.62), smoothstep(0.35, 0.8, wisp));
  vec3  c     = gcol * glow * 0.035;

  // The faint stars thin out where the glow is thick (the dust that glows also
  // hides) and bunch a little elsewhere.
  float share = clamp(0.30 + 0.55 * nz.b - 0.25 * glow, 0.05, 0.9) * uStars;
  c += starLayer(d, 420.0, 1.0, share) * 0.55;
  c += starLayer(d.zxy * mat3(0.36, 0.48, -0.8, -0.8, 0.6, 0.0, 0.48, 0.64, 0.6), 900.0, 2.0, share * 0.8) * 0.28;

  FragColor = vec4(c * uAmount * uGain, 1.0);
}
