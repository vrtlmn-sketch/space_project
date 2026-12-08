#version 460 core
// A tree up close: one generated mesh, placed per instance. Stems are tubes;
// each sprig of leaves is four vertices at one point, opened out here along
// its own two directions. The same shader photographs a tree for its far
// stand-in (uBake): no instance, no wind, a camera given as a matrix.
layout (location = 0) in vec3 aPos;
layout (location = 1) in vec3 aNormal;
layout (location = 2) in vec4 aA;        // stems: around, along, 0, level. Leaves: corner, size, rank
layout (location = 3) in vec3 aDir;      // leaves: the way the sprig runs
layout (location = 4) in vec4 iPos;      // site position of the foot, w = seed
layout (location = 5) in vec4 iPar;      // scale, turn, shade, width

uniform vec3  uCamSite;
uniform mat3  uView;
uniform mat4  uProj;
uniform float uRadiusM;
uniform int   uDepthOnly;
uniform mat4  uShadowMat;
uniform float uTime;
uniform vec4  uTree;          // height, crown centre height, crown radius, sprig width against its length
uniform vec3  uLod;           // distance at which thinning starts, fixed share (<= 0: by distance), extra growth
uniform int   uBake;
uniform mat4  uBakeMat;

out vec3 vRel;
out vec3 vNormal;
out vec3 vCrown;              // out from the crown's middle; its length is 1 at the crown's edge
out vec4 vInfo;               // sprig u, sprig v, shade, 1 = leaf
out vec2 vBark;
out float vSeed;
out float vDist;

vec3 turn(vec3 p, float a) { float c = cos(a), s = sin(a); return vec3(c * p.x + s * p.z, p.y, -s * p.x + c * p.z); }

void main() {
  bool leaf = aA.z > 0.0;
  vCrown = (aPos - vec3(0.0, uTree.y, 0.0)) / uTree.z;
  vInfo  = vec4(aA.x, aA.y, iPar.z, leaf ? 1.0 : 0.0);
  vSeed  = aA.w * 97.0 + iPos.w;
  vDist  = 0.0;
  if (uBake == 1) {
    vec3 p = aPos;
    if (leaf) p += (aDir * aA.x + normalize(cross(aNormal, aDir)) * aA.y * uTree.w) * aA.z * uLod.z;
    vRel = p; vNormal = aNormal; vBark = vec2(aA.x, aPos.y); vInfo.z = 0.5; vSeed = aA.w * 97.0;
    gl_Position = uBakeMat * vec4(p, 1.0);
    return;
  }
  float sc   = iPar.x;
  float dist = length(iPos.xz - uCamSite.xz);
  float share = uLod.y > 0.0 ? uLod.y : clamp(uLod.x / max(dist, 1.0), 0.05, 1.0);
  vec3  n = turn(aNormal, iPar.y);
  vec3  wide = vec3(iPar.w, 1.0, iPar.w);
  vec3  wp = turn(aPos * wide, iPar.y) * sc + iPos.xyz;
  float flutter = 0.0;
  if (leaf) {
    if (aA.w > share) { gl_Position = vec4(2.0, 2.0, 2.0, 1.0); return; }
    float grow = min(inversesqrt(share), 4.0) * uLod.z;
    vec3  d0 = turn(aDir, iPar.y);
    vec3  s0 = normalize(cross(n, d0));
    wp += (d0 * aA.x + s0 * aA.y * uTree.w) * aA.z * grow * sc;
    flutter = aA.x * 0.5 + 0.5;
  }
  // the whole tree leans with the gusts, most at the top; leaves shiver on their own
  float hgt  = clamp(aPos.y / uTree.x, 0.0, 1.2);
  vec2  wind = vec2(0.83, 0.55);
  float gust = sin(dot(iPos.xz, wind) * 0.045 - uTime * 0.9 + iPos.w) + 0.5 * sin(uTime * 1.7 + iPos.w * 3.1);
  wp.xz += wind * (0.012 * uTree.x * sc) * hgt * hgt * (0.4 + gust);
  if (leaf) wp += vec3(0.02, 0.012, 0.016) * sin(uTime * 4.1 + aA.w * 311.0 + wp.x * 0.7) * flutter * (1.0 + gust);

  vec2  dxz = wp.xz - uCamSite.xz;
  float r   = min(length(dxz), uRadiusM * 0.98);
  float drop = uRadiusM - sqrt(uRadiusM * uRadiusM - r * r);
  vec3  rel = vec3(dxz.x, wp.y - uCamSite.y - drop, dxz.y);
  vRel = rel;
  vNormal = n;
  vCrown = turn(vCrown, iPar.y);
  vBark = vec2(aA.x, aPos.y * sc);
  vDist = dist;
  if (uDepthOnly == 1) gl_Position = uShadowMat * vec4(rel, 1.0);
  else                 gl_Position = uProj * vec4(uView * rel, 1.0);
}
