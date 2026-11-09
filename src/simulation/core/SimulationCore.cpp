#include "SimulationCore.h"
#include <cmath>
#include <limits>
namespace simulation {
// 在事件边界或模型内部检查任务中断请求。
void Context::checkInterruption() const {
  if (interrupted && interrupted())
    throw SimulationInterrupted("Simulation interrupted");
}
// 收集经校验的实体修改，供当前事件事务提交。
void Commands::change(std::string entity, std::function<void(Entity &)> apply) {
  if (entity.empty() || !apply)
    throw std::invalid_argument("Invalid state change");
  changes_.push_back({std::move(entity), std::move(apply)});
}
// 收集模型发出的后续事件。
void Commands::emit(Event event) { events_.push_back(std::move(event)); }
// 以指定种子建立可复现的随机流。
Engine::Engine(uint64_t seed) : random_(seed) {}
// 向世界加入位置合法且 ID 唯一的实体。
void Engine::addEntity(Entity entity) {
  if (entity.id.empty() || !std::isfinite(entity.position.longitude) ||
      !std::isfinite(entity.position.latitude) ||
      !std::isfinite(entity.position.depth) ||
      entity.position.longitude < -180 || entity.position.longitude > 180 ||
      entity.position.latitude <= -85 || entity.position.latitude >= 85 ||
      entity.position.depth < 0)
    throw std::invalid_argument("Invalid entity");
  auto id = entity.id;
  if (!world_.emplace(id, std::move(entity)).second)
    throw std::invalid_argument("Duplicate entity ID");
}
// 将非空模型绑定到事件类型，允许同类事件调用多个模型。
void Engine::attach(const std::string &type, std::shared_ptr<Model> model) {
  if (type.empty() || !model)
    throw std::invalid_argument("Invalid model attachment");
  models_[type].push_back(std::move(model));
}
// 将事件按时间、优先级和稳定序号加入队列。
void Engine::schedule(Event event) {
  if (event.at < now_ || event.type.empty() ||
      nextSequence_ == std::numeric_limits<uint64_t>::max())
    throw std::invalid_argument("Invalid scheduled event");
  event.sequence = nextSequence_++;
  pending_.push(std::move(event));
}
// 注册周期事件，并安排其首次执行。
void Engine::periodic(const std::string &type, const std::string &entity,
                      Time first, Time interval, int priority) {
  if (interval <= 0 || first < now_ ||
      nextPeriodic_ == std::numeric_limits<uint64_t>::max())
    throw std::invalid_argument("Invalid periodic schedule");
  auto id = nextPeriodic_;
  periodic_.emplace(id, Periodic{type, entity, interval, priority});
  Event e;
  e.type = type;
  e.entity = entity;
  e.at = first;
  e.priority = priority;
  e.periodicId = id;
  schedule(e);
  ++nextPeriodic_;
}
// 原子处理最早仿真时刻的全部事件；模型失败时撤销当前事件。
bool Engine::step(const std::function<bool()> &interrupted) {
  if (paused_ || pending_.empty())
    return false;
  Time tick = pending_.top().at;
  size_t processed = 0;
  while (!pending_.empty() && pending_.top().at == tick) {
    Context context{now_, random_, interrupted};
    context.checkInterruption();
    if (++processed > 100000)
      throw std::runtime_error("Same-time event budget exceeded");
    Event event = pending_.top();
    pending_.pop();
    Time previousTime = now_;
    auto previousRandom = random_;
    now_ = event.at;
    World candidate = world_;
    Commands commands;
    context.now = now_;
    try {
      auto found = models_.find(event.type);
      if (found != models_.end())
        for (const auto &model : found->second)
          model->handle(event, world_, context, commands);
      context.checkInterruption();
      for (auto &change : commands.changes_) {
        auto entity = candidate.find(change.entity);
        if (entity == candidate.end())
          throw std::out_of_range("State change targets unknown entity");
        change.apply(entity->second);
      }
      context.checkInterruption();
    } catch (...) {
      now_ = previousTime;
      random_ = previousRandom;
      pending_.push(std::move(event));
      throw;
    }
    Queue staged = pending_;
    uint64_t sequence = nextSequence_;
    // 在暂存队列中验证并安排模型产生的事件。
    auto enqueue = [&](Event next) {
      if (next.at < now_ || next.type.empty() ||
          sequence == std::numeric_limits<uint64_t>::max())
        throw std::invalid_argument("Invalid emitted event");
      if (next.at == now_ && next.priority < event.priority)
        throw std::invalid_argument("Same-time event cannot precede its cause");
      next.sequence = sequence++;
      staged.push(std::move(next));
    };
    try {
      for (auto &emitted : commands.events_)
        enqueue(std::move(emitted));
      if (event.periodicId) {
        auto it = periodic_.find(event.periodicId);
        if (it != periodic_.end()) {
          if (it->second.interval > std::numeric_limits<Time>::max() - now_)
            throw std::overflow_error("Simulation time overflow");
          Event next;
          next.at = now_ + it->second.interval;
          next.priority = it->second.priority;
          next.type = it->second.type;
          next.entity = it->second.entity;
          next.periodicId = event.periodicId;
          enqueue(std::move(next));
        }
      }
      context.checkInterruption();
    } catch (...) {
      now_ = previousTime;
      random_ = previousRandom;
      pending_.push(std::move(event));
      throw;
    }
    // State and newly scheduled events become visible together.
    world_.swap(candidate);
    pending_.swap(staged);
    nextSequence_ = sequence;
    journal_.push_back({event});
  }
  return true;
}
// 推进至目标微秒，依次处理期间所有事件。
void Engine::runUntil(Time target,
                      const std::function<bool()> &interrupted) {
  if (target < now_)
    throw std::invalid_argument("Target precedes current time");
  while (!paused_ && !pending_.empty() && pending_.top().at <= target)
    step(interrupted);
  Context context{now_, random_, interrupted};
  context.checkInterruption();
  if (!paused_)
    now_ = target;
}
// 复制时间、世界、队列和随机流作为可恢复检查点。
Checkpoint Engine::checkpoint() const {
  return {now_,    nextSequence_,   world_,    pending_,
          random_, journalCount(), periodic_, nextPeriodic_};
}
// 还原检查点，保留与其事件总数一致的日志前缀。
void Engine::restore(const Checkpoint &s) {
  if (s.journalSize > journalCount() && !journal_.empty())
    throw std::invalid_argument("Checkpoint belongs to another history");
  now_ = s.now;
  nextSequence_ = s.nextSequence;
  world_ = s.world;
  pending_ = s.pending;
  random_ = s.random;
  if (s.journalSize < journalOffset_) {
    journal_.clear();
    journalOffset_ = s.journalSize;
  } else if (s.journalSize <= journalCount()) {
    journal_.resize(s.journalSize - journalOffset_);
  } else {
    journalOffset_ = s.journalSize;
  }
  periodic_ = s.periodic;
  nextPeriodic_ = s.nextPeriodic;
  paused_ = false;
}
// 取出尚未持久化的事件，并推进日志偏移。
std::vector<Record> Engine::drainJournal() {
  journalOffset_ += journal_.size();
  std::vector<Record> records;
  records.swap(journal_);
  return records;
}
} // namespace simulation
