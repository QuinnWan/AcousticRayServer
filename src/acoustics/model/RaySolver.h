#pragma once
#include <algorithm>
#include <chrono>
#include <cmath>
#include <functional>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>
struct RayState {
  double r = 0, z = 0, pr = 0, pz = 0, weight = 1;
  double pathLength = 0, travelTime = 0;
};
class SSP {
public:
  virtual ~SSP() = default;
  virtual double getC(double z) const = 0;
  // 返回声速剖面的默认最浅深度。
  virtual double minDepth() const { return 0; }
  // 返回声速剖面的默认最大深度。
  virtual double maxDepth() const {
    return std::numeric_limits<double>::infinity();
  }
  // 返回可由声速函数估计的垂向梯度。
  virtual double getGradientZ(double z) const {
    double lo = std::max(minDepth(), z - 1e-3),
           hi = std::min(maxDepth(), z + 1e-3);
    return (getC(hi) - getC(lo)) / (hi - lo);
  }
};
class MunkSSP : public SSP {
public:
  double getC(double z) const override;
};
class BottomProfile;
struct ComputationTimeout : std::runtime_error {
  using std::runtime_error::runtime_error;
};
struct ComputationCancelled : std::runtime_error {
  using std::runtime_error::runtime_error;
};
struct ComputationLimit : std::runtime_error {
  using std::runtime_error::runtime_error;
};
struct RayOptions {
  size_t maxSteps = 200000;
  double maxPathLength = 400000;
  // Explicit ideal boundary by default; this is an energy factor, not
  // amplitude.
  double bottomEnergyRetention = 1;
  std::chrono::steady_clock::time_point deadline =
      std::chrono::steady_clock::time_point::max();
  std::function<bool()> cancelled;
};
// 拒绝超出射线计算预算的选项。
inline void checkComputation(const RayOptions &options) {
  if (options.cancelled && options.cancelled())
    throw ComputationCancelled("Acoustic computation cancelled");
  if (std::chrono::steady_clock::now() > options.deadline)
    throw ComputationTimeout("Acoustic computation deadline exceeded");
}
enum class RayTermination {
  RangeReached,
  ProfileCoverage,
  Land,
  Backward,
  EnergyCutoff,
  PathLimit
};
struct RayTrace {
  std::vector<RayState> states;
  RayTermination termination = RayTermination::RangeReached;
};
class RaySolver {
public:
  RaySolver(const SSP *ssp, const BottomProfile *bottom);
  std::vector<RayState> traceRay(double depth, double angle, double range,
                                 double step) const;
  RayTrace trace(double depth, double angle, double range, double step,
                 const RayOptions &options = {}) const;

private:
  const SSP *m_ssp;
  const BottomProfile *m_bottom;
  RayState stepRK4(const RayState &state, double ds) const;
  void getDerivatives(const RayState &, double &, double &, double &,
                      double &) const;
};
