#include "SimulationModels.h"
#include "SimulationGeometry.h"
#include "TerrainReader.h"
#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>
namespace simulation {
// 校验时间顺序及年均/月度代码，拒绝不确定的环境选择。
EnvironmentSchedule::EnvironmentSchedule(
    std::vector<std::pair<Time, int>> periods) : periods_(std::move(periods)) {
  if (periods_.empty() || periods_.front().first != 0)
    throw std::invalid_argument("Environment schedule must begin at zero");
  Time previous = -1;
  for (const auto &entry : periods_) {
    if (entry.first <= previous || entry.second < 0 || entry.second > 12)
      throw std::invalid_argument("Invalid environment schedule");
    previous = entry.first;
  }
}

// 以右开区间选取最近的环境数据周期。
int EnvironmentSchedule::periodAt(Time now) const {
  if (now < 0)
    throw std::invalid_argument("Negative environment time");
  auto found = std::upper_bound(periods_.begin(), periods_.end(), now,
                                [](Time value, const auto &entry) {
                                  return value < entry.first;
                                });
  return std::prev(found)->second;
}

// 将固定周期包装为零时刻开始的时间表。
OceanObservationModel::OceanObservationModel(
    std::shared_ptr<OceanEnvironment> ocean, int period)
    : OceanObservationModel(std::move(ocean), EnvironmentSchedule({{0, period}})) {}

// 持有环境源及不可变的仿真时间周期表。
OceanObservationModel::OceanObservationModel(
    std::shared_ptr<OceanEnvironment> ocean, EnvironmentSchedule schedule)
    : ocean_(std::move(ocean)), schedule_(std::move(schedule)) {
  if (!ocean_)
    throw std::invalid_argument("Null ocean model");
}

// 将固定周期包装为声学观测使用的环境时间表。
AcousticObservationModel::AcousticObservationModel(
    std::shared_ptr<OceanEnvironment> ocean,
    std::shared_ptr<TerrainReader> terrain, int period)
    : AcousticObservationModel(std::move(ocean), std::move(terrain),
                               EnvironmentSchedule({{0, period}})) {}

// 持有海洋和地形数据源以及不可变的环境周期表。
AcousticObservationModel::AcousticObservationModel(
    std::shared_ptr<OceanEnvironment> ocean,
    std::shared_ptr<TerrainReader> terrain, EnvironmentSchedule schedule)
    : ocean_(std::move(ocean)), terrain_(std::move(terrain)),
      schedule_(std::move(schedule)) {
  if (!ocean_ || !terrain_)
    throw std::invalid_argument("Null acoustic environment");
}

// 按仿真步长积分平台位置，并拒绝越过有效地理范围的移动。
void MotionModel::handle(const Event &event, const World &world, Context &,
                         Commands &out) {
  auto it = world.find(event.entity);
  if (it == world.end())
    throw std::out_of_range("Motion entity not found");
  double seconds = double(period_) / 1e6;
  // 位置更新作为事件事务提交，异常时引擎保留先前位置。
  out.change(event.entity, [seconds](Entity &e) {
    e.position = advancePosition(e.position, e.eastMetersPerSecond,
                                 e.northMetersPerSecond,
                                 e.verticalMetersPerSecond, seconds);
    if (e.position.latitude <= -85 || e.position.latitude >= 85)
      throw std::out_of_range("Motion left valid domain");
  });
}
// 在实体当前位置采样声速，并将结果写入观测状态。
void OceanObservationModel::handle(const Event &event, const World &world,
                                   Context &context, Commands &out) {
  auto it = world.find(event.entity);
  if (it == world.end())
    throw std::out_of_range("Ocean observation entity not found");
  const auto &p = it->second.position;
  double speed = ocean_->sample(OceanField::SoundSpeed,
                                schedule_.periodAt(context.now), p.longitude,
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
  request.period = schedule_.periodAt(context.now);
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
// 对量程内目标按给定概率执行可复现的伯努利试验。
bool BernoulliRangeDetection::detected(const DetectionInput &input,
                                       Context &context) const {
  if (input.distanceMeters > input.rangeMeters || input.probability == 0)
    return false;
  if (input.probability == 1)
    return true;
  return context.random() % 1000000 <
         uint64_t(input.probability * 1000000);
}
// 持有可替换的探测策略，拒绝空策略。
ContactObservationModel::ContactObservationModel(
    std::shared_ptr<DetectionPolicy> policy) : policy_(std::move(policy)) {
  if (!policy_)
    throw std::invalid_argument("Null detection policy");
}
// 在有效量程内以可复现的有限误差生成接触记录。
void ContactObservationModel::handle(const Event &event, const World &world,
                                     Context &context, Commands &out) {
  auto source = world.find(event.entity), target = world.find(event.text);
  if (source == world.end() || target == world.end() ||
      source == target || source->second.side == target->second.side)
    throw std::invalid_argument("Invalid contact observation pair");
  const auto &values = event.numbers;
  auto range = values.at("range_m");
  auto uncertainty = values.at("uncertainty_m");
  auto ttl = values.at("ttl_us");
  auto probability = values.count("detection_probability")
                         ? values.at("detection_probability") : 1.;
  if (!std::isfinite(range) || !std::isfinite(uncertainty) ||
      !std::isfinite(ttl) || !std::isfinite(probability) ||
      probability < 0 || probability > 1 || range <= 0 || uncertainty <= 0 ||
      ttl < 1 || ttl > double(std::numeric_limits<Time>::max() - context.now))
    throw std::invalid_argument("Invalid contact observation settings");
  const auto &a = source->second.position, &b = target->second.position;
  auto distance = geographicDistanceMeters(a, b);
  if (!policy_->detected({source->second, target->second, distance, range,
                          probability}, context))
    return;
  // 仅改变水平估计；误差半径是上界，不把目标精确坐标交给所属阵营。
  auto dx = (double(context.random() % 1000001) / 500000. - 1.) *
            uncertainty * .25;
  auto dy = (double(context.random() % 1000001) / 500000. - 1.) *
            uncertainty * .25;
  Contact contact;
  contact.target = target->first;
  contact.source = source->first;
  contact.originSide = source->second.side;
  contact.estimate = b;
  contact.estimate = advancePosition(b, dx, dy, 0, 1);
  contact.estimate.latitude =
      std::max(-85., std::min(85., contact.estimate.latitude));
  contact.observedAt = context.now;
  contact.expiresAt = context.now + Time(ttl);
  contact.uncertaintyMeters = uncertainty;
  out.report(source->second.side, contact);
  for (const auto &entry : context.relations)
    if (entry.first.first == source->second.side &&
        entry.second.disposition == Disposition::Friendly &&
        entry.second.shareContacts)
      out.report(entry.first.second, contact);
}
// 保存待转移资源名称，并拒绝空名称。
ResourceTransferRule::ResourceTransferRule(std::string resource)
    : resource_(std::move(resource)) {
  if (resource_.empty())
    throw std::invalid_argument("Empty transfer resource");
}
// 根据资源和阵营关系裁决资源转移，预期拒绝以结果值返回。
InteractionDecision ResourceTransferRule::adjudicate(
    const Event &event, const World &world, Context &context, Commands &out) {
  auto source = world.find(event.entity), target = world.find(event.text);
  if (source == world.end())
    throw std::invalid_argument("Supply source does not exist");
  if (target == world.end() || source == target)
    return {false, InteractionReason::UnknownTarget};
  if (source->second.side != target->second.side) {
    auto relation = context.relations.find(
        {source->second.side, target->second.side});
    if (relation == context.relations.end() ||
        relation->second.disposition != Disposition::Friendly)
      return {false, InteractionReason::Unauthorized};
  }
  auto value = event.numbers.find("amount");
  if (value == event.numbers.end() || !std::isfinite(value->second) ||
      value->second <= 0)
    throw std::invalid_argument("Invalid supply transfer amount");
  const auto &resources = source->second.components;
  auto component = resources.find("resources");
  double available = 0;
  if (component != resources.end()) {
    auto resource = component->second.find(resource_);
    if (resource != component->second.end())
      available = resource->second;
  }
  if (!std::isfinite(available) || available < value->second)
    return {false, InteractionReason::InsufficientResource};
  double receiving = 0;
  auto receivingComponent = target->second.components.find("resources");
  if (receivingComponent != target->second.components.end()) {
    auto resource = receivingComponent->second.find(resource_);
    if (resource != receivingComponent->second.end())
      receiving = resource->second;
  }
  if (!std::isfinite(receiving) || receiving < 0 ||
      receiving > std::numeric_limits<double>::max() - value->second)
    return {false, InteractionReason::InsufficientResource};
  double amount = value->second;
  out.change(source->first, [amount, resource = resource_](Entity &entity) {
    entity.components["resources"][resource] -= amount;
  });
  out.change(target->first, [amount, resource = resource_](Entity &entity) {
    entity.components["resources"][resource] += amount;
  });
  return {true, InteractionReason::None};
}
// 将旧入口委托给规则注册器，保持统一的结果事件格式。
void SupplyTransferModel::handle(const Event &event, const World &world,
                                 Context &context, Commands &out) {
  InteractionRegistry registry;
  registry.registerRule("transfer_supply", std::make_shared<SupplyTransferRule>());
  registry.handle(event, world, context, out);
}
} // namespace simulation
