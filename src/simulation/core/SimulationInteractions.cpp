#include "SimulationInteractions.h"
#include <iterator>

namespace simulation {
// 注册交互类型并保持配置在运行期间不可变。
void InteractionRegistry::registerRule(
    std::string type, std::shared_ptr<InteractionRule> rule) {
  if (started_ || type.empty() || !rule ||
      !rules_.emplace(std::move(type), std::move(rule)).second)
    throw std::invalid_argument("Invalid or duplicate interaction rule");
}
// 用独立命令缓冲区隔离拒绝结果，并生成结构化裁决记录。
void InteractionRegistry::handle(const Event &event, const World &world,
                                 Context &context, Commands &out) {
  auto rule = event.type == "interaction" ? event.labels.find("rule")
                                           : event.labels.end();
  auto key = rule == event.labels.end() ? event.type : rule->second;
  auto found = rules_.find(key);
  if (found == rules_.end())
    throw std::invalid_argument("Unregistered interaction type");
  started_ = true;
  Commands proposed;
  auto decision = found->second->adjudicate(event, world, context, proposed);
  if (decision.accepted) {
    if (decision.reason != InteractionReason::None)
      throw std::logic_error("Accepted interaction has rejection reason");
    out.changes_.insert(out.changes_.end(),
                        std::make_move_iterator(proposed.changes_.begin()),
                        std::make_move_iterator(proposed.changes_.end()));
    out.events_.insert(out.events_.end(),
                       std::make_move_iterator(proposed.events_.begin()),
                       std::make_move_iterator(proposed.events_.end()));
    out.reports_.insert(out.reports_.end(),
                        std::make_move_iterator(proposed.reports_.begin()),
                        std::make_move_iterator(proposed.reports_.end()));
    out.relations_.insert(out.relations_.end(),
                          std::make_move_iterator(proposed.relations_.begin()),
                          std::make_move_iterator(proposed.relations_.end()));
    out.shares_.insert(out.shares_.end(),
                       std::make_move_iterator(proposed.shares_.begin()),
                       std::make_move_iterator(proposed.shares_.end()));
  } else if (decision.reason == InteractionReason::None) {
    throw std::logic_error("Rejected interaction needs reason");
  }
  Event result;
  result.at = context.now;
  result.priority = event.priority;
  result.type = "interaction_result";
  result.entity = event.entity;
  result.text = event.text;
  result.labels = event.labels;
  result.labels["rule"] = key;
  result.numbers["accepted"] = decision.accepted ? 1 : 0;
  result.numbers["reason_code"] = double(int(decision.reason));
  auto amount = event.numbers.find("amount");
  if (amount != event.numbers.end())
    result.numbers["amount"] = amount->second;
  out.emit(std::move(result));
}
// 按有向关系授权信息交换，并记录成功或预期拒绝。
void SideControlModel::handle(const Event &event, const World &world,
                              Context &context, Commands &out) {
  auto actor = world.find(event.entity);
  if (actor == world.end())
    throw std::invalid_argument("Unknown side control actor");
  auto destination = event.labels.find("to_side");
  if (destination == event.labels.end() || destination->second.empty())
    throw std::invalid_argument("Missing destination side");
  const auto &from = actor->second.side;
  const auto &to = destination->second;
  if (event.type == "relation_change") {
    auto status = event.labels.find("status");
    auto sharing = event.labels.find("share_contacts");
    if (status == event.labels.end() || sharing == event.labels.end())
      throw std::invalid_argument("Missing side relation fields");
    SideRelation relation;
    if (status->second == "friendly")
      relation.disposition = Disposition::Friendly;
    else if (status->second == "neutral")
      relation.disposition = Disposition::Neutral;
    else if (status->second == "hostile")
      relation.disposition = Disposition::Hostile;
    else
      throw std::invalid_argument("Invalid relation status");
    if (sharing->second != "true" && sharing->second != "false")
      throw std::invalid_argument("Invalid contact sharing flag");
    relation.shareContacts = sharing->second == "true";
    out.setRelation(event.entity, from, to, relation);
    return;
  }
  if (event.type != "share_contact" || event.text.empty())
    throw std::invalid_argument("Invalid side control event");
  bool allowed = false;
  auto relation = context.relations.find({from, to});
  auto side = context.situation.find(from);
  if (relation != context.relations.end() &&
      relation->second.disposition == Disposition::Friendly &&
      relation->second.shareContacts && side != context.situation.end()) {
    auto contact = side->second.find(event.text);
    allowed = contact != side->second.end() &&
              contact->second.expiresAt > context.now &&
              contact->second.originSide == from;
  }
  if (allowed)
    out.shareContact(event.entity, to, event.text);
  Event result;
  result.at = context.now;
  result.priority = event.priority;
  result.type = "share_result";
  result.entity = event.entity;
  result.text = event.text;
  result.labels["to_side"] = to;
  result.numbers["accepted"] = allowed ? 1 : 0;
  out.emit(std::move(result));
}
} // namespace simulation
