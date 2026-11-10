#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <queue>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>
namespace simulation {
using Time = int64_t; // 仿真微秒，不与墙上时钟混用。
struct Position {
  double longitude = 0, latitude = 0, depth = 0;
};
struct Entity {
  std::string id;
  std::string side = "independent";
  std::string kind = "generic";
  std::map<std::string, std::string> relationships; // 仅连接同阵营实体。
  Position position;
  double eastMetersPerSecond = 0, northMetersPerSecond = 0,
         verticalMetersPerSecond = 0;
  std::string mode = "idle";
  std::map<std::string, std::map<std::string, double>> components;
  std::map<std::string, double> blackboard;
  std::map<std::string, size_t> treeCursor;
  std::map<std::string, double> observations; // 仅供行为逻辑使用的观测值。
};
using World = std::map<std::string, Entity>;
struct FieldConstraint {
  double minimum = 0;
  double maximum = 0;
  bool required = true;
};
using ComponentContract =
    std::map<std::string, std::map<std::string, FieldConstraint>>;
struct Contact {
  std::string id;
  std::string target;
  std::string source;
  std::string originSide;
  Position estimate;
  Time observedAt = 0;
  Time expiresAt = 0;
  double uncertaintyMeters = 0;
  uint64_t observationCount = 1;
  double eastMetersPerSecond = 0;
  double northMetersPerSecond = 0;
};
using Contacts = std::map<std::string, Contact>;
using Situation = std::map<std::string, Contacts>;
enum class Disposition { Friendly, Neutral, Hostile };
struct SideRelation {
  Disposition disposition = Disposition::Neutral;
  bool shareContacts = false;
};
using Relations = std::map<std::pair<std::string, std::string>, SideRelation>;
struct SideView {
  World ownEntities;
  Contacts contacts;
};
struct Event {
  Time at = 0;
  int priority = 0;
  uint64_t sequence = 0;
  uint64_t periodicId = 0;
  std::string type, entity;
  std::map<std::string, double> numbers;
  std::map<std::string, std::string> labels;
  std::string text;
};
struct Change {
  std::string entity;
  std::function<void(Entity &)> apply;
};
struct RelationChange {
  std::string actor, from, to;
  SideRelation relation;
};
struct ShareRequest {
  std::string actor, to, contactId;
};
class Commands {
public:
  void change(std::string entity, std::function<void(Entity &)> apply);
  void emit(Event event);
  void report(std::string side, Contact contact);
  // 暂存由指定阵营实体发起的关系变更。
  void setRelation(std::string actor, std::string from, std::string to,
                   SideRelation relation);
  // 暂存一次显式接触共享，交由内核验证阵营与有效期。
  void shareContact(std::string actor, std::string to,
                    std::string contactId);
  // 将候选命令整体并入当前事件，供编排模型在裁决成功后提交。
  void absorb(Commands &&other);
  // 借用暂存的后续事件，供编排模型判断交互结果。
  const std::vector<Event> &emitted() const { return events_; }

private:
  friend class Engine;
  friend class InteractionRegistry;
  std::vector<Change> changes_;
  std::vector<Event> events_;
  std::vector<std::pair<std::string, Contact>> reports_;
  std::vector<RelationChange> relations_;
  std::vector<ShareRequest> shares_;
};
struct Context {
  Time now;
  std::mt19937_64 &random;
  const std::function<bool()> interrupted;
  const Situation &situation;
  const Relations &relations;
  // 在模型内部的安全检查点报告协作中断；不修改仿真状态。
  void checkInterruption() const;
};
struct SimulationInterrupted : std::runtime_error {
  using std::runtime_error::runtime_error;
};
class Model {
public:
  // 允许通过基类指针安全释放具体模型。
  virtual ~Model() = default;
  // 根据只读世界和当前事件产生待提交的状态变更。
  virtual void handle(const Event &, const World &, Context &, Commands &) = 0;
};
struct Record {
  Event event;
};
struct QueuedEvent {
  // 按时间、优先级和入队序号建立确定性最小堆顺序。
  bool operator()(const Event &a, const Event &b) const {
    if (a.at != b.at)
      return a.at > b.at;
    if (a.priority != b.priority)
      return a.priority > b.priority;
    return a.sequence > b.sequence;
  }
};
using Queue = std::priority_queue<Event, std::vector<Event>, QueuedEvent>;
struct Periodic {
  std::string type, entity;
  Time interval;
  int priority;
};
struct Checkpoint {
  Time now = 0;
  uint64_t nextSequence = 0;
  World world;
  Situation situation;
  Relations relations;
  Queue pending;
  std::mt19937_64 random;
  size_t journalSize = 0;
  std::map<uint64_t, Periodic> periodic;
  uint64_t nextPeriodic = 1;
  uint64_t nextContactId = 1;
};
class Engine {
public:
  explicit Engine(uint64_t seed);
  // 在加入实体前注册类型和组件数值契约；运行中不可更改。
  void registerType(std::string name, ComponentContract contract);
  void addEntity(Entity entity);
  // 在仿真开始前登记同阵营实体关系，运行期身份和关系保持不可变。
  void setRelationship(const std::string &from, const std::string &role,
                       const std::string &to);
  // 配置从 from 到 to 的有向关系；接触共享只允许友好关系。
  void setRelation(std::string from, std::string to, SideRelation relation);
  void attach(const std::string &eventType, std::shared_ptr<Model> model);
  // 查询事件类型是否已有模型处理，供外部注入事件前校验。
  bool hasModel(const std::string &eventType) const {
    auto found = models_.find(eventType);
    return found != models_.end() && !found->second.empty();
  }
  void schedule(Event event);
  void periodic(const std::string &type, const std::string &entity, Time first,
                Time interval, int priority = 0);
  // 处理同一仿真时刻的事件；中断时保留已完成前缀并回滚当前事件。
  bool step(const std::function<bool()> &interrupted = {});
  // 推进到目标微秒；中断时不跳转到目标时刻。
  void runUntil(Time target, const std::function<bool()> &interrupted = {});
  // 停止后续引擎推进，不修改已经处理的事件。
  void pause() { paused_ = true; }
  // 允许引擎继续处理排队事件。
  void resume() { paused_ = false; }
  // 返回引擎自身的暂停标记。
  bool paused() const { return paused_; }
  // 返回当前仿真微秒。
  Time now() const { return now_; }
  // 读取下一待处理事件的仿真时刻。
  std::optional<Time> nextEventTime() const {
    if (pending_.empty())
      return std::nullopt;
    return pending_.top().at;
  }
  // 借用当前实体世界；调用方不得跨引擎修改保留引用。
  const World &world() const { return world_; }
  // 返回指定阵营的自有实体与未过期接触副本，不暴露其他实体真值。
  SideView view(const std::string &side) const;
  // 借用尚未移出内存的事件日志。
  const std::vector<Record> &journal() const { return journal_; }
  // 返回含已消费前缀的全局事件总数。
  size_t journalCount() const { return journalOffset_ + journal_.size(); }
  // 将已消费的事件记录移出内存，保留全局事件计数。
  std::vector<Record> drainJournal();
  Checkpoint checkpoint() const;
  void restore(const Checkpoint &state);

private:
  // 校验实体类型及其全部组件字段，不修改状态。
  void validateComponents(const Entity &entity) const;
  Time now_ = 0;
  uint64_t nextSequence_ = 0;
  World world_;
  std::map<std::string, ComponentContract> types_;
  Situation situation_;
  Relations relations_;
  Queue pending_;
  std::map<std::string, std::vector<std::shared_ptr<Model>>> models_;
  std::map<uint64_t, Periodic> periodic_;
  uint64_t nextPeriodic_ = 1;
  uint64_t nextContactId_ = 1;
  std::mt19937_64 random_;
  std::vector<Record> journal_;
  size_t journalOffset_ = 0;
  bool paused_ = false;
};
} // namespace simulation
