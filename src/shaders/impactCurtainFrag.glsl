#version 460 core
// The curtain (impactCurtainVert): a layer of rock dust lit as a layer of
// particles, torn by a fixed pattern on the sheet itself, so a tear is drawn
// out into a ray along with the rock.
in vec3  vN;
in vec3  vV;
in float vTau;
in vec3  vEmit;
in vec3  vSunC;
in vec3  vSunD;
in vec2  vUV;
in float vA;
in vec3  vFrom;
uniform vec3  uAlbedo;
uniform mat3  uToBody0;      // world = this x body, at contact
uniform vec3  uSite;
uniform float uWide;
uniform sampler2D uPic;
uniform float uPicOn;
#include "impact_rock.glsl"

uniform float uSeed;
uniform sampler3D uBillow;
out vec4 FragColor;
void main() {
  if (vA < 1e-3) discard;
  vec3 N = normalize(vN), Vd = normalize(-vV);
  float mu = abs(dot(N, Vd));
  // tears: a fixed pattern on the sheet, pushed about by a wider one so its
  // rays are not evenly spaced
  float w  = texture(uBillow, vec3(vUV.x * 1.0, vUV.y * 5.0, uSeed + 0.5)).r;
  vec2 uv = vUV + vec2(0.18, 0.05) * (w - 0.5);
  float b  = texture(uBillow, vec3(uv.x * 3.0, uv.y * 19.0, uSeed)).r;
  float b2 = texture(uBillow, vec3(uv.x * 8.0, uv.y * 57.0, uSeed * 1.7 + 0.3)).r;
  // and the ground it came from: what it is made of and how much of it there is
  vec3 dirG = normalize(uSite + (normalize(vFrom) - uSite) * uWide);
  float lumG;
  vec3 rock = rockAt(transpose(uToBody0) * dirG, uAlbedo, lumG);
  float meanL = max(dot(uAlbedo, vec3(0.299, 0.587, 0.114)), 0.05);
  float rag = smoothstep(0.28, 0.72, 0.55 * b + 0.3 * b2 + 0.15 * clamp(lumG / meanL, 0.0, 2.0));
  float tau = vTau * rag / max(mu, 0.08);                 // longer through it seen edge on
  float a = (1.0 - exp(-tau)) * vA;
  if (a < 2e-3) discard;
  // Lit as a layer of particles (Lommel-Seeliger) on the side the light is on;
  // from the other side, what the dust lets through scattered forward.
  float mu0 = dot(N, vSunD), side = dot(N, Vd);
  float m0 = abs(mu0);
  float refl = mu0 * side > 0.0 ? 2.0 * m0 / (m0 + max(mu, 1e-3)) * 0.5
                                : 0.45 * exp(-0.5 * vTau * rag / max(m0, 0.1)) + 0.05;
  vec3 col = rock * vSunC * refl * 0.6 + vEmit;
  FragColor = vec4(col * a, a);
}
