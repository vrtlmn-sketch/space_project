#version 460 core
in vec3  vLit;
in vec3  vEmit;
in float vA;
in vec3  vSun;
in float vSeed;
in vec3  vRel;
in float vRr;
in vec3  vCV;
in float vSw;
in float vPx;
in float vHeat;
in float vEvo;
uniform mat4 uProj;
uniform sampler3D uBillow;    // cellular billows (impact.cpp)
out vec4 FragColor;
// A puff is a round heap of billows, not a flat disc: rounded heads with
// creases between, lit on the side toward the light, and while it is hot the
// fire shows through the deep creases and the cooler heads are smoke.
void main() {
  vec2 p = gl_PointCoord * 2.0 - 1.0;
  p.y = -p.y;                                   // gl_PointCoord runs down, the view's y up
  float r2 = dot(p, p);
  vec3 sp = vec3(p, sqrt(max(1.0 - r2, 0.0)));
  // Billows only where they can be seen: a puff a few pixels across is a soft dot
  // (vPx is the same over the whole sprite, so its derivatives stay valid).
  float b = 0.55; vec2 g = vec2(0.0);
  if (vPx >= 4.0) {
    vec3 P = sp * 0.42 + vec3(17.3, 9.1, 5.7) * vSeed + vec3(0.0, vEvo, 0.6 * vEvo);
    b = 0.62 * texture(uBillow, P).r + 0.38 * texture(uBillow, P * 2.63 + 0.37).r;
    g = vec2(dFdx(b), dFdy(b)) * vPx;           // its slope across the puff (before any discard)
  }
  if (r2 >= 1.0) discard;
  if (vHeat < 0.0) {                            // a meteor's glowing wake: a plain soft glow
    float k = exp(-3.0 * r2) * (1.0 - r2);
    vec4 cg = uProj * vec4(vCV + vSw * sp, 1.0);
    if (cg.w <= 0.0 || k < 1e-5) discard;
    gl_FragDepth = clamp(cg.z / cg.w, 1e-7, 1.0);
    FragColor = vec4(vEmit * k, 0.0);
    return;
  }
  float cov = smoothstep(0.0, 0.3, (1.0 - r2) + 0.6 * (b - 0.55));
  vec3 n = normalize(sp - 0.5 * vec3(g, 0.0));
  float lamb = clamp((dot(n, vSun) + 0.35) / 1.35, 0.0, 1.0);
  float ao = 0.55 + 0.45 * smoothstep(0.25, 0.85, b);
  float a = vA * cov * (1.0 - 0.4 * r2);
  // the round puff's front here, against the planet's surface: under it, it fades
  // out, and is gone exactly where it meets the ground
  float h = length(sp - vRel) - vRr;
  a *= smoothstep(0.0, 0.5, h);
  if (a < 1e-5) discard;
  vec4 c = uProj * vec4(vCV + vSw * sp, 1.0);
  if (c.w <= 0.0) discard;
  gl_FragDepth = clamp(c.z / c.w, 1e-7, 1.0);
  float thr = mix(-0.15, 1.05, vHeat);
  float fire = smoothstep(thr + 0.18, thr - 0.18, b);     // the deep creases are the hot inside
  vec3 col = vLit * (0.15 + 0.85 * lamb) * ao + vEmit * (0.3 + 1.6 * fire);
  FragColor = vec4(col * a, a);                  // premultiplied: smoke covers what is behind it and shines by its heat
}
