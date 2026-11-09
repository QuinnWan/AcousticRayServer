#pragma once
#include <cstdint>
#include <vector>
class TerrainReader;
// Legacy facade. New consumers should use AcousticModel for unquantized output.
class AcousticMapper {
public:
  std::vector<uint8_t> computeAndPack(int depthNum, int disNum, int angleNum,
                                      double maxDepth, double maxRange,
                                      double sourceDepth, double sourceLng,
                                      double sourceLat, double frequency,
                                      TerrainReader &terrainReader,
                                      float vMin = 60, float vMax = 120);
};
