#include "SimulationMissions.h"
#include <algorithm>
#include <limits>
#include <set>

namespace simulation {
namespace {
// 记录可恢复的任务选择状态，任务 ID 来自同一场景身份约束。
std::string marker(const std::string &id) { return "mission_active:" + id; }

// 生成不调用处理模型的编排审计事件。
Event selectionEvent(const Event &tick, Time now, const std::string &mission,
                     bool accepted) {
  Event event;
  event.type = "mission_selection";
  event.entity = tick.entity;
  event.at = now;
  event.priority = tick.priority;
  event.labels["mission"] = mission;
  event.numbers["accepted"] = accepted ? 1 : 0;
  return event;
}
} // namespace

// 拒绝没有裁决器的编排模型，确保命令与选择在同一事务中提交。
MissionPlanModel::MissionPlanModel(std::shared_ptr<Model> stateMachine,
                                   std::shared_ptr<Model> interactions)
    : stateMachine_(std::move(stateMachine)),
      interactions_(std::move(interactions)) {
  if (!stateMachine_ || !interactions_)
    throw std::invalid_argument("Mission plan needs action models");
}

// 稳定排序任务；相同优先级按 ID 排序，重放不会依赖 JSON 数组顺序。
void MissionPlanModel::bind(std::string entity, std::vector<Mission> missions) {
  if (entity.empty() || missions.empty() || missions.size() > 1000)
    throw std::invalid_argument("Invalid mission plan");
  std::set<std::string> ids;
  for (const auto &mission : missions)
    if (mission.id.empty() || !ids.insert(mission.id).second ||
        mission.command.entity != entity ||
        (mission.command.type != "mode_request" &&
         mission.command.type != "interaction"))
      throw std::invalid_argument("Invalid mission declaration");
  std::sort(missions.begin(), missions.end(),
            [](const Mission &a, const Mission &b) {
              return a.priority != b.priority ? a.priority > b.priority
                                               : a.id < b.id;
            });
  if (!plans_.emplace(std::move(entity), std::move(missions)).second)
    throw std::invalid_argument("Duplicate mission plan entity");
}

// 在当前实体可见信息域内选择任务，并隔离被拒绝命令的候选变更。
void MissionPlanModel::handle(const Event &tick, const World &world,
                              Context &context, Commands &out) {
  auto plan = plans_.find(tick.entity);
  if (plan == plans_.end())
    return;
  auto owner = world.find(tick.entity);
  if (owner == world.end())
    throw std::invalid_argument("Mission plan entity missing");
  const auto &entity = owner->second;
  const Mission *chosen = nullptr;
  for (const auto &mission : plan->second) {
    context.checkInterruption();
    if (!conditionSatisfied(mission.when, entity, world,
                            context.situation, context.now))
      continue;
    if (entity.blackboard.count(marker(mission.id))) {
      chosen = &mission;
      break;
    }
    Event action = mission.command;
    action.at = context.now;
    action.priority = std::max(action.priority, tick.priority);
    action.labels["mission"] = mission.id;
    Commands proposed;
    bool accepted = true;
    if (action.type == "mode_request") {
      try {
        stateMachine_->handle(action, world, context, proposed);
      } catch (const std::invalid_argument &) {
        accepted = false;
      }
    } else {
      interactions_->handle(action, world, context, proposed);
      accepted = false;
      for (const auto &result : proposed.emitted())
        if (result.type == "interaction_result" &&
            result.numbers.at("accepted") == 1)
          accepted = true;
    }
    if (!accepted) {
      out.emit(selectionEvent(tick, context.now, mission.id, false));
      continue;
    }
    out.absorb(std::move(proposed));
    chosen = &mission;
    break;
  }
  bool changed = false;
  for (const auto &mission : plan->second) {
    const bool wasActive = entity.blackboard.count(marker(mission.id)) != 0;
    if (wasActive != (chosen && chosen->id == mission.id)) {
      changed = true;
      break;
    }
  }
  if (!changed)
    return;
  auto selected = chosen ? chosen->id : std::string();
  auto all = plan->second;
  out.change(tick.entity, [all = std::move(all), selected](Entity &target) {
    for (const auto &mission : all)
      target.blackboard.erase(marker(mission.id));
    if (!selected.empty())
      target.blackboard[marker(selected)] = 1;
  });
  out.emit(selectionEvent(tick, context.now, selected, true));
}
} // namespace simulation
