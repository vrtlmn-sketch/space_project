// ─── Landing site: light shared by the ground and the rocks ─────────────────
uniform vec3  uSunDir;        // local, toward the sun
uniform vec3  uSunRad;        // sunlight arriving at the ground (colour / d^2, through the air)
uniform vec3  uSkyAmb;        // light from the whole sky on a flat, open patch
uniform vec3  uBounce;        // sunlight returned by the ground around, per unit albedo
uniform vec3  uFill[3];       // other stars: direction (unshadowed)
uniform vec3  uFillRad[3];
uniform int   uFillCount;
uniform sampler2DShadow uShadowNear, uShadowFar;
uniform mat4  uShadowMatNear, uShadowMatFar;   // camera-relative local -> shadow clip
uniform float uShadowOn;

float cascade(sampler2DShadow s, mat4 m, vec3 rel, vec3 n, float texel) {
  vec4 p = m * vec4(rel + n * texel * 1.5, 1.0);
  vec3 c = p.xyz;
  c.xy = c.xy * 0.5 + 0.5;
  if (c.x < 0.002 || c.y < 0.002 || c.x > 0.998 || c.y > 0.998 || c.z > 1.0) return -1.0;
  vec2  ts = 1.0 / vec2(textureSize(s, 0));
  float sum = 0.0;
  for (int j = -1; j <= 1; ++j)
    for (int i = -1; i <= 1; ++i)
      sum += texture(s, vec3(c.xy + vec2(i, j) * ts * 1.3, c.z - 0.0006));
  return sum / 9.0;
}
// Shadow cast by rocks. 1 = lit.
float rockShadow(vec3 rel, vec3 n) {
  if (uShadowOn < 0.5) return 1.0;
  float a = cascade(uShadowNear, uShadowMatNear, rel, n, 0.03);
  if (a >= 0.0) return a;
  float b = cascade(uShadowFar, uShadowMatFar, rel, n, 0.3);
  return (b >= 0.0) ? b : 1.0;
}

// A dusty surface: between Lambert and the flat, edge-bright look of regolith,
// with a small brightening looking straight down-sun (the opposition surge).
float dustBRDF(vec3 n, vec3 l, vec3 v, float lunar) {
  float nl = max(dot(n, l), 0.0);
  float nv = max(dot(n, v), 1e-3);
  float ls = 2.0 * nl / max(nl + nv, 1e-3);
  float f  = mix(nl, ls, lunar);
  float ph = max(dot(l, v), 0.0);
  return f * (1.0 + 0.25 * lunar * pow(ph, 24.0));
}

vec3 shadeSurface(vec3 albedo, vec3 n, vec3 v, float sunLit, float ao, float lunar, float spec, float gloss) {
  vec3 col = albedo * uSunRad * dustBRDF(n, uSunDir, v, lunar) * sunLit;
  if (spec > 0.0) {
    vec3  h  = normalize(uSunDir + v);
    float nh = max(dot(n, h), 0.0);
    col += uSunRad * spec * pow(nh, gloss) * (gloss + 2.0) / 8.0 * max(dot(n, uSunDir), 0.0) * sunLit;
  }
  for (int i = 0; i < uFillCount; ++i)
    col += albedo * uFillRad[i] * max(dot(n, uFill[i]), 0.0) * smoothstep(-0.02, 0.05, uFill[i].y);
  float up = 0.5 + 0.5 * n.y;
  col += albedo * (uSkyAmb * up + uBounce * (1.0 - 0.6 * up) * albedo) * ao;
  return col;
}
