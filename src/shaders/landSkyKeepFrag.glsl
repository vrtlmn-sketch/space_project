#version 460 core
// The sky and clouds are worked out for one texel in four each frame
// (landCompositeFrag, uKeep). This fills the half-size picture: that texel
// fresh, the other three from the last frame's picture, looked up where the
// same direction was then. Where the last frame has nothing for a direction
// (ground stood there, or it was out of view), this frame's texel of the same
// block of four stands in until the texel's own turn comes.
in vec2 vUV;
layout (location = 0) out vec4 FragColor;
layout (location = 1) out vec4 FragFront;
layout (location = 2) out vec4 FragOk;     // r: the sky here was worked out, g: the cloud in front of the ground was

uniform sampler2D uColor;                  // the ground: alpha over 0.5 = ground
uniform sampler2D uQSky, uQFront;          // this frame's texels, one to a block
uniform sampler2D uOSky, uOFront, uOOk;    // the last frame's picture
uniform ivec2 uPhase;                      // which texel of each block is this frame's
uniform mat3  uViewInv, uPrevViewInv;      // view -> local, now and last frame
uniform vec2  uTanHalf, uPrevTanHalf;
uniform float uAll;                        // 1 = the sky is wanted under the ground too
uniform float uFront;                      // 1 = cloud can lie between the eye and the ground

void main() {
  // the same tests the whole pass makes: sky where any pixel this texel is spread over is open, front cloud where any is ground
  vec2  px = 1.0 / vec2(textureSize(uColor, 0));
  float open = 0.0;
  for (int j = -1; j <= 1; ++j) for (int i = -1; i <= 1; ++i) {
    vec4 a4 = textureGather(uColor, vUV + vec2(i, j) * 2.0 * px, 3);
    open += dot(vec4(lessThan(a4, vec4(0.5))), vec4(1.0));
  }
  bool wantSky   = open > 0.5 || uAll > 0.5;
  bool wantFront = uFront > 0.5 && open < 35.5;
  ivec2 h = ivec2(gl_FragCoord.xy), q = h >> 1;
  vec4  s = vec4(0.0), fr = vec4(0.0);
  bool  gotS = !wantSky, gotF = !wantFront;
  if ((h & 1) != uPhase && (wantSky || wantFront)) {
    vec3 rd = uViewInv * vec3((vUV * 2.0 - 1.0) * uTanHalf, -1.0);
    vec3 pv = transpose(uPrevViewInv) * rd;
    if (pv.z < -1e-5) {
      vec2 uvp = 0.5 + 0.5 * (pv.xy / -pv.z) / uPrevTanHalf;
      vec2 e   = min(uvp, 1.0 - uvp) * vec2(textureSize(uOSky, 0));
      if (min(e.x, e.y) > 0.5) {
        vec2 ok = textureLod(uOOk, uvp, 0.0).rg;
        if (wantSky   && ok.r > 0.999) { s  = textureLod(uOSky, uvp, 0.0);   gotS = true; }
        if (wantFront && ok.g > 0.999) { fr = textureLod(uOFront, uvp, 0.0); gotF = true; }
      }
    }
  }
  if (!gotS) s  = texelFetch(uQSky, q, 0);
  if (!gotF) fr = texelFetch(uQFront, q, 0);
  FragColor = s;
  FragFront = fr;
  FragOk    = vec4(wantSky ? 1.0 : 0.0, wantFront ? 1.0 : 0.0, 0.0, 1.0);
}
