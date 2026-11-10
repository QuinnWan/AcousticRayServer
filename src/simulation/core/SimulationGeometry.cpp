#include "SimulationGeometry.h"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace simulation {
namespace {
constexpr double pi = 3.14159265358979323846;
constexpr double toRadians = pi / 180.;
constexpr double toDegrees = 180. / pi;
constexpr double earthRadiusMeters = 6371008.8;

// 拒绝不可表示的地理位置和负深度。
void validate(const Position &position) {
  if (!std::isfinite(position.longitude) ||
      !std::isfinite(position.latitude) ||
      !std::isfinite(position.depth) ||
      position.longitude < -180 || position.longitude > 180 ||
      position.latitude < -90 || position.latitude > 90 ||
      position.depth < 0)
    throw std::invalid_argument("Invalid geographic position");
}
} // namespace

// 采用球面正算处理长距离移动和跨越日期变更线。
Position advancePosition(const Position &start, double eastMetersPerSecond,
                         double northMetersPerSecond,
                         double verticalMetersPerSecond, double seconds) {
  validate(start);
  if (!std::isfinite(eastMetersPerSecond) ||
      !std::isfinite(northMetersPerSecond) ||
      !std::isfinite(verticalMetersPerSecond) || !std::isfinite(seconds) ||
      seconds < 0)
    throw std::invalid_argument("Invalid geographic motion");
  Position result = start;
  auto horizontal = std::hypot(eastMetersPerSecond, northMetersPerSecond);
  if (horizontal > 0 && seconds > 0) {
    auto latitude = start.latitude * toRadians;
    auto longitude = start.longitude * toRadians;
    auto bearing = std::atan2(eastMetersPerSecond, northMetersPerSecond);
    auto angle = horizontal * seconds / earthRadiusMeters;
    auto sine = std::sin(latitude) * std::cos(angle) +
                std::cos(latitude) * std::sin(angle) * std::cos(bearing);
    auto destinationLatitude = std::asin(std::clamp(sine, -1., 1.));
    auto destinationLongitude = longitude +
        std::atan2(std::sin(bearing) * std::sin(angle) * std::cos(latitude),
                   std::cos(angle) - std::sin(latitude) *
                                         std::sin(destinationLatitude));
    result.latitude = destinationLatitude * toDegrees;
    result.longitude = std::remainder(destinationLongitude * toDegrees, 360.);
  }
  result.depth += verticalMetersPerSecond * seconds;
  validate(result);
  return result;
}

// 使用 Haversine 中心角，避免跨日期变更线时经差造成假长距离。
double geographicDistanceMeters(const Position &a, const Position &b) {
  validate(a);
  validate(b);
  auto latA = a.latitude * toRadians, latB = b.latitude * toRadians;
  auto deltaLat = (b.latitude - a.latitude) * toRadians;
  auto deltaLon = std::remainder(b.longitude - a.longitude, 360.) * toRadians;
  auto sineLat = std::sin(deltaLat / 2);
  auto sineLon = std::sin(deltaLon / 2);
  auto haversine = sineLat * sineLat +
                   std::cos(latA) * std::cos(latB) * sineLon * sineLon;
  auto central = 2 * std::asin(std::sqrt(std::clamp(haversine, 0., 1.)));
  return std::hypot(central * earthRadiusMeters, b.depth - a.depth);
}
} // namespace simulation
