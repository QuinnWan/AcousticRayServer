#pragma once
#include "RaySolver.h"
#include <algorithm>
#include <stdexcept>
#include <string>
#include <vector>
// Validated piecewise-linear, horizontally layered profile; no extrapolation.
class DataSSP : public SSP {
public:
  DataSSP(const std::vector<double> &depths, const std::vector<double> &speeds);
  explicit DataSSP(const std::string &filepath);
  double getC(double z) const override;
  double getGradientZ(double z) const override;
  // 返回剖面首个有效深度。
  double minDepth() const override { return m_depths.front(); }
  // 返回剖面最后一个有效深度。
  double maxDepth() const override { return m_depths.back(); }

private:
  std::vector<double> m_depths, m_speeds;
};
class BottomProfile {
public:
  BottomProfile(const std::vector<double> &ranges,
                const std::vector<double> &depths);
  double getDepth(double range) const;
  double getSlope(double range) const;
  double nextRangeKnot(double range) const;
  // 返回海底剖面的最大覆盖距离。
  double maxRange() const { return m_ranges.back(); }

private:
  std::vector<double> m_ranges, m_depths;
};
