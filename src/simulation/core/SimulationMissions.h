#pragma once
#include "SimulationConditions.h"

namespace simulation {
struct Mission {
  std::string id;
  int priority = 0;
  Condition when;
  Event command;
};

// 按优先级选择实体任务，并在同一事件事务中裁决其进入命令。
class MissionPlanModel : public Model {
public:
  // 借共享所有权保留状态机和交互裁决模型至任务结束。
  MissionPlanModel(std::shared_ptr<Model> stateMachine,
                   std::shared_ptr<Model> interactions);
  // 为一个实体装配任务列表，拒绝空列表或重复实体。
  void bind(std::string entity, std::vector<Mission> missions);
  // 选择最高优先级可行任务；命令拒绝时尝试下一任务。
  void handle(const Event &, const World &, Context &, Commands &) override;

private:
  std::shared_ptr<Model> stateMachine_, interactions_;
  std::map<std::string, std::vector<Mission>> plans_;
};
} // namespace simulation
