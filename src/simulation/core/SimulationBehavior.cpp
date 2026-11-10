#include "SimulationBehavior.h"
namespace simulation {
// 建立非空顺序节点，并以节点 ID 记录可恢复的运行游标。
Sequence::Sequence(std::string id,
                   std::vector<std::shared_ptr<BehaviorNode>> children)
    : id_(std::move(id)), children_(std::move(children)) {
  if (id_.empty() || children_.empty())
    throw std::invalid_argument("Invalid sequence");
}
// 按顺序执行子行为并保留运行游标。
Status Sequence::tick(BehaviorFrame &frame) {
  auto &index = frame.cursor[id_];
  while (index < children_.size()) {
    auto status = children_[index]->tick(frame);
    if (status == Status::Running)
      return status;
    if (status == Status::Failure) {
      index = 0;
      return status;
    }
    ++index;
  }
  index = 0;
  return Status::Success;
}
// 建立非空选择节点，并以节点 ID 记录可恢复的运行游标。
Selector::Selector(std::string id,
                   std::vector<std::shared_ptr<BehaviorNode>> children)
    : id_(std::move(id)), children_(std::move(children)) {
  if (id_.empty() || children_.empty())
    throw std::invalid_argument("Invalid selector");
}
// 依次尝试子行为直到一个成功或仍在运行。
Status Selector::tick(BehaviorFrame &frame) {
  auto &index = frame.cursor[id_];
  while (index < children_.size()) {
    auto status = children_[index]->tick(frame);
    if (status == Status::Running)
      return status;
    if (status == Status::Success) {
      index = 0;
      return status;
    }
    ++index;
  }
  index = 0;
  return Status::Failure;
}
// 将实体 ID 绑定到行为树根节点。
void BehaviorModel::bind(std::string entity,
                         std::shared_ptr<BehaviorNode> root) {
  if (entity.empty() || !root)
    throw std::invalid_argument("Invalid behavior binding");
  trees_[std::move(entity)] = std::move(root);
}
// 执行实体行为树，并把游标及结果作为事件事务中的变更。
void BehaviorModel::handle(const Event &event, const World &world,
                           Context &context, Commands &out) {
  auto tree = trees_.find(event.entity);
  if (tree == trees_.end())
    return;
  auto entity = world.find(event.entity);
  if (entity == world.end())
    throw std::out_of_range("Behavior entity not found");
  auto memory = entity->second.treeCursor;
  Contacts visibleContacts;
  auto side = context.situation.find(entity->second.side);
  if (side != context.situation.end())
    for (const auto &item : side->second)
      if (item.second.expiresAt > context.now) {
        auto contact = item.second;
        contact.target.clear();
        visibleContacts.emplace(item.first, std::move(contact));
      }
  BehaviorFrame frame{entity->second, visibleContacts, context.now, out, memory};
  auto status = tree->second->tick(frame);
  // 在事件提交时一次性写回行为游标和状态。
  out.change(event.entity,
             [memory = std::move(memory), status](Entity &target) mutable {
               target.treeCursor = std::move(memory);
               target.blackboard["behavior_status"] = double(int(status));
             });
}
// 注册源状态与请求对应的目标状态。
void StateMachine::transition(std::string from, std::string request,
                              std::string to) {
  if (from.empty() || request.empty() || to.empty())
    throw std::invalid_argument("Invalid state transition");
  transitions_[{std::move(from), std::move(request)}] = std::move(to);
}
// 沿层级状态向上查找转换，并将目标模式加入待提交变更。
void StateMachine::handle(const Event &event, const World &world, Context &,
                          Commands &out) {
  auto entity = world.find(event.entity);
  if (entity == world.end())
    throw std::out_of_range("State-machine entity not found");
  std::string scope = entity->second.mode;
  auto found = transitions_.end();
  while (true) {
    found = transitions_.find({scope, event.text});
    if (found != transitions_.end())
      break;
    auto parent = scope.rfind('.');
    if (parent == std::string::npos)
      throw std::invalid_argument("Illegal state transition");
    scope.resize(parent);
  }
  // 在事件事务提交时切换实体模式。
  out.change(event.entity,
             [next = found->second](Entity &target) { target.mode = next; });
}
} // namespace simulation
