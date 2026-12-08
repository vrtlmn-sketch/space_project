// ─── How a crown takes light, for the tree up close and its far stand-in ─────
// `N` is the direction the bit of foliage faces, `crown` how far out from the
// middle of the crown it sits (0 inside, 1 at the edge), `ao` what the rest of
// the tree leaves it of the sky.
float ign(vec2 p) { return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715)))); }

vec3 foliageLight(vec3 alb, vec3 N, vec3 V, vec3 rel, float crown, float ao, float under) {
  float sunUp  = smoothstep(-0.02, 0.06, uSunDir.y);
  float shadow = rockShadow(rel, N);
  float sunLit = shadow * mix(0.25, 1.0, ao) * sunUp;
  vec3  col = shadeSurface(alb, N, V, 0.0, ao * (1.0 - 0.5 * under), 0.0, 0.0, 1.0);
  float nl   = dot(N, uSunDir);
  float mass = max((nl + 0.30) / 1.30, 0.0);
  // light that comes through leaves: not stopped by the crown's own shadow, least of all at its rim
  float thru = pow(max(dot(-V, uSunDir), 0.0), 3.0) * 0.30 + max(-nl, 0.0) * 0.12;
  float rim  = mix(sunLit, sunUp, 0.6 * smoothstep(0.45, 1.0, crown));
  return col + alb * uSunRad * (sunLit * mass + rim * vec3(0.95, 1.15, 0.50) * thru);
}
