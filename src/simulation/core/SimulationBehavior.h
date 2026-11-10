#pragma once
#include "SimulationCore.h"
#include <map>
namespace simulation {
enum class Status { Success, Failure, Running };
struct BehaviorFrame {
  const Entity &entity;
  const Contacts &contacts;
  Time now;
  Commands &commands;
  std::map<std::string, size_t> &cursor;
};
class BehaviorNode {
public:
  // 允许通过行为节点基类释放组合树。
  virtual ~BehaviorNode() = default;
  // 在当前实体和命令上下文中执行一次行为节点。
  virtual Status tick(BehaviorFrame &) = 0;
};
class Sequence : public BehaviorNode {
public:
  Sequence(std::string id, std::vector<std::shared_ptr<BehaviorNode>> children);
  Status tick(BehaviorFrame &) override;

private:
  std::string id_;
  std::vector<std::shared_ptr<BehaviorNode>> children_;
};
class Selector : public BehaviorNode {
public:
  Selector(std::string id, std::vector<std::shared_ptr<BehaviorNode>> children);
  Status tick(BehaviorFrame &) override;

private:
  std::string id_;
  std::vector<std::shared_ptr<BehaviorNode>> children_;
};
class Action : public BehaviorNode {
public:
  using Function = std::function<Status(BehaviorFrame &)>;
  // 保存非空动作回调。
  explicit Action(Function fn) : fn_(std::move(fn)) {
    if (!fn_)
      throw std::invalid_argument("Empty behavior action");
  }
  // 执行动作回调并透传其结果。
  Status tick(BehaviorFrame &frame) override { return fn_(frame); }

private:
  Function fn_;
};
class BehaviorModel : public Model {
public:
  void bind(std::string entity, std::shared_ptr<BehaviorNode> root);
  void handle(const Event &, const World &, Context &, Commands &) override;

private:
  std::map<std::string, std::shared_ptr<BehaviorNode>> trees_;
};
class StateMachine : public Model {
public:
  void transition(std::string from, std::string request, std::string to);
  void handle(const Event &, const World &, Context &, Commands &) override;

private:
  std::map<std::pair<std::string, std::string>, std::string> transitions_;
};
} // namespace simulation
