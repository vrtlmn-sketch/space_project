#version 460 core
// A ring torn about by a collision (collision.cpp): a sheet of points that
// orbit, drawn with the ring's own look. Each point knows how far across the
// ring it was (u), so ringlets and gaps go with the matter; where the sheet is
// stretched it is thinner, where it ran into the planets it is gone.
layout(std430, binding = 14) readonly buffer RingWas  { int rWas[]; };
layout(std430, binding = 15) readonly buffer RingNow  { int rNow[]; };
layout(std430, binding = 16) readonly buffer RingFrom { vec4 rFrom[]; };
// How far each row has slid round against the first one (inner rows orbit
// faster): column j of row i is the point j + shift there. Joined by where they
// started, the triangles were wound round the ring after a few orbits and every
// pixel was covered many times over, a flat opaque sheet.
layout(std430, binding = 17) readonly buffer RingShift { int rShift[]; };

uniform mat4  uProj;
uniform mat3  uViewRot;
uniform vec3  uCom;       // the common centre of mass, camera-relative (AU)
uniform float uUnit;      // AU a sim unit
uniform float uBox;       // sim units of a full int16
uniform float uMixT;
uniform int   uFirst, uNR, uNT, uRow0;

out vec3  vPos;
out vec3  vNormal;
out float vU;
out float vThin;
out float vFlat;          // 1: still a flat sheet; 0: torn into a cloud of pieces
out float vSun;           // the star's light that reaches it through the debris
out float vDust;          // how much it is coated by the debris it went through
out float vHeat;          // its heat, K

// Eight int16 a point (collision.cpp kRingRec): x y z life, then sunlight, dust, heat / 2.
vec4 rd(int i, bool now) {
    int a = now ? rNow[i * 4] : rWas[i * 4], b = now ? rNow[i * 4 + 1] : rWas[i * 4 + 1];
    return vec4(bitfieldExtract(a, 0, 16), bitfieldExtract(a, 16, 16), bitfieldExtract(b, 0, 16), bitfieldExtract(b, 16, 16)) / 32767.0;
}
vec3 rx(int i, bool now) {
    int a = now ? rNow[i * 4 + 2] : rWas[i * 4 + 2], b = now ? rNow[i * 4 + 3] : rWas[i * 4 + 3];
    return vec3(bitfieldExtract(a, 0, 16) / 32767.0, bitfieldExtract(a, 16, 16) / 32767.0, float(bitfieldExtract(b, 0, 16)) * 2.0);
}
int phys(int i, int j) {
    int ci = clamp(i, 0, uNR - 1);
    return uFirst + ci * uNT + (((j + rShift[uRow0 + ci]) % uNT) + uNT) % uNT;
}
vec4 at(int i, int j) {
    int k = phys(i, j);
    vec4 p = mix(rd(k, false), rd(k, true), uMixT);
    return vec4(p.xyz * uBox, p.w);
}
vec3 at0(int i, int j) { return rFrom[uFirst + clamp(i, 0, uNR - 1) * uNT + ((j % uNT) + uNT) % uNT].xyz; }

void main()
{
    // Six corners a quad, quads row by row: (0,0) (0,1) (1,0), (0,1) (1,1) (1,0).
    int q = gl_VertexID / 6, c = gl_VertexID - q * 6;
    int i = q / uNT + ((c == 2 || c >= 4) ? 1 : 0);
    int j = q - (q / uNT) * uNT + ((c == 1 || c == 3 || c == 4) ? 1 : 0);
    int self = phys(i, j);
    // Where it started, the neighbours it started beside: what its stretch is measured against.
    int si = (self - uFirst) / uNT, sj = self - uFirst - si * uNT;
    vec4 p = at(i, j);
    // How much of the matter round here is still there. A point that ran into
    // the planets stopped where it died: it is drawn where its living
    // neighbours are, or the sheet would stretch out to it in a long spike.
    float alive = 0.0, n = 0.0;
    vec3 mid = vec3(0.0);
    for (int a = -2; a <= 2; ++a) for (int b = -2; b <= 2; ++b) {
        vec4 q = at(i + a, j + b);
        alive += q.w; n += 1.0;
        if (q.w > 0.5 && abs(a) <= 1 && abs(b) <= 1) mid += q.xyz;
    }
    float liveNear = 0.0;
    for (int a = -1; a <= 1; ++a) for (int b = -1; b <= 1; ++b) liveNear += at(i + a, j + b).w;
    if (p.w < 0.5) {
        if (liveNear < 0.5) { gl_Position = vec4(2.0, 2.0, 2.0, 1.0); vPos = vec3(0.0); vNormal = vec3(0.0, 1.0, 0.0); vU = 0.0; vThin = 0.0; vFlat = 1.0; vSun = 1.0; vDust = 0.0; vHeat = 0.0; return; }
        p.xyz = mid / liveNear;
    }
    vec4 pu = at(i + 1, j), pd = at(i - 1, j), pr = at(i, j + 1), pl = at(i, j - 1);
    vec3 tU = (pu.w > 0.5 ? pu.xyz : p.xyz) - (pd.w > 0.5 ? pd.xyz : p.xyz);
    vec3 tT = (pr.w > 0.5 ? pr.xyz : p.xyz) - (pl.w > 0.5 ? pl.xyz : p.xyz);
    vec3 sU = at0(si + 1, sj) - at0(si - 1, sj), sT = at0(si, sj + 1) - at0(si, sj - 1);
    vec3 nn = cross(tT, tU), n0 = cross(sT, sU);
    float A = length(nn), A0 = length(n0);
    float share = smoothstep(0.55, 0.95, alive / n) * p.w;
    vThin = clamp(A0 / max(A, 1e-12), 0.0, 3.0) * share;
    vNormal = A > 0.0 ? nn / A : n0 / max(A0, 1e-12);
    // Stretched, squeezed or turned away from its plane, the matter is no
    // longer a flat layer: seen edge on it does not thicken into a wall.
    float strain = max(A / max(A0, 1e-12), A0 / max(A, 1e-12));
    vFlat = A > 0.0 ? exp(-1.5 * (strain - 1.0)) * smoothstep(0.85, 0.99, abs(dot(vNormal, n0 / max(A0, 1e-12)))) : 0.0;
    vPos = uCom + p.xyz * uUnit;
    vU = rFrom[self].w;
    vec3 e = mix(rx(self, false), rx(self, true), uMixT);
    vSun = e.x; vDust = e.y; vHeat = e.z;
    gl_Position = uProj * vec4(uViewRot * vPos, 1.0);
}
