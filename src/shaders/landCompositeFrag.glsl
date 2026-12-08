#version 460 core
// ─── Landing site over the space scene ──────────────────────────────────────
// The ground was drawn into its own buffer. Here it goes on top of the sky the
// rest of the renderer already drew, and if the planet has air that air is
// marched from the eye: to the ground where there is ground (distance haze),
// to the top of the atmosphere where there is not (the sky itself).
// Same density law and coefficients as atmosphereFrag.glsl, so the sky from
// the ground belongs to the atmosphere seen from orbit.
in vec2 vUV;
out vec4 FragColor;

uniform sampler2D uColor;       // ground radiance, a = covered
uniform sampler2D uDistTex;     // metres to the ground
uniform mat3  uViewInv;         // view -> local
uniform vec2  uTanHalf;         // tan(fov/2) * (aspect, 1)
uniform float uHasAir;
uniform float uRadiusM;
uniform float uThickM;          // depth of the atmosphere shell
uniform float uFalloff;
uniform float uIntensity;
uniform vec3  uScatter;
uniform float uCamAlt;          // metres above the sphere
uniform vec3  uSunDir;
uniform vec3  uSunCol;          // colour / d^2, before the air
uniform vec3  uSkyAmb;         // light from the whole sky, for the undersides of clouds
uniform vec4  uCloud;          // coverage (0 = none), whiteness, drift, softness
uniform vec3  uCloudTint;
uniform vec2  uCloudAlt;       // base and top of the layer, metres

float ch(vec3 p) { p = fract(p * 0.3183099 + 0.1); p *= 17.0; return fract(p.x * p.y * p.z * (p.x + p.y + p.z)); }
float cn(vec3 x) {
  vec3 i = floor(x), f = fract(x);
  f = f * f * (3.0 - 2.0 * f);
  return mix(mix(mix(ch(i), ch(i + vec3(1,0,0)), f.x), mix(ch(i + vec3(0,1,0)), ch(i + vec3(1,1,0)), f.x), f.y),
             mix(mix(ch(i + vec3(0,0,1)), ch(i + vec3(1,0,1)), f.x), mix(ch(i + vec3(0,1,1)), ch(i + vec3(1,1,1)), f.x), f.y), f.z);
}
float cfbm(vec3 p, int oct) {
  float a = 0.5, s = 0.0;
  for (int i = 0; i < oct; ++i) { s += a * cn(p); p = p * 2.03 + vec3(17.1, 3.3, 9.7); a *= 0.5; }
  return s;
}
// Cloud density at a point: xz metres on the site, alt metres above the sphere.
// A slow weather field says where clouds are at all; billows shape them, and
// fine noise eats at their edges. Flat bases, rounded tops.
float cloudDensity(vec2 xz, float alt, int oct) {
  float hgt = (alt - uCloudAlt.x) / (uCloudAlt.y - uCloudAlt.x);
  if (hgt <= 0.0 || hgt >= 1.0) return 0.0;
  vec2  w  = xz + vec2(uCloud.z * 4000.0, uCloud.z * 900.0);
  float weather = cfbm(vec3(w / 26000.0, 3.7), 3);
  float cover = uCloud.x * (0.55 + 0.9 * weather);
  float prof = smoothstep(0.0, 0.12, hgt) * smoothstep(1.0, 0.35 + 0.5 * weather, hgt);
  vec3  q = vec3(w.x, alt * 1.6, w.y) / 5200.0;
  float base = cfbm(q, 4);
  float d = base * prof - mix(0.74, 0.24, clamp(cover, 0.0, 1.0));
  if (d <= 0.0) return 0.0;
  if (oct > 4) d -= 0.22 * cfbm(q * 6.1 + 4.0, 3) * (1.0 - smoothstep(0.0, 0.25, d));
  return clamp(d / max(uCloud.w, 0.04), 0.0, 1.0);
}
float shellDist(float a0, float mu, float h) {
  float r0 = uRadiusM + a0, b = r0 * mu;
  return -b + sqrt(max(b * b + (h - a0) * (2.0 * uRadiusM + h + a0), 0.0));
}
float hg(float c, float g) { float k = 1.0 + g * g - 2.0 * g * c; return (1.0 - g * g) / (12.566 * k * sqrt(k)); }

float dens(float alt) {
  float a = clamp(alt / uThickM, 0.0, 1.0);
  return exp(-a * uFalloff) * (1.0 - a);
}
// Altitude after going t along a ray that starts at altitude a0 with zenith cosine mu.
float altAt(float a0, float mu, float t) {
  float r0 = uRadiusM + a0;
  return a0 + t * (2.0 * r0 * mu + t) / (sqrt(r0 * r0 + 2.0 * r0 * t * mu + t * t) + r0);
}
float exitDist(float a0, float mu) {
  float r0 = uRadiusM + a0;
  float b  = r0 * mu;
  float c  = (uThickM - a0) * (2.0 * uRadiusM + uThickM + a0);     // Ra^2 - r0^2
  return -b + sqrt(max(b * b + c, 0.0));
}
bool hitsPlanet(float a0, float mu) {
  if (mu >= 0.0) return false;
  float r0 = uRadiusM + a0;
  float b  = r0 * mu;
  return b * b - a0 * (2.0 * uRadiusM + a0) > 0.0;
}
float sunDepth(float a0, float mu) {
  float len = exitDist(a0, mu);
  float od = 0.0;
  const int NL = 8;
  for (int i = 0; i < NL; ++i) {
    float t = len * (float(i) + 0.5) / float(NL);
    od += dens(altAt(a0, mu, t));
  }
  return od * len / float(NL) / uThickM;
}

void main() {
  vec4  g    = texture(uColor, vUV);
  float gd   = texture(uDistTex, vUV).r;
  bool  land = g.a > 0.5;
  if (uHasAir < 0.5) {
    if (!land) discard;
    FragColor = vec4(g.rgb, 1.0);
    return;
  }
  vec2 ndc = vUV * 2.0 - 1.0;
  vec3 rd  = normalize(uViewInv * vec3(ndc * uTanHalf, -1.0));
  float mu = rd.y;
  float a0 = max(uCamAlt, 0.0);
  float t1 = exitDist(a0, mu);
  if (hitsPlanet(a0, mu)) {
    float r0 = uRadiusM + a0, b = r0 * mu;
    t1 = min(t1, -b - sqrt(max(b * b - a0 * (2.0 * uRadiusM + a0), 0.0)));
  }
  if (land) t1 = min(t1, gd);

  vec3  coeffs = uScatter * 1.35;
  const int NV = 28;
  float dither = fract(sin(dot(gl_FragCoord.xy, vec2(12.9898, 78.233))) * 43758.5453);
  vec3  inS = vec3(0.0);
  float od  = 0.0;
  float tp  = 0.0;
  float sd  = dot(rd, uSunDir);
  float phase = 0.75 * (1.0 + sd * sd) + 1.5 * pow(max(sd, 0.0), 8.0);
  for (int i = 0; i < NV; ++i) {
    // steps grow along the ray: the air near the eye matters most
    float f1 = (float(i) + 1.0) / float(NV);
    float tn = t1 * f1 * f1;
    float tm = mix(tp, tn, dither);
    float al = altAt(a0, mu, tm);
    float dn = dens(al);
    float seg = (tn - tp) / uThickM;
    od += dn * seg;
    // the sun as seen from this point
    float r0 = uRadiusM + a0;
    float rr = uRadiusM + al;
    float ms = (uSunDir.y * r0 + tm * sd) / rr;
    if (!hitsPlanet(al, ms))
      inS += exp(-(od + sunDepth(al, ms)) * coeffs) * dn * seg * phase;
    tp = tn;
  }
  vec3  air   = uSunCol * inS * coeffs * uIntensity;
  float alpha = clamp(1.0 - exp(-od * dot(coeffs, vec3(0.299, 0.587, 0.114))), 0.0, 1.0);
  if (land) { FragColor = vec4(g.rgb * exp(-od * coeffs) + air, 1.0); return; }

  // By day the sky outshines the stars; the sun itself stays.
  float lumAir = dot(air, vec3(0.299, 0.587, 0.114));
  float lumSun = max(dot(uSunCol, vec3(0.299, 0.587, 0.114)), 1e-20);
  float day = smoothstep(0.003, 0.05, lumAir / lumSun) * (1.0 - smoothstep(0.99985, 0.99996, sd));
  alpha = max(alpha, day);

  // ── Clouds: a layer marched where the ray crosses it ──
  vec3  rgb = air;
  if (uCloud.x > 0.001 && a0 < uCloudAlt.x && mu > 0.004) {
    float c0 = shellDist(a0, mu, uCloudAlt.x), c1 = shellDist(a0, mu, uCloudAlt.y);
    c1 = min(c1, c0 + 60000.0);
    const int NC = 56;
    float dt = (c1 - c0) / float(NC);
    float Tc = 1.0, tSum = 0.0, wSum = 0.0;
    vec3  C = vec3(0.0);
    float ph = mix(hg(sd, 0.72), hg(sd, -0.25), 0.35) * 12.566;
    vec3  white = mix(uCloudTint, vec3(1.0), uCloud.y);
    for (int i = 0; i < NC && Tc > 0.02; ++i) {
      float t = c0 + (float(i) + dither) * dt;
      float al = altAt(a0, mu, t);
      vec2  xz = rd.xz * t;
      float dn = cloudDensity(xz, al, 5);
      if (dn <= 0.001) continue;
      // toward the sun: how much cloud is in the way
      float ld = 0.0;
      float ls = (uCloudAlt.y - uCloudAlt.x) * 0.16;
      for (int k = 1; k <= 5; ++k) {
        float tt = ls * float(k) * (0.6 + 0.4 * float(k) / 5.0);
        ld += cloudDensity(xz + uSunDir.xz * tt, al + uSunDir.y * tt, 3) * ls;
      }
      const float kExt = 0.012;                         // per metre at full density
      float ms2 = (uSunDir.y * (uRadiusM + a0) + t * sd) / (uRadiusM + al);
      vec3  sunHere = hitsPlanet(al, ms2) ? vec3(0.0) : uSunCol * exp(-sunDepth(al, ms2) * coeffs);
      // Light inside a cloud is scattered many times: each bounce reaches
      // deeper and forgets more of where the sun is.
      float tau = ld * kExt;
      float hgt = (al - uCloudAlt.x) / (uCloudAlt.y - uCloudAlt.x);
      float e = 0.55 * exp(-tau) * ph + 0.30 * exp(-0.22 * tau) + 0.14 * exp(-0.04 * tau);
      e *= mix(0.55, 1.0, 1.0 - exp(-dn * 4.0 - tau * 1.5));      // thin edges facing the eye are darker
      vec3  L = sunHere * e + uSkyAmb * (0.55 + 0.45 * hgt) + sunHere * max(uSunDir.y, 0.0) * 0.05 * (1.0 - hgt);
      float a = 1.0 - exp(-dn * kExt * dt);
      C += Tc * a * L * white;
      tSum += Tc * a * t; wSum += Tc * a;
      Tc *= 1.0 - a;
    }
    if (wSum > 1e-4) {
      // the air between here and the cloud: it fades toward the sky near the horizon
      float tc = tSum / wSum;
      float odc = 0.0;
      for (int i = 0; i < 6; ++i) odc += dens(altAt(a0, mu, tc * (float(i) + 0.5) / 6.0));
      odc *= tc / 6.0 / uThickM;
      vec3  f = exp(-odc * coeffs);
      float cov = 1.0 - Tc;
      rgb = air * (1.0 - cov * dot(f, vec3(0.299, 0.587, 0.114))) + C * f;
      alpha = 1.0 - (1.0 - alpha) * Tc;
    }
  }
  FragColor = vec4(rgb, alpha);
}
