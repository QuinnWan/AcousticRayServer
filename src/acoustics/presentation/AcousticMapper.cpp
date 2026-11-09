#include "AcousticMapper.h"
#include "AcousticDisplay.h"
#include "AcousticModel.h"
#include "OceanEnvironment.h"
// Compatibility facade. New integrations should call AcousticModel and retain
// its raw result.
std::vector<uint8_t>
AcousticMapper::computeAndPack(int nz, int nr, int na, double depth,
                               double range, double sourceDepth, double lng,
                               double lat, double frequency,
                               TerrainReader &terrain, float lo, float hi) {
  OceanEnvironment ocean;
  AcousticRequest q;
  q.depthCount = nz;
  q.rangeCount = nr;
  q.azimuthCount = na;
  q.maxDepth = depth;
  q.maxRange = range;
  q.sourceDepth = sourceDepth;
  q.longitude = lng;
  q.latitude = lat;
  q.frequencyHz = frequency;
  return AcousticDisplay::packLegacy(AcousticModel().solve(q, ocean, terrain),
                                     {lo, hi, 4, 2});
}
