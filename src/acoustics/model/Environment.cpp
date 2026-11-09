#include "Environment.h"
#include <cmath>
#include <fstream>
#include <sstream>
namespace {
// 校验剖面轴单调性及对应物理数值。
void validate(const std::vector<double> &axis,
              const std::vector<double> &values, bool speed) {
  if (axis.size() < 2 || axis.size() != values.size())
    throw std::invalid_argument(
        "Profile needs at least two matching coordinates and values");
  for (size_t i = 0; i < axis.size(); ++i)
    if (!std::isfinite(axis[i]) || axis[i] < 0 ||
        (i && axis[i] <= axis[i - 1]) || !std::isfinite(values[i]) ||
        (speed ? values[i] <= 0 : values[i] < 0))
      throw std::invalid_argument("Invalid profile coordinates or values");
}
// 在覆盖范围内执行分段线性插值。
double interpolate(const std::vector<double> &a, const std::vector<double> &v,
                   double x) {
  if (!std::isfinite(x) || x < a.front() || x > a.back())
    throw std::out_of_range("Profile query outside coverage");
  auto i = std::upper_bound(a.begin(), a.end(), x);
  size_t j = i == a.end() ? a.size() - 2 : size_t(i - a.begin() - 1);
  return v[j] + (v[j + 1] - v[j]) * (x - a[j]) / (a[j + 1] - a[j]);
}
} // namespace
// 从深度和声速数组建立已校验剖面。
DataSSP::DataSSP(const std::vector<double> &d, const std::vector<double> &c)
    : m_depths(d), m_speeds(c) {
  validate(d, c, true);
}
// 解析文本声速剖面并校验各行。
DataSSP::DataSSP(const std::string &path) {
  std::ifstream file(path);
  if (!file)
    throw std::runtime_error("Cannot open SSP: " + path);
  std::string line;
  while (std::getline(file, line)) {
    std::istringstream in(line);
    in >> std::ws;
    if (in.eof() || in.peek() == '#')
      continue;
    double z, c;
    if (!(in >> z >> c))
      throw std::invalid_argument("Malformed SSP row");
    m_depths.push_back(z);
    m_speeds.push_back(c);
  }
  validate(m_depths, m_speeds, true);
}
// 插值得到指定深度的声速。
double DataSSP::getC(double z) const {
  return interpolate(m_depths, m_speeds, z);
}
// 返回当前剖面区间的声速垂向梯度。
double DataSSP::getGradientZ(double z) const {
  if (!std::isfinite(z) || z < m_depths.front() || z > m_depths.back())
    throw std::out_of_range("SSP gradient outside coverage");
  auto it = std::upper_bound(m_depths.begin(), m_depths.end(), z);
  size_t i = it == m_depths.end() ? m_depths.size() - 2
                                  : size_t(it - m_depths.begin() - 1);
  return (m_speeds[i + 1] - m_speeds[i]) / (m_depths[i + 1] - m_depths[i]);
}
// 从距离和水深数组建立海底剖面。
BottomProfile::BottomProfile(const std::vector<double> &r,
                             const std::vector<double> &d)
    : m_ranges(r), m_depths(d) {
  validate(r, d, false);
}
// 插值得到指定距离处的水深。
double BottomProfile::getDepth(double r) const {
  return interpolate(m_ranges, m_depths, r);
}
// 返回当前海底剖面区间的坡度。
double BottomProfile::getSlope(double r) const {
  if (!std::isfinite(r) || r < m_ranges.front() || r > m_ranges.back())
    throw std::out_of_range("Bottom slope outside coverage");
  auto i = std::upper_bound(m_ranges.begin(), m_ranges.end(), r);
  size_t j = i == m_ranges.end() ? m_ranges.size() - 2
                                 : size_t(i - m_ranges.begin() - 1);
  return (m_depths[j + 1] - m_depths[j]) / (m_ranges[j + 1] - m_ranges[j]);
}

// 查找当前距离之后的下一个海底控制点。
double BottomProfile::nextRangeKnot(double r) const {
  auto it = std::upper_bound(m_ranges.begin(), m_ranges.end(), r + 1e-8);
  return it == m_ranges.end() ? m_ranges.back() : *it;
}
