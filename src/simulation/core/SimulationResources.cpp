#include "SimulationResources.h"
#include <algorithm>
#include <cmath>

namespace simulation {
// 校验固定流率、资源边界和推进间隔。
ResourceFlowModel::ResourceFlowModel(std::string resource,
                                     double ratePerSecond, double floor,
                                     double ceiling, Time interval)
    : resource_(std::move(resource)), ratePerSecond_(ratePerSecond),
      floor_(floor), ceiling_(ceiling), interval_(interval) {
  if (resource_.empty() || !std::isfinite(ratePerSecond_) ||
      !std::isfinite(floor_) || !std::isfinite(ceiling_) ||
      floor_ < 0 || floor_ > ceiling_ || interval_ <= 0 ||
      !std::isfinite(ratePerSecond_ * (double(interval_) / 1e6)))
    throw std::invalid_argument("Invalid resource flow");
}

// 使用更新前的资源量计算新值，事件失败时由引擎整体回滚。
void ResourceFlowModel::handle(const Event &event, const World &world,
                               Context &, Commands &out) {
  auto owner = world.find(event.entity);
  if (owner == world.end())
    throw std::invalid_argument("Unknown resource flow entity");
  double current = 0;
  auto component = owner->second.components.find("resources");
  if (component != owner->second.components.end()) {
    auto found = component->second.find(resource_);
    if (found != component->second.end())
      current = found->second;
  }
  if (!std::isfinite(current) || current < floor_ || current > ceiling_)
    throw std::invalid_argument("Resource outside flow bounds");
  auto result = std::clamp(current + ratePerSecond_ *
                                     (double(interval_) / 1e6), floor_, ceiling_);
  if (!std::isfinite(result))
    throw std::overflow_error("Resource flow overflow");
  out.change(event.entity, [resource = resource_, result](Entity &entity) {
    entity.components["resources"][resource] = result;
  });
}
} // namespace simulation
