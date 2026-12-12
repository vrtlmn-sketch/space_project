#version 460 core
in vec2 vUV;
out vec4 FragColor;

uniform sampler2D uTexture;   // HDR scene
uniform float     uThreshold; // brightness above which pixels bloom
// Glare limit: how many times over white a pixel may be, on the EXPOSED image,
// before what it feeds into the bloom and the spikes stops growing. Exposure
// climbs to its ceiling in an almost empty frame, and a lone star could then
// sit 40x over white: its spikes, whose length grows with the log of that,
// crossed the whole screen. Below three quarters of the limit nothing changes; above it the
// excess rolls off smoothly to the limit. 0 = off. The scene itself is not
// touched, only the light handed to the glare passes (the spike source reads
// this pass's output, so one limit covers both).
uniform float     uGlareLimit;
uniform int       uAutoExposure;
uniform sampler2D uAeExposure;  // 1x1 R32F, written by aeExposureFrag
uniform float     uExposure;    // manual exposure (used when auto is off)
// Planets and moons reflect light, they do not make it: inside their screen
// discs the limit is this lower one.
uniform int       uReflCount;
uniform vec4      uReflDiscs[16];   // xy = centre (pixels), z = radius
uniform float     uReflGlare;
uniform vec2      uSceneSize;

void main() {
  // This pass shrinks the scene to half the RENDER size, and the scene buffer
  // is larger than that again by the supersampling: at 1.5x it is a 3:1
  // reduction. One bilinear tap reads a 2x2 block, so of every 3x3 block of
  // scene pixels five were never looked at, and a star a few pixels across
  // was seen whole, in part or not at all depending on where it sat. Its bloom
  // and its spike came and went as the camera moved while the star itself,
  // which the tonemap reads properly, stayed put. Four taps a quarter of an
  // output texel out cover the whole footprint up to 4:1; at exactly 2:1 they
  // land on the same four pixels the one tap averaged, so that case is unchanged.
  vec2 q  = 0.25 * fwidth(vUV);   // a quarter of one output texel
  vec3 c  = 0.25 * (texture(uTexture, vUV + vec2(-q.x, -q.y)).rgb + texture(uTexture, vUV + vec2( q.x, -q.y)).rgb
                  + texture(uTexture, vUV + vec2(-q.x,  q.y)).rgb + texture(uTexture, vUV + vec2( q.x,  q.y)).rgb);
  float br = max(c.r, max(c.g, c.b));
  // Keep only the energy above the threshold (soft, energy-preserving).
  float contrib = max(br - uThreshold, 0.0) / max(br, 1e-4);
  float limit = uGlareLimit;
  if (uReflGlare > 0.0 && (limit <= 0.0 || uReflGlare < limit)) {
    vec2 p = vUV * uSceneSize;
    float inside = 0.0;
    for (int i = 0; i < uReflCount; ++i)
      inside = max(inside, 1.0 - smoothstep(uReflDiscs[i].z, uReflDiscs[i].z + 1.5, distance(p, uReflDiscs[i].xy)));
    if (inside > 0.0) limit = (limit > 0.0) ? mix(limit, uReflGlare, inside) : mix(1e6, uReflGlare, inside);
  }
  if (limit > 0.0) {
    float exposure = (uAutoExposure != 0) ? texelFetch(uAeExposure, ivec2(0), 0).r : uExposure;
    float x    = br * contrib * exposure;            // what this pixel hands on, exposed
    float knee = 0.75 * limit;
    if (x > knee) {
      float capped = knee + (limit - knee) * (1.0 - exp(-(x - knee) / (limit - knee)));
      contrib *= capped / x;
    }
  }
  FragColor = vec4(c * contrib, 1.0);
}
