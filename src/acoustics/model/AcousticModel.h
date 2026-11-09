#pragma once
#include "RaySolver.h"
#include <cstdint>
#include <string>
#include <vector>
class OceanEnvironment;
class TerrainReader;
struct AcousticRequest {
  int depthCount = 251, rangeCount = 1001, azimuthCount = 18,
      raysPerAzimuth = 360;
  double maxDepth = 2000, maxRange = 10000, sourceDepth = 200, longitude = 120,
         latitude = 18, frequencyHz = 1000;
  int period = 0;
  double rayStep = 10, bottomEnergyRetention = 1;
  double minLaunchAngle = -30, maxLaunchAngle = 30;
  RayOptions control;
  void validate() const;
};
struct AcousticResult {
  AcousticRequest request;
  // Indexed [azimuth][depth][range], endpoints included on depth/range axes.
  // Angular-average ray energy residence per 2D cell area, unit 1/metre.
  // Uncalibrated, incoherent geometric-ray diagnostic, NOT SPL or transmission
  // loss.
  std::vector<float> rayDensity;
  std::vector<uint8_t> valid;
  std::string quantity = "relative_ray_energy_density", unit = "m^-1", source;
  std::vector<double> profileDepths, profileSpeeds;
  size_t coverageTerminations = 0, otherTerminations = 0;
};
class AcousticModel {
public:
  AcousticResult solve(const AcousticRequest &, const OceanEnvironment &,
                       TerrainReader &) const;
};
