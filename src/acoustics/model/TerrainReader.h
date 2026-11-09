#pragma once
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>
class GDALDataset;
class TerrainReader {
public:
  explicit TerrainReader(const std::string &filepath);
  ~TerrainReader();
  TerrainReader(const TerrainReader &) = delete;
  TerrainReader &operator=(const TerrainReader &) = delete;
  std::vector<uint8_t> getTerrainBinary(double lng_min, double lng_max,
                                        double lat_min, double lat_max);
  // Missing coverage and read errors are errors, never synthetic deep water.
  std::vector<double> extractProfile(double longitude, double latitude,
                                     double azimuth,
                                     const std::vector<double> &ranges);
  double getMaxDepthArea(double longitude, double latitude, double radius);

private:
  std::string m_filepath;
  GDALDataset *m_poDataset = nullptr;
  double m_gt[6]{}, m_inv_gt[6]{};
  std::mutex m_mutex;
};
