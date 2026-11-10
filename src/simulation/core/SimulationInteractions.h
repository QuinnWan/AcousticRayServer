#pragma once
#include "SimulationCore.h"

namespace simulation {
// 可扩展的交互拒绝原因；数值写入结果事件，便于日志分析。
enum class InteractionReason {
  None = 0,
  UnknownTarget = 1,
  Unauthorized = 2,
  InsufficientResource = 3
};
struct InteractionDecision {
  bool accepted = false;
  InteractionReason reason = InteractionReason::None;
};
class InteractionRule {
public:
  virtual ~InteractionRule() = default;
  // 使用只读世界裁决一次交互；候选变更在拒绝时由注册器丢弃。
  virtual InteractionDecision adjudicate(const Event &, const World &,
                                         Context &, Commands &) = 0;
};
class InteractionRegistry : public Model {
public:
  // 将交互事件类型绑定到唯一规则，拒绝重复注册。
  void registerRule(std::string type, std::shared_ptr<InteractionRule> rule);
  // 执行对应规则，并为接受或拒绝统一生成结果事件。
  void handle(const Event &, const World &, Context &, Commands &) override;

private:
  std::map<std::string, std::shared_ptr<InteractionRule>> rules_;
  bool started_ = false;
};
// 将想定中的关系变更与显式接触共享转为内核事务命令。
class SideControlModel : public Model {
public:
  void handle(const Event &, const World &, Context &, Commands &) override;
};
} // namespace simulation
