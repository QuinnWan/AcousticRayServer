#include "SimulationModels.h"
#include "TerrainReader.h"
#include <cmath>
namespace simulation {
// 按仿真步长积分平台位置，并拒绝越过有效地理范围的移动。
void MotionModel::handle(const Event &event, const World &world, Context &,
                         Commands &out) {
  auto it = world.find(event.entity);
  if (it == world.end())
    throw std::out_of_range("Motion entity not found");
  double seconds = double(period_) / 1e6;
  // 位置更新作为事件事务提交，异常时引擎保留先前位置。
  out.change(event.entity, [seconds](Entity &e) {
    constexpr double radians = 3.14159265358979323846 / 180.;
    double cosLat = std::cos(e.position.latitude * radians);
    e.position.longitude += e.eastMetersPerSecond * seconds / (111320 * cosLat);
    e.position.latitude += e.northMetersPerSecond * seconds / 111320;
    e.position.depth += e.verticalMetersPerSecond * seconds;
    if (!std::isfinite(e.position.longitude) ||
        !std::isfinite(e.position.latitude) ||
        !std::isfinite(e.position.depth) || e.position.longitude < -180 ||
        e.position.longitude > 180 || e.position.latitude <= -85 ||
        e.position.latitude >= 85 || e.position.depth < 0)
      throw std::out_of_range("Motion left valid domain");
  });
}
// 在实体当前位置采样声速，并将结果写入观测状态。
void OceanObservationModel::handle(const Event &event, const World &world,
                                   Context &, Commands &out) {
  auto it = world.find(event.entity);
  if (it == world.end())
    throw std::out_of_range("Ocean observation entity not found");
  const auto &p = it->second.position;
  double speed = ocean_->sample(OceanField::SoundSpeed, period_, p.longitude,
                                p.latitude, p.depth);
  if (!std::isfinite(speed))
    throw std::out_of_range("Missing sound speed at entity");
  out.change(event.entity,
             [speed](Entity &e) { e.observations["sound_speed_mps"] = speed; });
}
// 用专业声学模型计算观测并写回相对射线密度指标。
void AcousticObservationModel::handle(const Event &event, const World &world,
                                      Context &context, Commands &out) {
  auto it = world.find(event.entity);
  if (it == world.end())
    throw std::out_of_range("Acoustic observation entity not found");
  const auto &p = it->second.position;
  AcousticRequest request;
  request.longitude = p.longitude;
  request.latitude = p.latitude;
  request.sourceDepth = p.depth;
  request.period = period_;
  request.maxDepth = 0;
  request.maxRange =
      event.numbers.count("range_m") ? event.numbers.at("range_m") : 500;
  request.azimuthCount = 2;
  request.depthCount = 21;
  request.rangeCount = 51;
  request.raysPerAzimuth = 21;
  // 求解器工作线程只读取协作中断回调，不访问任务管理器的锁。
  request.control.cancelled = context.interrupted;
  AcousticResult result;
  try {
    result = AcousticModel().solve(request, *ocean_, *terrain_);
  } catch (const ComputationCancelled &) {
    context.checkInterruption();
    throw;
  }
  context.checkInterruption();
  double total = 0;
  for (float value : result.rayDensity)
    total += value;
  out.change(
      event.entity, [total, coverage = result.coverageTerminations](Entity &e) {
        e.observations["relative_ray_density_sum"] = total;
        e.observations["acoustic_coverage_terminations"] = double(coverage);
      });
}
} // namespace simulation
