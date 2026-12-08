#pragma once
#include <cstdint>
#include <vector>

// A tree built from a few dozen numbers, after Weber & Penn (1995): a curved,
// tapering trunk, branches placed along it level by level, leaves on the last.
// Leaves are stored in a shuffled order, each with its rank in that order, so
// drawing the first part of the list is an even thinning of the whole crown.
constexpr int kTreeSpecies = 5;      // coldest to warmest: spruce, small-leaved, big-leaved, palm; then a bush
constexpr int kTreeClimates = 4;     // the ones the climate chooses between
constexpr int kTreeVerts   = 13;     // floats a vertex: position, normal, four values, a direction

struct TreeMesh {
  std::vector<float>    v;
  std::vector<unsigned> idx;          // trunk, then main branches, then twigs, then leaves
  int   nTrunk{0}, nMain{0}, nStem{0};   // index counts up to and including each
  int   cards{0};                     // leaf cards, six indices each
  float height{1.0f}, crownY{0.5f}, crownR{1.0f};
  float boundY{0.5f}, boundR{1.0f};   // a ball holding the whole tree: centre height, radius
};

TreeMesh BuildTree(int species, uint32_t seed);
