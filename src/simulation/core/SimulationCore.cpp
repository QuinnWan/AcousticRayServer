#include "SimulationCore.h"
#include "SimulationGeometry.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <iterator>
#include <type_traits>
namespace simulation {
namespace {
constexpr double radians = 3.14159265358979323846 / 180.;
// 根据上一条轨迹的平面速度预测当前观测时刻的位置。
Position predicted(const Contact &track, Time now) {
  auto result = track.estimate;
  if (now <= track.observedAt)
    return result;
  double seconds = double(now - track.observedAt) / 1e6;
  result = advancePosition(result, track.eastMetersPerSecond,
                           track.northMetersPerSecond, 0, seconds);
  result.latitude = std::max(-85., std::min(85., result.latitude));
  return result;
}
// 按估计位置和误差门限选择最近有效轨迹，不读取内部真值目标 ID。
Contacts::iterator associate(Contacts &tracks, const Contact &observation,
                             Time now) {
  auto best = tracks.end();
  double bestScore = std::numeric_limits<double>::infinity();
  double secondScore = std::numeric_limits<double>::infinity();
  for (auto it = tracks.begin(); it != tracks.end(); ++it) {
    const auto &track = it->second;
    if (track.expiresAt <= now || track.observedAt > now)
      continue;
    auto gate = std::min(5000.,
                         std::max(25., 2 * (track.uncertaintyMeters +
                                             observation.uncertaintyMeters)));
    auto distance = geographicDistanceMeters(predicted(track, now),
                                             observation.estimate);
    auto score = distance / gate;
    if (score <= 1 && score < bestScore) {
      secondScore = bestScore;
      best = it;
      bestScore = score;
    } else if (score <= 1 && score < secondScore)
      secondScore = score;
  }
  if (secondScore - bestScore < .1)
    return tracks.end();
  return best;
}
// 使用固定增益的 alpha-beta 滤波更新位置与平面速度。
void updateTrack(Contact &observation, const Contact &previous, Time now) {
  constexpr double alpha = .65, beta = .2;
  auto forecast = predicted(previous, now);
  auto east = std::remainder(
      observation.estimate.longitude - forecast.longitude, 360.) *
      111320 * std::cos(forecast.latitude * radians);
  auto north = (observation.estimate.latitude - forecast.latitude) * 111320;
  observation.estimate.longitude = std::remainder(
      forecast.longitude + alpha * east /
                               (111320 * std::cos(forecast.latitude * radians)),
      360.);
  observation.estimate.latitude = std::max(
      -85., std::min(85., forecast.latitude + alpha * north / 111320));
  auto seconds = double(now - previous.observedAt) / 1e6;
  observation.eastMetersPerSecond = previous.eastMetersPerSecond;
  observation.northMetersPerSecond = previous.northMetersPerSecond;
  if (seconds >= 1) {
    observation.eastMetersPerSecond += beta * east / seconds;
    observation.northMetersPerSecond += beta * north / seconds;
  }
  observation.uncertaintyMeters =
      std::max(previous.uncertaintyMeters, observation.uncertaintyMeters);
}
} // namespace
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
// 收集阵营接触更新，与实体变更在同一事件事务中提交。
void Commands::report(std::string side, Contact contact) {
  if (side.empty() || contact.target.empty() || contact.source.empty() ||
      !std::isfinite(contact.estimate.longitude) ||
      !std::isfinite(contact.estimate.latitude) ||
      !std::isfinite(contact.estimate.depth) ||
      contact.estimate.longitude < -180 || contact.estimate.longitude > 180 ||
      contact.estimate.latitude < -85 || contact.estimate.latitude > 85 ||
      contact.estimate.depth < 0 ||
      !std::isfinite(contact.uncertaintyMeters) ||
      contact.uncertaintyMeters < 0 || contact.observedAt < 0 ||
      contact.expiresAt <= contact.observedAt)
    throw std::invalid_argument("Invalid contact report");
  reports_.emplace_back(std::move(side), std::move(contact));
}
// 收集有向阵营关系变更供事件提交时验证。
void Commands::setRelation(std::string actor, std::string from,
                           std::string to, SideRelation relation) {
  if (actor.empty() || from.empty() || to.empty() || from == to ||
      (relation.shareContacts &&
       relation.disposition != Disposition::Friendly))
    throw std::invalid_argument("Invalid staged side relation");
  relations_.push_back({std::move(actor), std::move(from), std::move(to),
                        relation});
}
// 收集一次显式信息交换请求供内核验证。
void Commands::shareContact(std::string actor, std::string to,
                            std::string contactId) {
  if (actor.empty() || to.empty() || contactId.empty())
    throw std::invalid_argument("Invalid contact share request");
  shares_.push_back({std::move(actor), std::move(to), std::move(contactId)});
}
// 合并已经裁决的候选命令；失败候选应直接丢弃而不调用此方法。
void Commands::absorb(Commands &&other) {
  changes_.insert(changes_.end(),
                  std::make_move_iterator(other.changes_.begin()),
                  std::make_move_iterator(other.changes_.end()));
  events_.insert(events_.end(),
                 std::make_move_iterator(other.events_.begin()),
                 std::make_move_iterator(other.events_.end()));
  reports_.insert(reports_.end(),
                  std::make_move_iterator(other.reports_.begin()),
                  std::make_move_iterator(other.reports_.end()));
  relations_.insert(relations_.end(),
                    std::make_move_iterator(other.relations_.begin()),
                    std::make_move_iterator(other.relations_.end()));
  shares_.insert(shares_.end(),
                 std::make_move_iterator(other.shares_.begin()),
                 std::make_move_iterator(other.shares_.end()));
}
// 以指定种子建立可复现的随机流。
Engine::Engine(uint64_t seed) : random_(seed) {}
// 注册具有确定性字段边界的实体类型，防止后续事件生成非法资源。
void Engine::registerType(std::string name, ComponentContract contract) {
  if (name.empty() || !world_.empty() || now_ != 0 ||
      journalCount() != 0 || !std::all_of(contract.begin(), contract.end(),
          [](const auto &component) {
            if (component.first.empty()) return false;
            for (const auto &field : component.second)
              if (field.first.empty() || !std::isfinite(field.second.minimum) ||
                  !std::isfinite(field.second.maximum) ||
                  field.second.minimum > field.second.maximum)
                return false;
            return true;
          }) ||
      !types_.emplace(std::move(name), std::move(contract)).second)
    throw std::invalid_argument("Invalid or duplicate entity type");
}

// 检查所有声明字段的存在性和数值范围，并拒绝未声明组件。
void Engine::validateComponents(const Entity &entity) const {
  if (entity.kind.empty())
    throw std::invalid_argument("Empty entity type");
  if (types_.empty())
    return;
  auto type = types_.find(entity.kind);
  if (type == types_.end())
    throw std::invalid_argument("Unknown entity type");
  for (const auto &component : entity.components) {
    auto declared = type->second.find(component.first);
    if (declared == type->second.end())
      throw std::invalid_argument("Undeclared entity component");
    for (const auto &field : component.second) {
      auto rule = declared->second.find(field.first);
      if (rule == declared->second.end() || !std::isfinite(field.second) ||
          field.second < rule->second.minimum ||
          field.second > rule->second.maximum)
        throw std::invalid_argument("Entity component violates contract");
    }
  }
  for (const auto &component : type->second)
    for (const auto &field : component.second)
      if (field.second.required) {
        auto values = entity.components.find(component.first);
        if (values == entity.components.end() ||
            !values->second.count(field.first))
          throw std::invalid_argument("Required entity field missing");
      }
}
// 向世界加入位置合法且 ID 唯一的实体。
void Engine::addEntity(Entity entity) {
  if (entity.id.empty() || entity.side.empty() || entity.kind.empty() ||
      !entity.relationships.empty() ||
      !std::isfinite(entity.position.longitude) ||
      !std::isfinite(entity.position.latitude) ||
      !std::isfinite(entity.position.depth) ||
      entity.position.longitude < -180 || entity.position.longitude > 180 ||
      entity.position.latitude <= -85 || entity.position.latitude >= 85 ||
      entity.position.depth < 0)
    throw std::invalid_argument("Invalid entity");
  validateComponents(entity);
  auto id = entity.id;
  if (!world_.emplace(id, std::move(entity)).second)
    throw std::invalid_argument("Duplicate entity ID");
}
// 只允许现存同阵营实体之间的有名关系，防止阵营视图泄露敌方 ID。
void Engine::setRelationship(const std::string &from, const std::string &role,
                             const std::string &to) {
  auto source = world_.find(from), target = world_.find(to);
  if (source == world_.end() || target == world_.end() || from == to ||
      role.empty() || source->second.side != target->second.side ||
      now_ != 0 || journalCount() != 0 ||
      !source->second.relationships.emplace(role, to).second)
    throw std::invalid_argument("Invalid entity relationship");
}
// 在仿真开始前设置有向阵营关系，禁止非友好方自动共享接触。
void Engine::setRelation(std::string from, std::string to,
                         SideRelation relation) {
  if (from.empty() || to.empty() || from == to ||
      (relation.shareContacts &&
       relation.disposition != Disposition::Friendly) ||
      now_ != 0 || journalCount() != 0)
    throw std::invalid_argument("Invalid side relation");
  auto known = [&](const std::string &side) {
    return std::any_of(world_.begin(), world_.end(), [&](const auto &item) {
      return item.second.side == side;
    });
  };
  if (!known(from) || !known(to) ||
      !relations_.emplace(std::make_pair(std::move(from), std::move(to)),
                          relation).second)
    throw std::invalid_argument("Unknown or duplicate side relation");
}
// 将非空模型绑定到事件类型，允许同类事件调用多个模型。
void Engine::attach(const std::string &type, std::shared_ptr<Model> model) {
  if (type.empty() || !model)
    throw std::invalid_argument("Invalid model attachment");
  models_[type].push_back(std::move(model));
}
// 构造阵营可见视图，过期接触不会交给调用方。
SideView Engine::view(const std::string &side) const {
  if (side.empty())
    throw std::invalid_argument("Empty side");
  SideView result;
  for (const auto &entry : world_)
    if (entry.second.side == side)
      result.ownEntities.emplace(entry);
  auto found = situation_.find(side);
  if (found != situation_.end())
    for (const auto &entry : found->second)
      if (entry.second.expiresAt > now_) {
        auto visible = entry.second;
        visible.target.clear();
        result.contacts.emplace(entry.first, std::move(visible));
      }
  return result;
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
  static_assert(std::is_nothrow_swappable<Entity>::value,
                "Fast transaction commit requires noexcept entity swap");
  static_assert(std::is_nothrow_move_constructible<Event>::value,
                "Fast journal append requires noexcept event move");
  if (paused_ || pending_.empty())
    return false;
  // 提前按几何级数扩容，提交后向日志追加事件不会再分配内存。
  auto reserveJournal = [&] {
    if (journal_.size() == journal_.capacity()) {
      const auto capacity = journal_.capacity();
      const auto next = capacity > journal_.max_size() / 2
                            ? journal_.max_size() : std::max<size_t>(1, capacity * 2);
      journal_.reserve(next);
    }
  };
  Time tick = pending_.top().at;
  size_t processed = 0;
  while (!pending_.empty() && pending_.top().at == tick) {
    Context context{now_, random_, interrupted, situation_, relations_};
    context.checkInterruption();
    if (++processed > 100000)
      throw std::runtime_error("Same-time event budget exceeded");
    Event event = pending_.top();
    pending_.pop();
    Time previousTime = now_;
    auto previousRandom = random_;
    now_ = event.at;
    World candidate;
    Situation candidateSituation;
    Relations candidateRelations;
    uint64_t candidateContactId = nextContactId_;
    Commands commands;
    bool simple = false;
    context.now = now_;
    try {
      auto found = models_.find(event.type);
      if (found != models_.end())
        for (const auto &model : found->second)
          model->handle(event, world_, context, commands);
      context.checkInterruption();
      simple = commands.reports_.empty() && commands.relations_.empty() &&
               commands.shares_.empty();
      if (!simple) {
        candidate = world_;
        candidateSituation = situation_;
        candidateRelations = relations_;
      }
      for (auto &change : commands.changes_) {
        auto original = world_.find(change.entity);
        if (original == world_.end())
          throw std::out_of_range("State change targets unknown entity");
        if (simple)
          candidate.try_emplace(change.entity, original->second);
        auto entity = candidate.find(change.entity);
        change.apply(entity->second);
        if (entity->second.id != change.entity ||
            entity->second.kind != world_.at(change.entity).kind ||
            entity->second.side != world_.at(change.entity).side ||
            entity->second.relationships !=
                world_.at(change.entity).relationships)
          throw std::invalid_argument("Entity identity and side are immutable");
        validateComponents(entity->second);
      }
      for (const auto &change : commands.relations_) {
        auto actor = candidate.find(change.actor);
        auto known = [&](const std::string &side) {
          return std::any_of(candidate.begin(), candidate.end(),
                             [&](const auto &item) {
                               return item.second.side == side;
                             });
        };
        if (actor == candidate.end() || actor->second.side != change.from ||
            !known(change.to))
          throw std::invalid_argument("Unauthorized side relation change");
        candidateRelations[{change.from, change.to}] = change.relation;
      }
      for (const auto &report : commands.reports_) {
        auto contact = report.second;
        auto source = candidate.find(contact.source);
        if (source == candidate.end() || !candidate.count(contact.target) ||
            contact.observedAt != now_)
          throw std::invalid_argument("Contact report violates side or time");
        const auto &origin = source->second.side;
        if (!contact.originSide.empty() && contact.originSide != origin)
          throw std::invalid_argument("Contact origin does not match source");
        contact.originSide = origin;
        if (report.first != origin) {
          auto relation = candidateRelations.find({origin, report.first});
          if (relation == candidateRelations.end() ||
              relation->second.disposition != Disposition::Friendly ||
              !relation->second.shareContacts)
            throw std::invalid_argument("Contact sharing is not authorized");
        }
        auto &contacts = candidateSituation[report.first];
        for (auto it = contacts.begin(); it != contacts.end();) {
          if (it->second.expiresAt <= now_)
            it = contacts.erase(it);
          else
            ++it;
        }
        contact.observationCount = 1;
        contact.eastMetersPerSecond = 0;
        contact.northMetersPerSecond = 0;
        auto existing = associate(contacts, contact, now_);
        if (existing != contacts.end()) {
          contact.id = existing->first;
          const auto &previous = existing->second;
          if (previous.observationCount == std::numeric_limits<uint64_t>::max())
            throw std::overflow_error("Track observation count exhausted");
          contact.observationCount = previous.observationCount + 1;
          updateTrack(contact, previous, now_);
        } else {
          if (candidateContactId == std::numeric_limits<uint64_t>::max())
            throw std::overflow_error("Contact ID exhausted");
          contact.id = "contact-" + std::to_string(candidateContactId++);
        }
        contacts[contact.id] = std::move(contact);
      }
      for (const auto &share : commands.shares_) {
        auto actor = candidate.find(share.actor);
        if (actor == candidate.end())
          throw std::invalid_argument("Unknown contact sharing actor");
        const auto &from = actor->second.side;
        auto relation = candidateRelations.find({from, share.to});
        auto sourceSide = candidateSituation.find(from);
        if (relation == candidateRelations.end() ||
            relation->second.disposition != Disposition::Friendly ||
            !relation->second.shareContacts ||
            sourceSide == candidateSituation.end())
          throw std::invalid_argument("Contact sharing is not authorized");
        auto found = sourceSide->second.find(share.contactId);
        if (found == sourceSide->second.end() ||
            found->second.expiresAt <= now_ ||
            found->second.originSide != from)
          throw std::invalid_argument("Contact unavailable for sharing");
        auto contact = found->second;
        auto &recipient = candidateSituation[share.to];
        auto existing = associate(recipient, contact, now_);
        if (existing != recipient.end() &&
            existing->second.observedAt >= contact.observedAt)
          continue;
        if (existing != recipient.end()) {
          if (existing->second.observationCount ==
              std::numeric_limits<uint64_t>::max())
            throw std::overflow_error("Track observation count exhausted");
          contact.id = existing->first;
          contact.observationCount =
              std::max(contact.observationCount,
                       existing->second.observationCount + 1);
        } else {
          if (candidateContactId == std::numeric_limits<uint64_t>::max())
            throw std::overflow_error("Contact ID exhausted");
          contact.id = "contact-" + std::to_string(candidateContactId++);
        }
        recipient[contact.id] = std::move(contact);
      }
      context.checkInterruption();
    } catch (...) {
      now_ = previousTime;
      random_ = previousRandom;
      pending_.push(std::move(event));
      throw;
    }
    // 常见的单实体事务无需复制全部世界和待处理队列。
    if (simple && commands.events_.empty()) {
      try {
        context.checkInterruption();
        Event next;
        bool reschedule = false;
        if (event.periodicId) {
          auto it = periodic_.find(event.periodicId);
          if (it != periodic_.end()) {
            if (it->second.interval > std::numeric_limits<Time>::max() - now_ ||
                nextSequence_ == std::numeric_limits<uint64_t>::max())
              throw std::overflow_error("Simulation time or sequence overflow");
            next.at = now_ + it->second.interval;
            next.priority = it->second.priority;
            next.type = it->second.type;
            next.entity = it->second.entity;
            next.periodicId = event.periodicId;
            next.sequence = nextSequence_;
            reschedule = true;
          }
        }
        reserveJournal();
        if (reschedule)
          pending_.push(std::move(next));
        for (auto &change : candidate)
          std::swap(world_.at(change.first), change.second);
        if (reschedule)
          ++nextSequence_;
        journal_.push_back({std::move(event)});
        continue;
      } catch (...) {
        now_ = previousTime;
        random_ = previousRandom;
        pending_.push(std::move(event));
        throw;
      }
    }
    Queue staged;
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
      staged = pending_;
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
      reserveJournal();
    } catch (...) {
      now_ = previousTime;
      random_ = previousRandom;
      pending_.push(std::move(event));
      throw;
    }
    // State and newly scheduled events become visible together.
    if (simple) {
      for (auto &change : candidate)
        std::swap(world_.at(change.first), change.second);
    } else {
      world_.swap(candidate);
      situation_.swap(candidateSituation);
      relations_.swap(candidateRelations);
    }
    nextContactId_ = candidateContactId;
    pending_.swap(staged);
    nextSequence_ = sequence;
    journal_.push_back({std::move(event)});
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
  Context context{now_, random_, interrupted, situation_, relations_};
  context.checkInterruption();
  if (!paused_)
    now_ = target;
}
// 复制时间、世界、队列和随机流作为可恢复检查点。
Checkpoint Engine::checkpoint() const {
  return {now_,    nextSequence_,   world_,    situation_, relations_, pending_,
          random_, journalCount(), periodic_, nextPeriodic_, nextContactId_};
}
// 还原检查点，保留与其事件总数一致的日志前缀。
void Engine::restore(const Checkpoint &s) {
  if (s.journalSize > journalCount() && !journal_.empty())
    throw std::invalid_argument("Checkpoint belongs to another history");
  for (const auto &entry : s.world)
    validateComponents(entry.second);
  for (const auto &entry : s.world)
    for (const auto &relation : entry.second.relationships) {
      auto target = s.world.find(relation.second);
      if (relation.first.empty() || target == s.world.end() ||
          target->first == entry.first ||
          target->second.side != entry.second.side)
        throw std::invalid_argument("Invalid checkpoint entity relationship");
    }
  now_ = s.now;
  nextSequence_ = s.nextSequence;
  world_ = s.world;
  situation_ = s.situation;
  relations_ = s.relations;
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
  nextContactId_ = s.nextContactId;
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
