#version 460 core
in vec3  vLit;
in vec3  vEmit;
in float vA;
in vec3  vSun;
in float vSeed;
in vec3  vRel;
in float vRr;
out vec4 FragColor;
// A puff is a soft round heap, not a flat disc: lit on the side toward the
// light, its edge billowed so many of them read as one lumpy cloud.
void main() {
  vec2 p = gl_PointCoord * 2.0 - 1.0;
  p.y = -p.y;                                   // gl_PointCoord runs down, the view's y up
  float ang = atan(p.y, p.x), sd = vSeed * 6.2832;
  float lump = 0.82 + 0.10 * sin(5.0 * ang + sd) + 0.08 * sin(9.0 * ang - 2.3 * sd);
  float r2 = dot(p, p) / (lump * lump);
  if (r2 > 1.0) discard;
  vec3 n = vec3(p / lump, sqrt(1.0 - r2));
  float lamb = clamp((dot(n, vSun) + 0.35) / 1.35, 0.0, 1.0);
  float a = vA * exp(-3.0 * r2) * (1.0 - r2);
  // the round puff's front here, against the planet's surface: under it, it fades out
  float h = length(vec3(p, n.z * lump) - vRel) - vRr;
  a *= smoothstep(-0.25, 0.35, h);
  if (a < 1e-5) discard;
  FragColor = vec4((vLit * (0.15 + 0.85 * lamb) + vEmit) * a, a);   // premultiplied: dust covers what is behind it and shines by its heat
}
