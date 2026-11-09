#include "ScenarioLoader.h"
#include "SimulationBehavior.h"
#include "SimulationModels.h"
#include "TerrainReader.h"
#include <cpl_json.h>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <set>

namespace simulation {
namespace {
// 读取非负仿真微秒并校验整数类型。
Time timeValue(const CPLJSONObject &value, const char *key) {
  auto field = value.GetObj(key);
  if ((field.GetType() != CPLJSONObject::Type::Integer &&
       field.GetType() != CPLJSONObject::Type::Long) ||
      field.ToLong() < 0)
    throw std::invalid_argument(std::string("Invalid time: ") + key);
  return Time(field.ToLong());
}
// 读取必填字符串属性。
std::string required(const CPLJSONObject &value, const char *key) {
  auto text = value.GetString(key);
  if (text.empty())
    throw std::invalid_argument(std::string("Missing field: ") + key);
  return text;
}
// 想定 v1 只允许已经装配到引擎的事件模型。
void knownEventType(const std::string &type) {
  static const std::set<std::string> allowed = {
      "motion", "observe_ocean", "observe_acoustic", "behavior",
      "mode_request"};
  if (!allowed.count(type))
    throw std::invalid_argument("Unknown scenario event type: " + type);
}
// 校验并读取事件优先级。
int priorityValue(const CPLJSONObject &value) {
  auto field = value.GetObj("priority");
  if (!field.IsValid())
    return 0;
  if (field.GetType() != CPLJSONObject::Type::Integer &&
      field.GetType() != CPLJSONObject::Type::Long)
    throw std::invalid_argument("Event priority must be an integer");
  auto number = field.ToLong();
  if (number < std::numeric_limits<int>::min() ||
      number > std::numeric_limits<int>::max())
    throw std::invalid_argument("Event priority out of range");
  return int(number);
}
// 用想定内容及专业数据文件身份约束跨进程恢复。
std::string inputIdentity(const std::string &scenario,
                          const std::filesystem::path &oceanFile,
                          const std::filesystem::path &terrainFile) {
  std::ifstream input(scenario, std::ios::binary);
  if (!input)
    throw std::invalid_argument("Cannot read scenario for identity");
  uint64_t hash = 14695981039346656037ULL;
  auto feed = [&hash](const std::string &part) {
    for (unsigned char byte : part) {
      hash ^= byte;
      hash *= 1099511628211ULL;
    }
  };
  feed("SimulationRunner-model-v1");
  char block[8192];
  while (input.read(block, sizeof(block)) || input.gcount())
    feed(std::string(block, input.gcount()));
  for (const auto &file : {oceanFile, terrainFile}) {
    feed(std::filesystem::weakly_canonical(file).string());
    feed(std::to_string(std::filesystem::file_size(file)));
    feed(std::to_string(int64_t(
        std::filesystem::last_write_time(file).time_since_epoch().count())));
  }
  return std::to_string(hash);
}
// 将想定中的行为树节点编译为可重放的无隐藏状态模型。
std::shared_ptr<BehaviorNode> behaviorNode(const CPLJSONObject &node,
                                           std::set<std::string> &ids) {
  auto kind = required(node, "type");
  if (kind == "sequence" || kind == "selector") {
    auto id = required(node, "id");
    if (!ids.insert(id).second)
      throw std::invalid_argument("Duplicate behavior node ID");
    auto definitions = node.GetArray("children");
    if (definitions.Size() == 0)
      throw std::invalid_argument("Composite behavior needs children");
    std::vector<std::shared_ptr<BehaviorNode>> children;
    for (const auto &child : definitions)
      children.push_back(behaviorNode(child, ids));
    if (kind == "sequence")
      return std::make_shared<Sequence>(id, std::move(children));
    return std::make_shared<Selector>(id, std::move(children));
  }
  if (kind == "observation_present") {
    auto key = required(node, "key");
    return std::make_shared<Action>([key](BehaviorFrame &frame) {
      return frame.entity.observations.count(key) ? Status::Success
                                                  : Status::Running;
    });
  }
  if (kind == "mode_equals") {
    auto value = required(node, "value");
    return std::make_shared<Action>([value](BehaviorFrame &frame) {
      return frame.entity.mode == value ? Status::Success : Status::Failure;
    });
  }
  if (kind == "emit_event") {
    auto type = required(node, "eventType");
    knownEventType(type);
    auto priority = priorityValue(node);
    auto value = node.GetString("text");
    if (type == "mode_request" && value.empty())
      throw std::invalid_argument("Mode request needs text");
    return std::make_shared<Action>([type, priority, value](BehaviorFrame &frame) {
      Event event;
      event.at = frame.now;
      event.priority = priority;
      event.type = type;
      event.entity = frame.entity.id;
      event.text = value;
      frame.commands.emit(std::move(event));
      return Status::Success;
    });
  }
  throw std::invalid_argument("Unknown behavior node type: " + kind);
}
} // namespace

Scenario loadScenario(const std::filesystem::path &path) {
  CPLJSONDocument document;
  if (!document.Load(path.string()))
    throw std::invalid_argument("Cannot load scenario JSON");
  auto root = document.GetRoot();
  if (root.GetInteger("schemaVersion") != 1)
    throw std::invalid_argument("Unsupported scenario schema version");
  auto entities = root.GetArray("entities");
  if (entities.Size() == 0)
    throw std::invalid_argument("Scenario needs entities");
  auto seed = root.GetLong("seed", 1);
  if (seed < 0)
    throw std::invalid_argument("Seed must be nonnegative");
  auto duration = timeValue(root, "durationUs");
  auto motionStepField = root.GetObj("motionStepUs");
  Time motionStep = motionStepField.IsValid()
                        ? timeValue(root, "motionStepUs") : 1000000;
  if (motionStep == 0)
    throw std::invalid_argument("motionStepUs must be positive");
  Scenario scenario{uint64_t(seed)};
  Engine &engine = scenario.engine;
  scenario.duration = duration;
  for (int i = 0; i < entities.Size(); ++i) {
    auto item = entities[i];
    Entity entity;
    entity.id = required(item, "id");
    entity.position = {item.GetDouble("longitude"),
                       item.GetDouble("latitude"), item.GetDouble("depth")};
    entity.eastMetersPerSecond = item.GetDouble("eastMetersPerSecond");
    entity.northMetersPerSecond = item.GetDouble("northMetersPerSecond");
    entity.verticalMetersPerSecond =
        item.GetDouble("verticalMetersPerSecond");
    engine.addEntity(std::move(entity));
  }
  const char *oceanPath = std::getenv("OCEAN_DATA_DIR");
  auto oceanDirectory = std::filesystem::path(
      oceanPath && *oceanPath ? oceanPath : ACOUSTIC_DEFAULT_OCEAN_DATA_DIR);
  auto ocean = std::make_shared<OceanEnvironment>(oceanDirectory.string());
  const char *terrainPath = std::getenv("TERRAIN_DATA_FILE");
  auto terrain = std::make_shared<TerrainReader>(
      terrainPath && *terrainPath ? terrainPath
                                  : ACOUSTIC_DEFAULT_TERRAIN_FILE);
  int period =
      OceanEnvironment::periodForDate(root.GetString("date", "annual"));
  auto periodCode = period < 10 ? "0" + std::to_string(period)
                                : std::to_string(period);
  scenario.identity = inputIdentity(
      path.string(), oceanDirectory / ("china_seas_" + periodCode + ".nc"),
      terrainPath && *terrainPath ? terrainPath
                                  : ACOUSTIC_DEFAULT_TERRAIN_FILE);
  auto state = std::make_shared<StateMachine>();
  std::set<std::pair<std::string, std::string>> transitionKeys;
  for (const auto &transition : root.GetArray("stateTransitions")) {
    auto from = required(transition, "from");
    auto request = required(transition, "request");
    if (!transitionKeys.emplace(from, request).second)
      throw std::invalid_argument("Duplicate state transition");
    state->transition(from, request, required(transition, "to"));
  }
  auto behavior = std::make_shared<BehaviorModel>();
  std::set<std::string> boundBehaviors;
  for (const auto &item : root.GetArray("behaviors")) {
    auto id = required(item, "entity");
    if (!engine.world().count(id))
      throw std::invalid_argument("Behavior references unknown entity");
    if (!boundBehaviors.insert(id).second)
      throw std::invalid_argument("Duplicate entity behavior");
    std::set<std::string> nodeIds;
    behavior->bind(id, behaviorNode(item.GetObj("tree"), nodeIds));
  }
  engine.attach("motion", std::make_shared<MotionModel>(motionStep));
  engine.attach("observe_ocean",
                std::make_shared<OceanObservationModel>(ocean, period));
  engine.attach(
      "observe_acoustic",
      std::make_shared<AcousticObservationModel>(ocean, terrain, period));
  engine.attach("behavior", behavior);
  engine.attach("mode_request", state);
  for (const auto &item : root.GetArray("periodic")) {
    auto type = required(item, "type"), id = required(item, "entity");
    knownEventType(type);
    if (!engine.world().count(id))
      throw std::invalid_argument("Periodic event references unknown entity");
    auto first = timeValue(item, "firstUs");
    auto interval = timeValue(item, "intervalUs");
    if (first > duration || interval == 0 || type == "mode_request" ||
        (type == "motion" && interval != motionStep))
      throw std::invalid_argument("Invalid periodic model interval or time");
    engine.periodic(type, id, first, interval, priorityValue(item));
  }
  for (const auto &item : root.GetArray("events")) {
    Event event;
    event.type = required(item, "type");
    knownEventType(event.type);
    event.entity = required(item, "entity");
    if (!engine.world().count(event.entity))
      throw std::invalid_argument("Event references unknown entity");
    event.at = timeValue(item, "atUs");
    if (event.at > duration)
      throw std::invalid_argument("Event exceeds scenario duration");
    event.priority = priorityValue(item);
    event.text = item.GetString("text");
    if (event.type == "mode_request" && event.text.empty())
      throw std::invalid_argument("Mode request needs text");
    auto range = item.GetObj("rangeM");
    if (range.IsValid()) {
      auto kind = range.GetType();
      double meters = range.ToDouble();
      if (event.type != "observe_acoustic" ||
          (kind != CPLJSONObject::Type::Integer &&
           kind != CPLJSONObject::Type::Long &&
           kind != CPLJSONObject::Type::Double) ||
          !std::isfinite(meters) || meters <= 0 || meters > 100000)
        throw std::invalid_argument("Invalid acoustic rangeM in meters");
      event.numbers["range_m"] = meters;
    }
    engine.schedule(std::move(event));
  }
  return scenario;
}
} // namespace simulation
