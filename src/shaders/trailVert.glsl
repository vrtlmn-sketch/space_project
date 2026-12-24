#version 460 core
// The trail of something falling through a planet's air (impact.cpp): its
// glowing head and wake, and the dust it boiled off, which hangs in the air
// lit by the Sun and spreads out. Places are in the planet's own axes, in
// planet radii, so the dust turns with the planet; time is seconds from when
// it came into the air.
layout(location = 0) in vec4 aP;   // place, time it was made there
layout(location = 1) in vec4 aE;   // light it gives out (J), glow radius (m), dust radius (m), heat (K)
layout(location = 2) in vec4 aM;   // dust mass (kg), 1 = dust, metres along the way

uniform mat4  uProj;
uniform mat3  uViewRot;
uniform mat3  uBodyRot;    // the planet's axes to the world's
uniform vec3  uCentre;     // the planet's middle, camera-relative (AU)
uniform float uRad;        // AU a planet radius
uniform float uRadM;       // metres a planet radius
uniform float uAge;        // seconds since it came into the air
uniform vec3  uAlong;      // the way it went over the ground (the planet's axes)
uniform float uSeed;
uniform float uEndS;       // metres along the way where it ended
uniform float uRise;       // how far the fireball where it ended has risen (m), 0 = none
uniform float uPxPerRad;
uniform float uHotGain;
uniform float uHotSqueeze;   // Hot Matter Range (collision_light.glsl)
uniform int   uLightCount;
uniform vec3  uLightPositions[8];
uniform vec3  uLightColors[8];

out vec3  vLit;
out vec3  vEmit;
out float vA;
out vec3  vSun;    // the same as the thrown-out puffs (impactFrag.glsl draws both)
out float vSeed;
out vec3  vRel;
out float vRr;
out vec3  vCV;
out float vSw;
out float vPx;
out float vHeat;   // under 0: a plain glow, no billows
out float vEvo;

const float kTauFast = 0.1, kTauTrain = 3.0, kSmokeLife = 3600.0;

float tn1(float x) { float i = floor(x), f = fract(x); f = f * f * (3.0 - 2.0 * f);
  return mix(fract(sin(i * 127.1 + uSeed) * 43758.5453), fract(sin((i + 1.0) * 127.1 + uSeed) * 43758.5453), f); }

void none() { gl_Position = vec4(2.0, 2.0, 2.0, 1.0); gl_PointSize = 0.0; vLit = vEmit = vSun = vRel = vCV = vec3(0.0); vA = vSeed = vRr = vSw = vPx = vHeat = vEvo = 0.0; }

vec3 hue(float T) {                 // the colour of hot matter, of unit brightness (collision_light.glsl)
  float t = clamp(min(T * mix(0.47, 0.60, smoothstep(4200.0, 6200.0, T)), 3200.0), 1000.0, 6600.0) / 100.0;
  vec3 c = vec3(1.0, clamp(0.39008 * log(t) - 0.63184, 0.0, 1.0), t <= 19.0 ? 0.0 : clamp(0.54321 * log(t - 10.0) - 1.19625, 0.0, 1.0));
  c.g *= mix(0.34, 1.0, smoothstep(2800.0, 5900.0, T));
  return c / max(dot(c, vec3(0.2126, 0.7152, 0.0722)), 1e-3);
}

void main() {
  float a = uAge - aP.w;
  bool dust = aM.y > 0.5;
  if (a < 0.0 || a > (dust ? kSmokeLife : 8.0 * kTauTrain)) { none(); return; }
  vec3 B = aP.xyz;
  float dustSplit = 0.0;
  if (dust) {
    // Real meteor trains do not hang as a straight rope:
    // - the wind differs with height, so within minutes the trail is bent
    //   into a zigzag (Chelyabinsk's was);
    // - the wake rolls up into two vortices that twist round each other;
    // - it breaks into clumps along its length as it ages;
    // - its lower end is drawn up into the fireball rising where it ended.
    vec3 up = normalize(B);
    vec3 east = normalize(cross(vec3(0.0, 1.0, 0.0), up) + vec3(1e-6, 0.0, 0.0)), north = cross(up, east);
    float h = (length(B) - 1.0) * uRadM;
    float wE = 22.0 * sin(h / 4300.0 + uSeed) + 11.0 * sin(h / 1650.0 + 2.1 * uSeed) + 8.0;
    float wN = 18.0 * sin(h / 3700.0 + 1.7 * uSeed) + 9.0 * sin(h / 1400.0 + 0.6 * uSeed);
    B += (east * wE + north * wN) * (a / uRadM);
    vec3 side = normalize(cross(up, uAlong) + vec3(0.0, 1e-6, 0.0));
    float w0 = max(aE.z, 1.0);
    dustSplit = smoothstep(4.0, 60.0, a);
    float strand = fract(sin(float(gl_VertexID) * 12.9898) * 43758.5453) < 0.5 ? -1.0 : 1.0;
    float th = aM.z / (7.0 * w0) + 0.04 * a + uSeed;
    float sm0 = aE.z + min(aE.z, 2000.0) * (sqrt(1.0 + a / 30.0) - 1.0) + sqrt(100.0 * a);
    B += strand * 0.55 * sm0 * dustSplit * (cos(th) * side + sin(th) * up) / uRadM;
    if (uRise > 0.0) B += up * (uRise * exp(-max(uEndS - aM.z, 0.0) / max(4.0 * w0, 2000.0)) / uRadM);
  }
  vec3 W = uCentre + (uBodyRot * B) * uRad;
  vec3 V = uViewRot * W;
  if (V.z > -1e-14) { none(); return; }
  float sm, alpha = 0.0;
  vec3 emit = vec3(0.0), lit = vec3(0.0);
  if (!dust) {
    // Glow: what this piece of the way gives out, a moment in the wake and a little longer in the train.
    sm = aE.y * sqrt(1.0 + a / 0.3);
    float P = aE.x * (0.85 / kTauFast * exp(-a / kTauFast) + 0.15 / kTauTrain * exp(-a / kTauTrain));
    // As bright to the eye as that much light from a ball of that size, against sunlit white ground (1361 W/m2).
    float rel = P / (4.0 * 3.14159265 * sm * sm * 1361.0);
    if (rel > 1.0) rel = pow(rel, 1.0 - uHotSqueeze);
    emit = hue(aE.w) * rel * 4.394 * uHotGain;
  } else {
    // Dust: spreads by the turbulence of the wake, then slowly; as thick as its mass over its width.
    // (the turbulence is of a set size: a wide wake does not grow by its own width)
    sm = aE.z + min(aE.z, 2000.0) * (sqrt(1.0 + a / 30.0) - 1.0) + sqrt(100.0 * a);
    sm *= 1.0 - 0.35 * dustSplit;                                // each strand is narrower than the whole
    float clump = mix(1.0, 0.2 + 1.6 * tn1(aM.z / (5.0 * max(aE.z, 1.0))), smoothstep(20.0, 400.0, a));
    float tau = 100.0 * aM.x * clump / (3.14159265 * sm * sm);
    alpha = (1.0 - exp(-tau)) * smoothstep(0.0, 0.3, a) * (1.0 - smoothstep(0.6 * kSmokeLife, kSmokeLife, a));
    for (int i = 0; i < min(uLightCount, 8); ++i) {
      vec3 L = uLightPositions[i] - W;
      vec3 Ld = L * inversesqrt(max(dot(L, L), 1e-30));
      vec3 oc = W - uCentre;
      float b = dot(oc, Ld), c = dot(oc, oc) - uRad * uRad;
      if (c > 0.0 && b < 0.0 && b * b > c) continue;        // the planet is in the way
      float near = 2.0 * sm / uRadM * uRad;                  // a light inside the dust lights it as a whole, not to infinity
      lit += uLightColors[i] / max(dot(L, L), near * near);
    }
    lit *= vec3(0.62, 0.60, 0.57);
    if (uLightCount > 0) {
      float best = -1.0;
      for (int i = 0; i < min(uLightCount, 8); ++i) {
        vec3 L = uLightPositions[i] - W;
        float k = dot(uLightColors[i], vec3(0.2126, 0.7152, 0.0722)) / max(dot(L, L), 1e-30);
        if (k > best) { best = k; vSun = uViewRot * normalize(L); }
      }
    }
  }
  float px = sm / uRadM * uRad / -V.z * uPxPerRad;
  if (px < 1.0) { float k = px * px; emit *= k; alpha *= k; px = 1.0; }
  float sw = sm / uRadM * uRad;
  if (px > 400.0) { float k = (400.0 / px) * (400.0 / px); emit *= k; alpha *= k; sw *= 400.0 / px; px = 400.0; }
  gl_PointSize = 2.0 * px;
  // Each pixel gets the depth of the round puff's front, and what of it is
  // under the ground fades out (as for the thrown-out puffs): one depth for the
  // whole sprite cut it along a straight line where the ground lay in front.
  gl_Position = uProj * vec4(V * (1.0 - min(sw / length(V), 0.9)), 1.0);
  vRel = (uViewRot * uCentre - V) / sw;
  vRr = uRad / sw;
  vCV = V; vSw = sw; vPx = px;
  vSeed = fract(aP.w * 0.6180339 + aM.x * 1e-7);
  vEvo = dust ? 0.02 * a / 60.0 : 0.0;
  vHeat = dust ? 0.0 : -1.0;
  if (!dust) vSun = vec3(0.0, 0.0, 1.0);
  vEmit = emit; vLit = lit; vA = dust ? 0.33 * alpha : alpha;   // a billowed puff covers about three times what the old soft disc did
}
