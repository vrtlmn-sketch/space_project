#version 460 core
// A far tree: one flat piece turned to the eye, carrying a photograph of the
// real tree taken when the site was built. Which of the photographs (taken
// from sixteen directions) is decided here; the fragment shader lights it.
layout (location = 4) in vec4 iPos;      // site position of the foot, w = seed
layout (location = 5) in vec4 iPar;      // scale, turn, shade, width

uniform vec3  uCamSite;
uniform mat3  uView;
uniform mat4  uProj;
uniform float uRadiusM;
uniform int   uDepthOnly;
uniform mat4  uShadowMat;
uniform vec3  uFaceDir;       // shadow maps: toward the sun
uniform vec4  uImp;           // the photographed ball: centre height, radius
uniform vec2  uFarFade;       // where the far trees (landFarTreeVert) take over: start, end (metres)
uniform vec2  uFade;          // where this takes over from the real tree: start, end (metres)
uniform float uFastT;         // 1 = leave out a piece none of whose pixels would be kept

out vec3 vRel;
out vec2 vUV;
flat out vec4 vSel;           // which side view (0..12, fractional), which view from above, how much from above, turn
flat out vec3 vR, vU, vF;
flat out vec2 vTint;          // shade, distance
flat out vec2 vFar;           // -1 (the kind is in uLayer), how much of it is there

vec3 turn(vec3 p, float a) { float c = cos(a), s = sin(a); return vec3(c * p.x + s * p.z, p.y, -s * p.x + c * p.z); }

void main() {
  vec2  corner = vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1)) * 2.0 - 1.0;
  float sc = iPar.x;
  vec3  c  = iPos.xyz + vec3(0.0, uImp.x * sc, 0.0);
  vec3  to = uDepthOnly == 1 ? uFaceDir : normalize(uCamSite - c);
  float hl = max(length(to.xz), 1e-4);
  float el = atan(to.y, hl);
  float ec = clamp(el, 0.0, 1.05);
  vec2  h  = to.xz / hl;
  vec3  f  = vec3(h.x * cos(ec), sin(ec), h.y * cos(ec));
  vec3  r  = normalize(vec3(f.z, 0.0, -f.x));
  vec3  u  = cross(f, r);
  vec3  wp = c + (r * corner.x * iPar.w + u * corner.y) * uImp.y * sc;

  vec3  l  = turn(vec3(h.x, 0.0, h.y), -iPar.y);
  float la = fract(atan(l.z, l.x) / 6.2831853);
  vSel = vec4(la * 12.0, 12.0 + mod(floor(la * 4.0 + 0.5), 4.0), smoothstep(0.42, 0.78, el), iPar.y);
  vR = r; vU = u; vF = f;
  vTint = vec2(iPar.z, length(iPos.xz - uCamSite.xz));
  vFar  = vec2(-1.0, uDepthOnly == 1 ? 1.0 : 1.0 - smoothstep(uFarFade.x, uFarFade.y, vTint.y));
  vUV = corner * 0.5 + 0.5;
  // Nearer than where the photograph starts to come in, or past where it has
  // gone out, every pixel of it is thrown away: and close by that is a piece
  // hundreds of pixels tall.
  if (uFastT > 0.5 && uDepthOnly == 0 && (vTint.y <= uFade.x || vFar.y <= 0.0)) { vRel = vec3(0.0); gl_Position = vec4(2.0, 2.0, 2.0, 1.0); return; }

  vec2  dxz = wp.xz - uCamSite.xz;
  float rr  = min(length(dxz), uRadiusM * 0.98);
  float drop = uRadiusM - sqrt(uRadiusM * uRadiusM - rr * rr);
  vRel = vec3(dxz.x, wp.y - uCamSite.y - drop, dxz.y);
  if (uDepthOnly == 1) gl_Position = uShadowMat * vec4(vRel, 1.0);
  else                 gl_Position = uProj * vec4(uView * vRel, 1.0);
}
