// How hot a planet is inside, for what is seen of it when it is torn open: by
// how deep in its planet matter came from (0 the surface, 1 the middle). The
// crust is cold rock; under it, molten, and hotter further in.
uniform vec2 uInner;           // how molten each of the two is, 0..1
float innerHeat(float deep, int body) {
  float m = body == 0 ? uInner.x : uInner.y;
  return m <= 0.0 ? 0.0 : smoothstep(0.05, 0.17, deep) * (4300.0 + 1500.0 * smoothstep(0.1, 0.8, deep)) * (0.55 + 0.45 * m) * smoothstep(0.0, 0.15, m);
}
