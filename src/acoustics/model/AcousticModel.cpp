#include "AcousticModel.h"
#include "Environment.h"
#include "OceanEnvironment.h"
#include "TerrainReader.h"
#include <algorithm>
#include <atomic>
#include <future>
#include <stdexcept>
// 校验声学请求的网格尺寸、物理范围和数值有限性。
void AcousticRequest::validate() const {
  for (double x :
       {maxDepth, maxRange, sourceDepth, longitude, latitude, frequencyHz,
        rayStep, bottomEnergyRetention, minLaunchAngle, maxLaunchAngle})
    if (!std::isfinite(x))
      throw std::invalid_argument("Acoustic parameters must be finite");
  if (depthCount < 2 || depthCount > 512 || rangeCount < 2 ||
      rangeCount > 2048 || azimuthCount < 1 || azimuthCount > 72 ||
      raysPerAzimuth < 2 || raysPerAzimuth > 4096 ||
      size_t(depthCount) * rangeCount * azimuthCount > 16777216)
    throw std::invalid_argument(
        "Acoustic grid/ray count exceeds supported limits");
  if (maxDepth < 0 || maxDepth > 11000 || sourceDepth < 0 ||
      (maxDepth > 0 && sourceDepth >= maxDepth) || maxRange <= 0 ||
      maxRange > 100000 || longitude < -180 || longitude > 180 ||
      latitude <= -85 || latitude >= 85 || frequencyHz < 100 ||
      frequencyHz > 100000 || rayStep < 1 || rayStep > 50 ||
      bottomEnergyRetention < 0 || bottomEnergyRetention > 1 || period < 0 ||
      period > 12 || minLaunchAngle <= -89 || maxLaunchAngle >= 89 ||
      minLaunchAngle > maxLaunchAngle)
    throw std::invalid_argument("Acoustic parameter outside supported range");
  if (double(azimuthCount) * raysPerAzimuth * (4 * maxRange / rayStep + 1024) >
      50000000)
    throw std::length_error("Acoustic work estimate exceeds 50M ray steps; "
                            "reduce range/rays or increase step");
}
// 基于海洋声速与地形构造剖面，追迹射线并汇总网格结果。
AcousticResult AcousticModel::solve(const AcousticRequest &input,
                                    const OceanEnvironment &ocean,
                                    TerrainReader &terrain) const {
  input.validate();
  checkComputation(input.control);
  auto profile =
      ocean.soundSpeedProfile(input.period, input.longitude, input.latitude);
  DataSSP ssp(profile.depths, profile.speeds);
  if (input.sourceDepth < ssp.minDepth() || input.sourceDepth > ssp.maxDepth())
    throw std::out_of_range("Source depth outside sound-speed profile");
  AcousticResult result;
  result.request = input;
  result.request.control = RayOptions{};
  result.source = profile.source;
  result.profileDepths = profile.depths;
  result.profileSpeeds = profile.speeds;
  size_t cells =
      size_t(input.depthCount) * input.rangeCount * input.azimuthCount;
  result.rayDensity.assign(cells, 0);
  result.valid.assign(cells, 0);
  std::vector<double> ranges{0};
  for (double r = 50; r < input.maxRange; r += 50)
    ranges.push_back(r);
  ranges.push_back(input.maxRange);
  // Complete all terrain reads before launching workers; errors cannot leave
  // detached work.
  std::vector<std::vector<double>> bottoms;
  for (int a = 0; a < input.azimuthCount; ++a) {
    checkComputation(input.control);
    bottoms.push_back(terrain.extractProfile(input.longitude, input.latitude,
                                             a * 360. / input.azimuthCount,
                                             ranges));
  }
  if (input.sourceDepth >= bottoms.front().front())
    throw std::invalid_argument("Source is on land or below seabed");
  double maxDepth = input.maxDepth;
  if (maxDepth == 0) {
    for (const auto &profile : bottoms)
      maxDepth =
          std::max(maxDepth, *std::max_element(profile.begin(), profile.end()));
    if (maxDepth <= input.sourceDepth || maxDepth > 11000)
      throw std::invalid_argument("Unable to determine a valid maximum depth");
  }
  result.request.maxDepth = maxDepth;
  double f = input.frequencyHz / 1000, f2 = f * f;
  double alpha =
      (0.003 + 0.11 * f2 / (1 + f2) + 44 * f2 / (4100 + f2) + 0.0003 * f2) /
      1000 * std::log(10.) / 10;
  double dr = input.maxRange / (input.rangeCount - 1),
         dz = maxDepth / (input.depthCount - 1);
  auto options = input.control;
  options.bottomEnergyRetention = input.bottomEnergyRetention;
  options.maxPathLength = 4 * input.maxRange;
  options.maxSteps = std::min(
      options.maxSteps, size_t(8 * input.maxRange / input.rayStep + 2048));
  options.deadline =
      std::min(options.deadline,
               std::chrono::steady_clock::now() + std::chrono::seconds(120));
  std::atomic<int> next{0};
  std::atomic<size_t> coverage{0}, other{0};
  std::vector<std::future<void>> tasks;
  // 各工作线程以原子索引领取方位角，写入互不重叠的结果切片。
  for (int w = 0; w < std::min(4, input.azimuthCount); ++w)
    tasks.push_back(std::async(std::launch::async, [&] {
      for (int a; (a = next.fetch_add(1)) < input.azimuthCount;) {
        BottomProfile bottom(ranges, bottoms[a]);
        RaySolver solver(&ssp, &bottom);
        size_t offset = size_t(a) * input.depthCount * input.rangeCount;
        for (int z = 0; z < input.depthCount; ++z)
          for (int r = 0; r < input.rangeCount; ++r) {
            double depth = z * dz;
            result.valid[offset + size_t(z) * input.rangeCount + r] =
                depth >= ssp.minDepth() && depth <= ssp.maxDepth() &&
                depth < bottom.getDepth(std::min(r * dr, input.maxRange));
          }
        for (int ray = 0; ray < input.raysPerAzimuth; ++ray) {
          double angle = input.minLaunchAngle +
                         (input.maxLaunchAngle - input.minLaunchAngle) * ray /
                             (input.raysPerAzimuth - 1);
          auto trace = solver.trace(input.sourceDepth, angle, input.maxRange,
                                    input.rayStep, options);
          if (trace.termination == RayTermination::ProfileCoverage)
            ++coverage;
          else if (trace.termination != RayTermination::RangeReached)
            ++other;
          for (size_t j = 1; j < trace.states.size(); ++j) {
            const auto &p = trace.states[j - 1];
            const auto &q = trace.states[j];
            double r = (p.r + q.r) / 2, z = (p.z + q.z) / 2;
            if (r < 0 || r > input.maxRange || z < 0 || z > maxDepth)
              continue;
            int ix = int(std::round(r / dr)), iz = int(std::round(z / dz));
            size_t i = offset + size_t(iz) * input.rangeCount + ix;
            if (result.valid[i]) {
              double area = dr * dz *
                            (ix == 0 || ix == input.rangeCount - 1 ? .5 : 1) *
                            (iz == 0 || iz == input.depthCount - 1 ? .5 : 1);
              result.rayDensity[i] +=
                  float(p.weight *
                        std::exp(-alpha * (p.pathLength + q.pathLength) / 2) *
                        (q.pathLength - p.pathLength) /
                        (input.raysPerAzimuth * area));
            }
          }
        }
      }
    }));
  // Join every worker before allowing result/SSP to leave scope, even if a
  // worker fails.
  std::exception_ptr failure;
  for (auto &t : tasks) {
    try {
      t.get();
    } catch (...) {
      if (!failure)
        failure = std::current_exception();
    }
  }
  if (failure)
    std::rethrow_exception(failure);
  result.coverageTerminations = coverage;
  result.otherTerminations = other;
  return result;
}
