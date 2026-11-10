#include "SimulationConditions.h"
#include <algorithm>
#include <cmath>

namespace simulation {
// 按树结构求值；复合节点的短路顺序即想定声明顺序。
bool conditionSatisfied(const Condition &condition, const Entity &entity,
                        const World &world, const Situation &situation,
                        Time now) {
  switch (condition.kind) {
  case Condition::Kind::ModeEquals:
    if (condition.key.empty())
      throw std::invalid_argument("Empty mode condition");
    return entity.mode == condition.key;
  case Condition::Kind::ResourceAtLeast: {
    if (condition.key.empty() || !std::isfinite(condition.minimum) ||
        condition.minimum < 0)
      throw std::invalid_argument("Invalid resource condition");
    auto resources = entity.components.find("resources");
    if (resources == entity.components.end())
      return false;
    auto value = resources->second.find(condition.key);
    return value != resources->second.end() &&
           value->second >= condition.minimum;
  }
  case Condition::Kind::ContactPresent: {
    if (condition.key.empty())
      throw std::invalid_argument("Empty contact condition");
    auto side = situation.find(entity.side);
    if (side == situation.end())
      return false;
    for (const auto &contact : side->second)
      if (contact.second.expiresAt > now &&
          (condition.key == "*" || contact.first == condition.key))
        return true;
    return false;
  }
  case Condition::Kind::AllyModeEquals: {
    if (condition.key.empty() || condition.value.empty())
      throw std::invalid_argument("Invalid ally condition");
    auto ally = world.find(condition.key);
    return ally != world.end() && ally->second.side == entity.side &&
           ally->second.mode == condition.value;
  }
  case Condition::Kind::All:
    if (condition.children.empty())
      throw std::invalid_argument("Empty all condition");
    return std::all_of(condition.children.begin(), condition.children.end(),
                       [&](const Condition &child) {
                         return conditionSatisfied(child, entity, world, situation, now);
                       });
  case Condition::Kind::Any:
    if (condition.children.empty())
      throw std::invalid_argument("Empty any condition");
    return std::any_of(condition.children.begin(), condition.children.end(),
                       [&](const Condition &child) {
                         return conditionSatisfied(child, entity, world, situation, now);
                       });
  case Condition::Kind::Not:
    if (condition.children.size() != 1)
      throw std::invalid_argument("Not condition needs one child");
    return !conditionSatisfied(condition.children.front(), entity, world,
                               situation, now);
  }
  throw std::logic_error("Unknown condition kind");
}

// 拒绝空标识和无效阈值，避免规则在运行期产生不可恢复状态。
ConditionalEventModel::ConditionalEventModel(std::string id,
                                             Condition condition, Event action)
    : id_(std::move(id)), condition_(std::move(condition)),
      action_(std::move(action)) {
  if (id_.empty() || action_.type.empty() ||
      action_.entity.empty() || !std::isfinite(condition_.minimum) ||
      condition_.minimum < 0)
    throw std::invalid_argument("Invalid conditional event rule");
}

// 只从实体自身和阵营态势判断条件，触发记录随世界事务提交。
void ConditionalEventModel::handle(const Event &event, const World &world,
                                   Context &context, Commands &out) {
  auto found = world.find(event.entity);
  if (found == world.end() || action_.entity != event.entity)
    throw std::invalid_argument("Conditional event entity mismatch");
  const auto &entity = found->second;
  const auto marker = "condition_fired:" + id_;
  if (entity.blackboard.count(marker))
    return;
  if (!conditionSatisfied(condition_, entity, world, context.situation,
                          context.now))
    return;
  out.change(event.entity, [marker](Entity &target) {
    target.blackboard.emplace(marker, 1.);
  });
  Event action = action_;
  action.at = context.now;
  if (action.priority < event.priority)
    action.priority = event.priority;
  out.emit(std::move(action));
}
} // namespace simulation
