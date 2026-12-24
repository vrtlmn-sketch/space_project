// What thrown-out matter is made of: the planet's picture at a place (a unit
// direction in the body's own axes, the map laid out as the planet's mesh has
// it). Land gives its own rock's colour, darkened and greyed a little as
// powder; sea gives the spray and steam it goes up as. Needs uPic, uPicOn.
vec3 rockAt(vec3 dirB, vec3 fallback, out float lum) {
  if (uPicOn < 0.5) { lum = dot(fallback, vec3(0.299, 0.587, 0.114)); return fallback; }
  vec2 tu = vec2(atan(dirB.z, dirB.x) / 6.2831853, acos(clamp(dirB.y, -1.0, 1.0)) / 3.14159265);
  if (tu.x < 0.0) tu.x += 1.0;
  vec3 skin = textureLod(uPic, tu, 3.0).rgb;
  float l = dot(skin, vec3(0.299, 0.587, 0.114));
  float sea = smoothstep(0.02, 0.14, skin.b - max(skin.r, skin.g)) * (1.0 - smoothstep(0.32, 0.60, l));
  vec3 rock = mix(skin, vec3(l), 0.25) * 0.9;
  rock = mix(rock, vec3(0.70, 0.72, 0.76), 0.7 * sea);
  lum = dot(rock, vec3(0.299, 0.587, 0.114));
  return rock;
}
