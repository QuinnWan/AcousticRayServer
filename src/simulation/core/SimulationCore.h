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
struct Event {
  Time at = 0;
  int priority = 0;
  uint64_t sequence = 0;
  uint64_t periodicId = 0;
  std::string type, entity;
  std::map<std::string, double> numbers;
  std::string text;
};
struct Change {
  std::string entity;
  std::function<void(Entity &)> apply;
};
class Commands {
public:
  void change(std::string entity, std::function<void(Entity &)> apply);
  void emit(Event event);

private:
  friend class Engine;
  std::vector<Change> changes_;
  std::vector<Event> events_;
};
struct Context {
  Time now;
  std::mt19937_64 &random;
  const std::function<bool()> interrupted;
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
  Queue pending;
  std::mt19937_64 random;
  size_t journalSize = 0;
  std::map<uint64_t, Periodic> periodic;
  uint64_t nextPeriodic = 1;
};
class Engine {
public:
  explicit Engine(uint64_t seed);
  void addEntity(Entity entity);
  void attach(const std::string &eventType, std::shared_ptr<Model> model);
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
  // 借用尚未移出内存的事件日志。
  const std::vector<Record> &journal() const { return journal_; }
  // 返回含已消费前缀的全局事件总数。
  size_t journalCount() const { return journalOffset_ + journal_.size(); }
  // 将已消费的事件记录移出内存，保留全局事件计数。
  std::vector<Record> drainJournal();
  Checkpoint checkpoint() const;
  void restore(const Checkpoint &state);

private:
  Time now_ = 0;
  uint64_t nextSequence_ = 0;
  World world_;
  Queue pending_;
  std::map<std::string, std::vector<std::shared_ptr<Model>>> models_;
  std::map<uint64_t, Periodic> periodic_;
  uint64_t nextPeriodic_ = 1;
  std::mt19937_64 random_;
  std::vector<Record> journal_;
  size_t journalOffset_ = 0;
  bool paused_ = false;
};
} // namespace simulation
