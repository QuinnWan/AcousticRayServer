#include "AcousticDisplay.h"
#include "AcousticModel.h"
#include "Environment.h"
#include "OceanEnvironment.h"
#include "TerrainReader.h"
#include <cstring>
#include <filesystem>
#include <future>
#include <gdal_priv.h>
#include <iostream>
#include <netcdf.h>
#include <numeric>
#include <ogr_spatialref.h>
namespace fs = std::filesystem;
// 报告模型断言失败。
void require(bool ok, const std::string &msg) {
  if (!ok)
    throw std::runtime_error(msg);
}
// 按给定容差比较模型数值输出。
void close(double actual, double expected, double tolerance,
           const std::string &name) {
  require(std::abs(actual - expected) <= tolerance,
          name + ": " + std::to_string(actual) + " vs " +
              std::to_string(expected));
}
// 验证无效输入会抛出异常。
template <class F> void rejects(F fn, const std::string &name) {
  bool failed = false;
  try {
    fn();
  } catch (const std::exception &) {
    failed = true;
  }
  require(failed, name);
}
#include "ModelFixtures.h"
struct LinearSSP : SSP {
  // 为射线测试返回线性声速剖面。
  double getC(double z) const override { return 1500 + z; }
  // 返回线性剖面的恒定垂向梯度。
  double getGradientZ(double) const override { return 1; }
};
// 验证射线积分、边界和物理量约束。
void rayTests() {
  DataSSP constant({0, 5000}, {1500, 1500});
  BottomProfile flat({0, 10000}, {4000, 4000});
  RaySolver solver(&constant, &flat);
  auto straight = solver.trace(1000, 30, 500, 7);
  auto p = straight.states.back();
  close(p.r, 500, 1e-9, "Range endpoint");
  close(p.z, 1000 + 500 * std::tan(M_PI / 6), 1e-8, "Straight ray");
  close(p.travelTime, 500 / std::cos(M_PI / 6) / 1500, 1e-10, "Travel time");
  for (auto s : straight.states)
    close(std::hypot(s.pr, s.pz) * 1500, 1, 1e-12, "Slowness invariant");
  auto surface = solver.trace(10, -30, 100, 7);
  close(surface.states.back().z, std::abs(10 - 100 * std::tan(M_PI / 6)), 1e-8,
        "Surface reflection");
  BottomProfile shallow({0, 1000}, {100, 100});
  RaySolver bounce(&constant, &shallow);
  RayOptions opt;
  opt.bottomEnergyRetention = .7;
  auto reflected = bounce.trace(90, 30, 100, 7, opt);
  close(reflected.states.back().z, 200 - (90 + 100 * std::tan(M_PI / 6)), 1e-8,
        "Bottom reflection");
  close(reflected.states.back().weight, .7, 1e-12, "Explicit bottom energy");
  BottomProfile slope({0, 1000}, {100, 200});
  RaySolver sloped(&constant, &slope);
  auto sl = sloped.trace(90, 30, 100, 3);
  auto end = sl.states.back();
  double expected = 2 * std::atan(.1) - M_PI / 6;
  close(std::atan2(end.pz, end.pr), expected, 1e-9, "Slope specular angle");
  close(std::hypot(end.pr, end.pz) * 1500, 1, 1e-10,
        "Reflection conserves slowness");
  BottomProfile ridge({0, 10, 20, 100}, {100, 40, 100, 100});
  RaySolver ridgeSolver(&constant, &ridge);
  auto ridgeTrace = ridgeSolver.trace(50, 0, 80, 50);
  require(ridgeTrace.termination == RayTermination::Backward,
          "Do not step over narrow bathymetric ridge");
  close(ridgeTrace.states.back().r, 50. / 6, 1e-7, "First ridge intersection");
  DataSSP limited({0, 100}, {1500, 1500});
  RaySolver coverage(&limited, &flat);
  auto truncated = coverage.trace(90, 30, 100, 7);
  require(truncated.termination == RayTermination::ProfileCoverage,
          "Explicit profile termination");
  close(truncated.states.back().z, 100, 1e-9, "No extrapolation");
  LinearSSP linear;
  RaySolver curved(&linear, &flat);
  double a = .4, pr = std::cos(a) / 2500,
         theta = std::asin(std::sin(a) - pr * 500),
         exact = std::cos(theta) / pr - 1500;
  std::vector<double> errors;
  for (double step : {100., 50., 25.}) {
    auto trace = curved.trace(1000, a * 180 / M_PI, 500, step);
    errors.push_back(std::abs(trace.states.back().z - exact));
  }
  require(errors[0] / errors[1] > 10 && errors[1] / errors[2] > 10,
          "RK4 fourth-order convergence");
  std::cout << "RK4 analytic errors: " << errors[0] << ", " << errors[1] << ", "
            << errors[2] << "\n";
  RayOptions cancelled;
  cancelled.cancelled = [] { return true; };
  rejects([&] { solver.trace(10, 0, 100, 5, cancelled); }, "Cancellation");
  RayOptions expired;
  expired.deadline = std::chrono::steady_clock::now() - std::chrono::seconds(1);
  rejects([&] { solver.trace(10, 0, 100, 5, expired); }, "Deadline");
  RayOptions budget;
  budget.maxSteps = 1;
  rejects([&] { solver.trace(10, 0, 100, 5, budget); }, "Step budget");
  rejects([&] { solver.trace(10, 0, 100, 0); }, "Zero step");
  rejects([] { DataSSP({}, {}); }, "Empty SSP");
  rejects([] { DataSSP({0, 0}, {1500, 1500}); }, "Duplicate depths");
  rejects([&] { constant.getC(6000); }, "SSP outside coverage");
}
// 运行声学模型及显示映射回归测试。
int main() {
  auto dir = fs::temp_directory_path() /
             ("acoustic-model-tests-" +
              std::to_string(
                  std::chrono::steady_clock::now().time_since_epoch().count()));
  try {
    rayTests();
    fs::create_directories(dir);
    oceanFixture(dir / "china_seas_00.nc", 1500);
    oceanFixture(dir / "china_seas_01.nc", 1600);
    terrainFixture(dir / "terrain.tif");
    terrainFixture(dir / "missing.tif", true);
    terrainFixture(dir / "nan-sentinel.tif", false, true);
    OceanEnvironment ocean(dir.string());
    close(ocean.sample(OceanField::Temperature, 0, .25, .5, 50), 51.75, 1e-9,
          "Trilinear sample");
    close(ocean.soundSpeedProfile(1, .5, .5).speeds[0], 1600, 1e-9,
          "Period selected");
    rejects([&] { ocean.sample(OceanField::SoundSpeed, 0, .5, .5, 501); },
            "Vertical coverage");
    TerrainReader terrain((dir / "terrain.tif").string());
    TerrainReader nanSentinel((dir / "nan-sentinel.tif").string());
    close(nanSentinel.extractProfile(.5, .5, 0, {0, 50}).front(), 400, 0,
          "NaN nodata sentinel preserves finite terrain");
    auto clipped = terrain.getTerrainBinary(-.25, .5, .25, .75);
    require(clipped[0] == 2 && clipped[2] == 2 && clipped.size() == 12,
            "Clipping intersection regression");
    rejects([&] { terrain.getTerrainBinary(1, 0, 0, 1); }, "Reversed bbox");
    rejects(
        [&] {
          terrain.extractProfile(2, .5, 0, {0, 50});
        },
        "Outside terrain");
    TerrainReader missing((dir / "missing.tif").string());
    rejects(
        [&] {
          missing.extractProfile(.5, .5, 0, {0, 50});
        },
        "Missing terrain not deep water");
    std::vector<std::future<double>> tasks;
    for (int i = 0; i < 8; ++i)
      tasks.push_back(std::async(std::launch::async, [&] {
        return terrain.extractProfile(.5, .5, 0, {0, 50, 100}).back();
      }));
    for (auto &t : tasks)
      close(t.get(), 400, 0, "Concurrent terrain");
    AcousticRequest q;
    q.longitude = .5;
    q.latitude = .5;
    q.maxRange = 500;
    q.maxDepth = 500;
    q.sourceDepth = 100;
    q.depthCount = 21;
    q.rangeCount = 51;
    q.azimuthCount = 2;
    q.raysPerAzimuth = 21;
    q.rayStep = 5;
    AcousticModel model;
    auto automatic = q;
    automatic.maxDepth = 0;
    auto autoResult = model.solve(automatic, ocean, terrain);
    close(autoResult.request.maxDepth, 400, 0,
          "Model derives depth from sampled profiles");
    auto result = model.solve(q, ocean, terrain);
    auto again = model.solve(q, ocean, terrain);
    require(result.rayDensity == again.rayDensity &&
                result.valid == again.valid,
            "Deterministic repeated solve");
    require(std::accumulate(result.rayDensity.begin(), result.rayDensity.end(),
                            0.) > 0,
            "Nonzero raw density");
    auto original = result.rayDensity;
    auto bytes = AcousticDisplay::packLegacy(result);
    require(result.rayDensity == original,
            "Display cannot mutate model result");
    require(bytes.size() == 20 + original.size(), "Legacy binary size");
    for (size_t i = 0; i < original.size(); ++i)
      if (!result.valid[i])
        require(original[i] == 0 && bytes[20 + i] == 0,
                "No rendering below seabed");
    AcousticDisplayOptions display;
    display.minDb = -40;
    display.maxDb = 0;
    auto custom = AcousticDisplay::packLegacy(result, display);
    float v;
    std::memcpy(&v, custom.data() + 12, 4);
    close(v, -40, 0, "Configured display header");
    // Independent energy-residence accounting for horizontal isovelocity rays.
    // Integrating density over the sampled cell areas must recover the
    // attenuated path length.
    auto horizontal = q;
    horizontal.minLaunchAngle = 0;
    horizontal.maxLaunchAngle = 0;
    horizontal.raysPerAzimuth = 2;
    auto density = model.solve(horizontal, ocean, terrain);
    double integrated = 0,
           dr = horizontal.maxRange / (horizontal.rangeCount - 1),
           dz = horizontal.maxDepth / (horizontal.depthCount - 1);
    for (int z = 0; z < horizontal.depthCount; ++z)
      for (int r = 0; r < horizontal.rangeCount; ++r) {
        double area = dr * dz *
                      (r == 0 || r == horizontal.rangeCount - 1 ? .5 : 1) *
                      (z == 0 || z == horizontal.depthCount - 1 ? .5 : 1);
        integrated +=
            density.rayDensity[size_t(z) * horizontal.rangeCount + r] * area;
      }
    double alpha =
        (.003 + .11 / 2 + 44. / 4101 + .0003) / 1000 * std::log(10.) / 10;
    double analytic = -std::expm1(-alpha * horizontal.maxRange) / alpha;
    close(integrated, analytic, analytic * 1e-6,
          "Grid-integrated energy residence");
    horizontal.rayStep = 2;
    auto finer = model.solve(horizontal, ocean, terrain);
    double fineIntegral = 0;
    for (int z = 0; z < horizontal.depthCount; ++z)
      for (int r = 0; r < horizontal.rangeCount; ++r) {
        double area = dr * dz *
                      (r == 0 || r == horizontal.rangeCount - 1 ? .5 : 1) *
                      (z == 0 || z == horizontal.depthCount - 1 ? .5 : 1);
        fineIntegral +=
            finer.rayDensity[size_t(z) * horizontal.rangeCount + r] * area;
      }
    close(fineIntegral, integrated, analytic * 1e-6,
          "Step-independent integrated density");
    q.period = 1;
    auto monthly = model.solve(q, ocean, terrain);
    require(monthly.profileSpeeds.front() == 1600,
            "Solver consumes environment period");
    q.maxRange = 100000;
    q.raysPerAzimuth = 4096;
    q.azimuthCount = 72;
    rejects([&] { q.validate(); }, "Work limit");
    fs::remove_all(dir);
    std::cout << "Model validation passed\n";
    return 0;
  } catch (const std::exception &e) {
    fs::remove_all(dir);
    std::cerr << "FAIL: " << e.what() << "\n";
    return 1;
  }
}
