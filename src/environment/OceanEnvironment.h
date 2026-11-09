#pragma once
#include <array>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

// All distances/depths in metres, geographic coordinates in degrees; depth
// positive down.
enum class OceanField { Temperature, Salinity, Density, SoundSpeed };
struct OceanDataError : std::runtime_error {
  int status;
  // 保存 HTTP 可映射状态和海洋数据错误说明。
  OceanDataError(int code, const std::string &message)
      : std::runtime_error(message), status(code) {}
};
struct OceanDataset {
  std::vector<double> depth, lat, lon;
  std::array<std::vector<float>, 4> fields;
};
struct SoundSpeedProfile {
  std::vector<double> depths, speeds;
  int period = 0;
  std::string source;
};
class OceanEnvironment {
public:
  explicit OceanEnvironment(std::string directory = {});
  ~OceanEnvironment();
  OceanEnvironment(const OceanEnvironment &) = delete;
  OceanEnvironment &operator=(const OceanEnvironment &) = delete;
  static int periodForDate(const std::string &value);
  std::shared_ptr<const OceanDataset> load(int period) const;
  std::vector<int> periods() const;
  // Missing data stays NaN; outside coverage is an error. No vertical
  // extrapolation.
  double sample(OceanField field, int period, double longitude, double latitude,
                double depth) const;
  SoundSpeedProfile soundSpeedProfile(int period, double longitude,
                                      double latitude) const;

private:
  struct Impl;
  std::unique_ptr<Impl> impl;
};
