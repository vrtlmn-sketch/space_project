#pragma once
#include <string>
#include <vector>
#include "universeGen.h"

// A real galaxy: the same recipe a generated one has, but with its place, size
// and tilt from a catalogue and its shape from its Hubble type. The file is
// made by tools/real_galaxies.py.
struct RealGalaxy {
  GalaxyDesc  desc;
  std::string name, about;
  float       light{1.0f};          // how bright its surface is against a large spiral's
  float       temperature{4500.0f};
  CloudLook   look;                 // what its type says about dust and gas
};

// Read once per path and kept. Empty if the file is missing or broken.
const std::vector<RealGalaxy>& LoadGalaxyCatalog(const std::string& path);
