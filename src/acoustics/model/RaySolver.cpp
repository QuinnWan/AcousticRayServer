#include "RaySolver.h"
#include "Environment.h"
#include <algorithm>
#include <stdexcept>
// 计算 Munk 剖面在给定深度处的声速。
double MunkSSP::getC(double z) const {
  double x = 2 * (z - 1300) / 1300;
  return 1500 * (1 + 0.00737 * (x - 1 + std::exp(-x)));
}
// 借用声速和海底剖面；调用方须保证其覆盖整个求解过程。
RaySolver::RaySolver(const SSP *ssp, const BottomProfile *bottom)
    : m_ssp(ssp), m_bottom(bottom) {
  if (!ssp || !bottom)
    throw std::invalid_argument("Null ray environment");
}
// 根据当前射线状态计算几何和动量的微分项。
void RaySolver::getDerivatives(const RayState &y, double &dr, double &dz,
                               double &dpr, double &dpz) const {
  // Trial RK stages may cross a boundary; collision location is subsequently
  // bracketed.
  double z = std::clamp(y.z, m_ssp->minDepth(), m_ssp->maxDepth());
  double c = m_ssp->getC(z), g = m_ssp->getGradientZ(z);
  if (!std::isfinite(c) || c <= 0 || !std::isfinite(g))
    throw std::runtime_error("Invalid sound speed or gradient");
  dr = c * y.pr;
  dz = c * y.pz;
  dpr = 0;
  dpz = -g / (c * c);
}
// 用四阶 Runge Kutta 法推进单条射线状态。
RayState RaySolver::stepRK4(const RayState &y, double h) const {
  double r1, z1, p1, q1, r2, z2, p2, q2, r3, z3, p3, q3, r4, z4, p4, q4;
  getDerivatives(y, r1, z1, p1, q1);
  auto stage = [&](double f, double r, double z, double p, double q) {
    RayState v = y;
    v.r += f * h * r;
    v.z += f * h * z;
    v.pr += f * h * p;
    v.pz += f * h * q;
    return v;
  };
  auto y2 = stage(.5, r1, z1, p1, q1);
  getDerivatives(y2, r2, z2, p2, q2);
  auto y3 = stage(.5, r2, z2, p2, q2);
  getDerivatives(y3, r3, z3, p3, q3);
  auto y4 = stage(1, r3, z3, p3, q3);
  getDerivatives(y4, r4, z4, p4, q4);
  RayState out = y;
  out.r += h / 6 * (r1 + 2 * r2 + 2 * r3 + r4);
  out.z += h / 6 * (z1 + 2 * z2 + 2 * z3 + z4);
  out.pr += h / 6 * (p1 + 2 * p2 + 2 * p3 + p4);
  out.pz += h / 6 * (q1 + 2 * q2 + 2 * q3 + q4);
  auto invC = [&](double z) {
    return 1 / m_ssp->getC(std::clamp(z, m_ssp->minDepth(), m_ssp->maxDepth()));
  };
  out.travelTime +=
      h / 6 * (invC(y.z) + 2 * invC(y2.z) + 2 * invC(y3.z) + invC(y4.z));
  out.pathLength += h;
  if (!std::isfinite(out.r) || !std::isfinite(out.z) ||
      !std::isfinite(out.pr) || !std::isfinite(out.pz))
    throw std::runtime_error("Ray integration diverged");
  return out;
}
// 返回射线轨迹状态序列，供只需要路径点的调用方使用。
std::vector<RayState> RaySolver::traceRay(double z, double a, double r,
                                          double h) const {
  return trace(z, a, r, h).states;
}
// 沿给定发射角积分射线并记录反射或边界终止原因。
RayTrace RaySolver::trace(double z, double angle, double range, double step,
                          const RayOptions &opt) const {
  for (double v :
       {z, angle, range, step, opt.bottomEnergyRetention, opt.maxPathLength})
    if (!std::isfinite(v))
      throw std::invalid_argument("Ray parameters must be finite");
  if (z < m_ssp->minDepth() || z > m_ssp->maxDepth() || range <= 0 ||
      range > m_bottom->maxRange() || step <= 0 || step > 100 || angle <= -89 ||
      angle >= 89 || opt.bottomEnergyRetention < 0 ||
      opt.bottomEnergyRetention > 1 || opt.maxSteps == 0 ||
      opt.maxSteps > 1000000 || opt.maxPathLength <= 0)
    throw std::invalid_argument("Invalid ray parameters");
  if (z >= m_bottom->getDepth(0))
    throw std::invalid_argument("Source must be above bottom");
  double c = m_ssp->getC(z), a = angle * 3.14159265358979323846 / 180.;
  RayState current{0, z, std::cos(a) / c, std::sin(a) / c, 1};
  RayTrace out;
  out.states.reserve(std::min(size_t(std::min(range / step, 100000.)) + 100,
                              opt.maxSteps + 1));
  out.states.push_back(current);
  size_t n = 0;
  while (current.r < range) {
    if ((n % 128) == 0)
      checkComputation(opt);
    if (++n > opt.maxSteps)
      throw ComputationLimit("Ray step budget exceeded");
    if (current.pr <= 0) {
      out.termination = RayTermination::Backward;
      return out;
    }
    if (current.pathLength >= opt.maxPathLength) {
      out.termination = RayTermination::PathLimit;
      return out;
    }
    double h = std::min(step, opt.maxPathLength - current.pathLength);
    double knot = std::min(range, m_bottom->nextRangeKnot(current.r));
    auto next = stepRK4(current, h);
    // Split at every bathymetry vertex, so a narrow ridge cannot be skipped.
    if (next.r > knot) {
      double lo = 0, hi = h;
      for (int i = 0; i < 40; ++i) {
        double mid = (lo + hi) / 2;
        if (stepRK4(current, mid).r > knot)
          hi = mid;
        else
          lo = mid;
      }
      h = hi;
      next = stepRK4(current, h);
      next.r = knot;
    }
    enum Hit { None, Surface, Bottom, Coverage, End };
    Hit hit = None;
    double first = h;
    auto margin = [&](const RayState &s, Hit k) {
      switch (k) {
      case Surface:
        return s.z - m_ssp->minDepth();
      case Bottom:
        return m_bottom->getDepth(std::clamp(s.r, 0., range)) - s.z;
      case Coverage:
        return m_ssp->maxDepth() - s.z;
      case End:
        return range - s.r;
      default:
        return 1.;
      }
    };
    // Locate the first boundary encountered during this step, not a mirrored
    // overshoot.
    for (Hit k : {Surface, Bottom, Coverage, End})
      if (margin(next, k) < 0) {
        double lo = 0, hi = h;
        for (int i = 0; i < 40; ++i) {
          double mid = (lo + hi) / 2;
          if (margin(stepRK4(current, mid), k) < 0)
            hi = mid;
          else
            lo = mid;
        }
        if (hi <= first) {
          first = hi;
          hit = k;
        }
      }
    if (hit != None) {
      next = stepRK4(current, first);
      if (hit == End) {
        next.r = range;
        out.states.push_back(next);
        return out;
      }
      if (hit == Coverage) {
        next.z = m_ssp->maxDepth();
        out.states.push_back(next);
        out.termination = RayTermination::ProfileCoverage;
        return out;
      }
      if (hit == Surface) {
        if (m_ssp->minDepth() > 0) {
          out.states.push_back(next);
          out.termination = RayTermination::ProfileCoverage;
          return out;
        }
        next.z = 0;
        next.pz = -next.pz;
      } else {
        next.z = m_bottom->getDepth(std::clamp(next.r, 0., range));
        if (next.z <= 1e-6) {
          out.states.push_back(next);
          out.termination = RayTermination::Land;
          return out;
        }
        double slope = m_bottom->getSlope(std::clamp(next.r, 0., range));
        double dot = (-slope * next.pr + next.pz) / (1 + slope * slope);
        next.pr += 2 * slope * dot;
        next.pz -= 2 * dot;
        next.weight *= opt.bottomEnergyRetention;
        if (next.weight < 1e-6) {
          out.states.push_back(next);
          out.termination = RayTermination::EnergyCutoff;
          return out;
        }
      }
    }
    out.states.push_back(next);
    current = next;
  }
  return out;
}
