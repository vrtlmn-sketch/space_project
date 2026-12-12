#pragma once
#include <cstdint>

// A cloud's OWN look. Every setting here is also a project setting (Rendering
// Settings); a cloud that has not been given a value of its own for one of
// them draws with the project's, so a project made before this existed looks
// exactly as it did and the project sliders still move every cloud that has
// not been set apart. Only what was changed is stored and saved.
//
// These are all the cloud SHADER's inputs, already uploaded once per cloud, so
// two clouds drawing with different values costs nothing extra per frame.
// Exposure, bloom, spikes and the sky act on the finished picture and cannot
// be per cloud; they stay with the project.
struct CloudLook {
  enum Key {
    DustStrength, DustCoverage, DustContrast, DustClumpScale, DustReddening, DustDarkest, DustSettle,
    StarLumSpread, StarSize, ResolvedCut, PopColour,
    HazeStrength, HazeSize, GasStrength,
    FarFalloff, NearStarStops,
    StarFieldOffset,      // stops ADDED to the project's Star Field vs Planets (0 = the project's)
    SpriteRefHeight,
    Depth, DustWeave, StarsFront, ArmBias, ArmLight, Knots, LaneThin, CoreGlow, Grain, LaneJoin, GlowJoin, DustFlat, DustTear, PointSharp,                // how fast its light falls with distance from the camera (0 = not at all)
    Count
  };
  uint32_t mask{0};
  float    v[Count]{};

  bool  has(int k) const { return (mask >> k) & 1u; }
  bool  any() const      { return mask != 0; }
  void  set(int k, float x) { v[k] = x; mask |= (1u << k); }
  void  clear(int k)        { mask &= ~(1u << k); }
  void  clearAll()          { mask = 0; }
  bool  operator==(const CloudLook& o) const {
    if (mask != o.mask) return false;
    for (int k = 0; k < Count; ++k) if (has(k) && v[k] != o.v[k]) return false;
    return true;
  }
  bool  operator!=(const CloudLook& o) const { return !(*this == o); }
};

// One row per setting as the UI shows it: the inspector and the cloud creator
// draw the same list, so a setting cannot exist in one and not the other.
// fmt 0 = shown as a 0..1 dial over [lo, hi], 1 = stops.
struct CloudLookRow { const char* head; const char* label; int key; float lo, hi; int fmt; const char* tip; };
inline const CloudLookRow* CloudLookRows(int& n) {
  static const CloudLookRow rows[] = {
    { "Dust",  "Amount",        CloudLook::DustStrength,   0.0f,   2.0f,  0, "How much dust dims and reddens the light behind it." },
    { nullptr, "Patchiness",    CloudLook::DustCoverage,   0.0f,   1.0f,  0, "How broken-up the dust is (lower = more gaps)." },
    { nullptr, "Concentration", CloudLook::DustContrast,   1.0f,   4.0f,  0, "Higher packs dust into tighter, darker lanes." },
    { nullptr, "Patch Size",    CloudLook::DustClumpScale, 0.04f,  1.5f,  0, "Lane fineness. Smaller hugs the star shape more tightly." },
    { nullptr, "Reddening",     CloudLook::DustReddening,  0.0f,   4.0f,  0, "1.0 = the real Milky Way curve; 0 = dust dims without colouring." },
    { nullptr, "Darkest",       CloudLook::DustDarkest,    0.001f, 0.3f,  0, "What the thickest dust still lets through. Low = a true silhouette." },
    { nullptr, "Filaments",     CloudLook::DustWeave,      0.0f,   1.0f,  0, "Dust is carved from one pattern that runs across the whole cloud\nand is sheared along its rotation, so it forms lanes and wisps.\n0 = each puff is its own round shape." },
    { nullptr, "Stars in Front", CloudLook::StarsFront,    0.0f,   1.0f,  0, "Stars on your side of the dust are drawn over it, so the dust\nsits inside the cloud and not on top of it. 0 = dust covers every star." },
    { nullptr, "Follow Arms",   CloudLook::ArmBias,        0.0f,   1.0f,  0, "Dust, young blue stars and glowing gas gather where the stars are\ncrowded (arms, bars, knots) and thin out between. Works on any shape.\n0 = spread evenly." },
    { nullptr, "Flat Dust",     CloudLook::DustFlat,       0.0f,   1.0f,  0, "Dust in a flat galaxy lies in a thin sheet in its plane: each patch\nis drawn as a disc lying in that plane and not as a round puff, so\nseen at a tilt it is a flat stain and not a rolling cloud.\nA round cloud is left as it is. 0 = round puffs." },
    { nullptr, "Torn Edges",    CloudLook::DustTear,       0.0f,   1.0f,  0, "The edges of dust are crisp and ragged, broken by fine detail,\nand not a soft fade. 0 = soft edges." },
    { nullptr, "Settle",        CloudLook::DustSettle,     0.0f,   1.0f,  0, "Dust sinks toward the cloud's own plane, as gas does. No effect on a sphere." },
    { "Stars", "Dynamic Range", CloudLook::StarLumSpread,  0.0f,   9.2f,  0, "How far star brightness spreads: bunched together, or a few\nblazing over many faint." },
    { nullptr, "Thin Lanes",    CloudLook::LaneThin,       0.0f,   1.0f,  0, "Dust in a flat galaxy is drawn as narrow, sharp, dark threads\nand not as broad soft patches, so the starlight beside it wins.\nA round cloud is left as it is. 0 = the broad dust." },
    { nullptr, "Join Glow",     CloudLook::GlowJoin,       0.0f,   1.0f,  0, "Fainter glow laid between the puffs of glow in a flat galaxy's disc,\nalong the way it turns, so separate blobs run together into arms.\nAlso makes the disc a little brighter. 0 = none." },
    { nullptr, "Join Lanes",    CloudLook::LaneJoin,       0.0f,   1.0f,  0, "Fainter dust laid between the dark patches of a flat galaxy, along\nthe way it turns, so separate spots join into lanes. The patches\nthemselves are not changed. 0 = none." },
    { nullptr, "Core Glow",     CloudLook::CoreGlow,       0.0f,   2.0f,  0, "The middle of the cloud glows brighter and warmer, a smooth\ngold-white heart. 0 = no extra glow." },
    { nullptr, "Star Grain",    CloudLook::Grain,          0.0f,   2.0f,  0, "Extra fine star points scattered close around every star, so the\ncloud reads as grainy with stars and not as smooth glow. Points only:\nthe glow, dust and gas are not drawn again. 0 = none." },
    { nullptr, "Star Knots",    CloudLook::Knots,          0.0f,   2.0f,  0, "Tight groups of very bright young stars, most blue-white and some\npink, strung along the edges of arms, bars and other crowded places.\nA smooth cloud gets none. 0 = none." },
    { nullptr, "Arm Light",     CloudLook::ArmLight,       0.0f,   2.0f,  0, "Stars shine brighter where they are crowded and dimmer between,\nso arms, bars and knots stand out even in a full, even disc.\nA smooth cloud is left as it is. 0 = every star the same." },
    { nullptr, "Sharp Points",  CloudLook::PointSharp,     0.0f,   1.0f,  0, "Star points are tight pinpricks with a hard centre and not soft\ndots, and their brightness is spread unevenly: most are faint, a\nfew stand out and one in a hundred blazes. 0 = soft, even points." },
    { nullptr, "Star Size",     CloudLook::StarSize,       0.05f,  2.0f,  0, "Size of the sharp star points. Lower = pinpoint stars." },
    { nullptr, "Resolved",      CloudLook::ResolvedCut,    0.0f,   1.0f,  0, "How many stars draw as sharp points. Higher = fewer sharp\nstars, more smooth glow." },
    { nullptr, "Populations",   CloudLook::PopColour,      0.0f,   1.0f,  0, "An old red-yellow centre and young blue outskirts, instead\nof one colour mix everywhere." },
    { "Haze and gas", "Haze Brightness", CloudLook::HazeStrength, 0.0f, 10.0f, 0, "Smooth glow from stars too dense to see as points." },
    { nullptr, "Haze Spread",   CloudLook::HazeSize,       1.0f, 100.0f,  0, "How far that glow spreads." },
    { nullptr, "Gas Amount",    CloudLook::GasStrength,    0.0f,   2.0f,  0, "Glowing gas near hot young stars." },
    { "Brightness", "Brightness", CloudLook::StarFieldOffset, -6.0f, 6.0f, 1, "This cloud's brightness against the rest of the scene, in stops." },
    { nullptr, "Distance",      CloudLook::FarFalloff,     0.05f,  1.0f,  0, "How fast it dims once it is too far away to shrink on screen.\nHigher falls off toward black; lower keeps it lit." },
    { nullptr, "Depth",         CloudLook::Depth,          0.0f,   2.0f,  0, "How fast its star points shrink with distance from you. Near\nstars stay as they are, far ones become finer; 0 = off." },
    { nullptr, "Near Star Limit", CloudLook::NearStarStops, 0.0f, 12.0f,  1, "How much brighter one of its stars may get when you are\nright next to it." },
  };
  n = (int)(sizeof(rows) / sizeof(rows[0]));
  return rows;
}

// The key each one is saved under (a "look" object on the cloud).
inline const char* CloudLookName(int k) {
  static const char* n[CloudLook::Count] = {
    "dustStrength", "dustCoverage", "dustContrast", "dustClumpScale", "dustReddening", "dustDarkest", "dustSettle",
    "starLumSpread", "starSize", "resolvedCut", "popColour",
    "hazeStrength", "hazeSize", "gasStrength",
    "farFalloff", "nearStarStops", "starFieldOffset", "spriteRefHeight", "depth", "dustWeave", "starsFront", "armBias", "armLight", "knots", "laneThin", "coreGlow", "grain", "laneJoin", "glowJoin", "dustFlat", "dustTear", "pointSharp" };
  return (k >= 0 && k < CloudLook::Count) ? n[k] : "";
}
