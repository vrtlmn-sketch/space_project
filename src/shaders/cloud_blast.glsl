// What a blast does to a planet's cloud deck (impact.cpp, collision::Dress;
// uploaded with the craters in renderMesh, and by the ground view). Shared by
// the globe (defaultFrag) and the ground view (landCompositeFrag), so the two
// show the same clouds moved the same way.
//
// Nothing is made: the deck is READ from where its cloud was before the air
// moved it. Air behind the shock front is pushed outward and comes back in the
// suction behind it, so cloud piles up at the front and thins behind it. In the
// cool suction a condensation ring appears where the air is humid (the white
// ring round a large explosion), and over ground zero the fireball and the air
// rising after it leave a hole.
uniform int  uBlastN;
uniform vec4 uBlastA[4];   // ground zero (unit, in the frame the deck is read in), the front's angle from it (rad)
uniform vec4 uBlastB[4];   // how far the air is pushed at most (rad), the pressure pulse's length (rad), hole radius (rad), condensation ring (0..1)

// n: unit direction asked about. Returns where to read the deck from.
// dens: what the deck read there is multiplied by (piled up or thinned, and the hole);
// add:  the condensation ring's cloud.
vec3 blastWarp(vec3 n, out float dens, out float add) {
  dens = 1.0; add = 0.0;
  for (int i = 0; i < uBlastN; ++i) {
    vec3  g  = uBlastA[i].xyz;
    float c  = clamp(dot(n, g), -1.0, 1.0);
    float th = 2.0 * asin(min(0.5 * length(n - g), 1.0));   // acos loses everything under a few hundred metres
    float F  = uBlastA[i].w, D = uBlastB[i].x, W = max(uBlastB[i].y, 1e-6);
    float hole = uBlastB[i].z;
    if (hole > 0.0) dens *= smoothstep(0.55 * hole, hole, th);
    float x = F - th;                                // how far behind the front, rad
    if (x <= 0.0 || x > 8.0 * W) continue;
    // Pushed out by d(x): nothing at the front, most a pulse length behind, back
    // again further in. d' > -1 everywhere (D < W), so the deck never folds over.
    float u = x / W;
    float d  = D * u * exp(1.0 - u);
    float dd = D / W * exp(1.0 - u) * (1.0 - u);    // d(d)/dx
    vec3  t  = n - g * c;
    float tl = length(t);
    if (tl > 1e-6) n = normalize(n * cos(d) - (t / tl) * sin(d));
    dens *= clamp(1.0 + dd, 0.25, 2.5);               // piled up at the front, thinner behind
    add  += uBlastB[i].w * exp(-pow((u - 1.6) / 0.45, 2.0));
  }
  return n;
}
