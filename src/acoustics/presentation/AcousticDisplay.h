#pragma once
#include "AcousticModel.h"
#include <cstdint>
#include <vector>
struct AcousticDisplayOptions {
  float minDb = 60, maxDb = 120;
  int blurRadius = 4;
  float sigma = 2;
};
// Legacy 20-byte header + uint8 texture. dB here is a relative display scale
// only.
class AcousticDisplay {
public:
  static std::vector<uint8_t>
  packLegacy(const AcousticResult &, const AcousticDisplayOptions &options = {},
             const RayOptions &control = {});
};
