#version 460 core
out vec4 FragColor;

// Auto-exposure TRANSITION: one step per frame from last frame's exposure toward
// this frame's target, whatever caused the change. Both are 1x1 R32F textures,
// so this is one pixel of work and nothing in the scene is drawn again.
//
// The step is in STOPS (log2 of exposure): exposure spans about 2^-16 to 2^7, so
// a fixed step in raw units would crawl at one end and jump at the other. When
// the target is within one step it is taken exactly, and from then on every step
// is zero.
uniform sampler2D uTarget;   // this frame's metered exposure
uniform sampler2D uPrev;     // the exposure shown last frame
uniform float     uMaxStep;  // largest change allowed this frame, in stops (speed x dt)
uniform int       uReset;    // 1 = jump straight to the target (first frame, re-enabled, new recording)

void main() {
  float target = max(texelFetch(uTarget, ivec2(0), 0).r, 1e-8);
  if (uReset != 0) { FragColor = vec4(target, 0.0, 0.0, 1.0); return; }
  float prev = max(texelFetch(uPrev, ivec2(0), 0).r, 1e-8);
  // one bad frame must not leave the picture black for good
  if (isnan(target) || isinf(target)) target = isnan(prev) || isinf(prev) ? 1.0 : prev;
  if (isnan(prev) || isinf(prev)) prev = target;
  float d    = log2(target) - log2(prev);
  // A SMALL change is taken slowly. Anything under one step (a tenth of the
  // picture's brightness at the default speed) used to land in a single
  // frame, so every small change in what the meter read was a step of the
  // whole screen: the soft layers going from their moving size to their
  // still one reads 2% different, and that was a flicker a moment after
  // each stop. Under a quarter of a stop the step shrinks as the square of
  // what is left: 2% takes about half a second, and a large change is as
  // fast as it was until its last quarter stop.
  float a    = abs(d);
  float k    = min(a / 0.25, 1.0);
  float st   = uMaxStep * k * k;
  float e    = (a <= max(st, 0.0015)) ? target : prev * pow(2.0, sign(d) * st);
  FragColor  = vec4(e, 0.0, 0.0, 1.0);
}
