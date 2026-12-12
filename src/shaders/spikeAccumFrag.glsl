#version 460 core
in vec2 vUV;
out vec4 FragColor;

// Adds one finished streak into the spike accumulator (additive blend). The
// ladder's zero-offset tap carried the star itself with weight 1 through all
// three passes; subtract the source so only the streak is added, exactly as
// the old gather started at tap 1. uScale = fanWeight / length: the sum over
// every texel of the spike, divided by its length, matches the old 18-tap
// average in the continuous limit, so brightness does not change with the
// resolution any more.
uniform sampler2D uStreak;
uniform sampler2D uSource;
uniform float uScale;
// Post Processing -> Spike Texture. A real spike is not a ruled line: it is a
// row of interference knots, brighter and fainter along its length. The knots
// follow a noise laid ALONG the spike and stretched across it. 0 = clean lines.
uniform vec2  uDir;
uniform float uTexture;

float sh(vec2 p) { p = fract(p * vec2(0.1031, 0.1030)); p += dot(p, p.yx + 33.33); return fract((p.x + p.y) * p.y); }
float sn(vec2 p) {
  vec2 i = floor(p), f = fract(p); f = f * f * (3.0 - 2.0 * f);
  return mix(mix(sh(i), sh(i + vec2(1, 0)), f.x), mix(sh(i + vec2(0, 1)), sh(i + vec2(1, 1)), f.x), f.y);
}

void main() {
  vec3 c = max(texture(uStreak, vUV).rgb - texture(uSource, vUV).rgb, vec3(0.0));
  if (uTexture > 0.0) {
    float along  = dot(gl_FragCoord.xy, uDir);
    float across = dot(gl_FragCoord.xy, vec2(-uDir.y, uDir.x));
    float n = 0.65 * sn(vec2(along * 0.16, across * 0.035)) + 0.35 * sn(vec2(along * 0.55, across * 0.09) + 19.0);
    c *= mix(1.0, 0.25 + 1.5 * n * n * 1.6, uTexture);
  }
  FragColor = vec4(c * uScale, 1.0);
}
