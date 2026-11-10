#pragma once
#include "SimulationCore.h"

namespace simulation {
// 条件只读取规则所属实体和该实体阵营当前可见的接触。
struct Condition {
  enum class Kind { ModeEquals, ResourceAtLeast, ContactPresent,
                    AllyModeEquals, All, Any, Not };
  Kind kind = Kind::ModeEquals;
  std::string key;
  std::string value;
  double minimum = 0;
  std::vector<Condition> children;
};

// 仅从归属实体和该方态势递归判断条件，不访问其他阵营的真值。
bool conditionSatisfied(const Condition &condition, const Entity &entity,
                        const World &world, const Situation &situation,
                        Time now);

class ConditionalEventModel : public Model {
public:
  // 绑定一次性规则；后续事件归属于同一实体，触发标记保存在检查点实体中。
  ConditionalEventModel(std::string id, Condition condition, Event action);
  // 条件首次满足时原子地登记触发标记并安排后续事件。
  void handle(const Event &, const World &, Context &, Commands &) override;

private:
  std::string id_;
  Condition condition_;
  Event action_;
};
} // namespace simulation
