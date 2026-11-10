#include "ScenarioLoader.h"
#include "SimulationBehavior.h"
#include "SimulationConditions.h"
#include "SimulationMissions.h"
#include "SimulationResources.h"
#include "SimulationModels.h"
#include "TerrainReader.h"
#include <cpl_json.h>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <map>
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
// 只接受装配目录已声明的事件类型。
void knownEventType(const ModelRegistry &registry, const std::string &type) {
  if (!registry.supports(type))
    throw std::invalid_argument("Unknown scenario event type: " + type);
}
void identifier(const std::string &value);
// 将有界条件树编译为无可变内部状态的规则节点。
Condition parseCondition(const CPLJSONObject &when, const std::string &owner,
                         const World &world, size_t depth,
                         size_t &nodeCount) {
  if (when.GetType() != CPLJSONObject::Type::Object || depth > 8 ||
      ++nodeCount > 64)
    throw std::invalid_argument("Invalid condition tree size or depth");
  Condition condition;
  auto kind = required(when, "kind");
  if (kind == "mode_equals") {
    condition.kind = Condition::Kind::ModeEquals;
    condition.key = required(when, "value");
  } else if (kind == "resource_at_least") {
    condition.kind = Condition::Kind::ResourceAtLeast;
    condition.key = required(when, "resource");
    identifier(condition.key);
    auto minimum = when.GetObj("minimum");
    if ((minimum.GetType() != CPLJSONObject::Type::Integer &&
         minimum.GetType() != CPLJSONObject::Type::Long &&
         minimum.GetType() != CPLJSONObject::Type::Double) ||
        !std::isfinite(minimum.ToDouble()) || minimum.ToDouble() < 0)
      throw std::invalid_argument("Invalid condition resource minimum");
    condition.minimum = minimum.ToDouble();
  } else if (kind == "contact_present") {
    condition.kind = Condition::Kind::ContactPresent;
    condition.key = when.GetString("id", "*");
    if (condition.key.empty())
      throw std::invalid_argument("Invalid condition contact ID");
  } else if (kind == "ally_mode_equals") {
    condition.kind = Condition::Kind::AllyModeEquals;
    condition.key = required(when, "entity");
    condition.value = required(when, "value");
    auto ally = world.find(condition.key);
    if (ally == world.end() || condition.key == owner ||
        ally->second.side != world.at(owner).side)
      throw std::invalid_argument("Condition ally must belong to the same side");
  } else if (kind == "all" || kind == "any" || kind == "not") {
    condition.kind = kind == "all" ? Condition::Kind::All
                     : kind == "any" ? Condition::Kind::Any
                                     : Condition::Kind::Not;
    auto children = when.GetObj("children");
    if (children.GetType() != CPLJSONObject::Type::Array ||
        children.ToArray().Size() == 0 ||
        (kind == "not" && children.ToArray().Size() != 1))
      throw std::invalid_argument("Invalid composite condition children");
    for (const auto &child : children.ToArray())
      condition.children.push_back(
          parseCondition(child, owner, world, depth + 1, nodeCount));
  } else {
    throw std::invalid_argument("Unknown condition kind: " + kind);
  }
  return condition;
}
// 限制资源与规则名称为适合序列化和日志检索的短标识符。
void identifier(const std::string &value) {
  if (value.empty() || value.size() > 64)
    throw std::invalid_argument("Invalid simulation identifier");
  for (unsigned char c : value)
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
          (c >= '0' && c <= '9') || c == '_'))
      throw std::invalid_argument("Invalid simulation identifier");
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
// 编译同实体触发的状态或交互命令，并在运行前校验目标与数值。
Event actionEvent(const CPLJSONObject &definition, const std::string &owner,
                  const World &world,
                  const std::map<std::string, std::string> &rules) {
  if (definition.GetType() != CPLJSONObject::Type::Object)
    throw std::invalid_argument("Action must be an object");
  Event action;
  action.entity = owner;
  action.type = required(definition, "type");
  action.priority = priorityValue(definition);
  if (action.type == "mode_request") {
    action.text = required(definition, "text");
  } else if (action.type == "interaction") {
    const auto rule = required(definition, "rule");
    action.text = required(definition, "target");
    if (!rules.count(rule) || !world.count(action.text) ||
        action.text == owner)
      throw std::invalid_argument("Invalid action interaction target or rule");
    auto amount = definition.GetObj("amount");
    if ((amount.GetType() != CPLJSONObject::Type::Integer &&
         amount.GetType() != CPLJSONObject::Type::Long &&
         amount.GetType() != CPLJSONObject::Type::Double) ||
        !std::isfinite(amount.ToDouble()) || amount.ToDouble() <= 0)
      throw std::invalid_argument("Invalid action interaction amount");
    action.labels["rule"] = rule;
    action.numbers["amount"] = amount.ToDouble();
  } else {
    throw std::invalid_argument("Unsupported action: " + action.type);
  }
  return action;
}
// 用想定内容及专业数据文件身份约束跨进程恢复。
std::string inputIdentity(const std::string &scenario,
                          const std::vector<std::filesystem::path> &files) {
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
  for (const auto &file : files) {
    feed(std::filesystem::weakly_canonical(file).string());
    feed(std::to_string(std::filesystem::file_size(file)));
    feed(std::to_string(int64_t(
        std::filesystem::last_write_time(file).time_since_epoch().count())));
  }
  return std::to_string(hash);
}
// 将想定中的行为树节点编译为可重放的无隐藏状态模型。
std::shared_ptr<BehaviorNode> behaviorNode(const CPLJSONObject &node,
                                           std::set<std::string> &ids,
                                           const std::map<std::string, std::string> &rules,
                                           const std::set<std::string> &sides,
                                           const ModelRegistry &registry) {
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
      children.push_back(behaviorNode(child, ids, rules, sides, registry));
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
  if (kind == "contact_present") {
    auto id = node.GetString("id");
    return std::make_shared<Action>([id](BehaviorFrame &frame) {
      return (id.empty() ? !frame.contacts.empty()
                         : frame.contacts.count(id) != 0)
                 ? Status::Success : Status::Failure;
    });
  }
  if (kind == "share_first_contact") {
    auto to = required(node, "toSide");
    if (!sides.count(to))
      throw std::invalid_argument("Unknown behavior destination side");
    auto priority = priorityValue(node);
    return std::make_shared<Action>([to, priority](BehaviorFrame &frame) {
      for (const auto &entry : frame.contacts)
        if (entry.second.originSide == frame.entity.side) {
          Event event;
          event.at = frame.now;
          event.priority = priority;
          event.type = "share_contact";
          event.entity = frame.entity.id;
          event.text = entry.first;
          event.labels["to_side"] = to;
          frame.commands.emit(std::move(event));
          return Status::Success;
        }
      return Status::Failure;
    });
  }
  if (kind == "emit_event") {
    auto type = required(node, "eventType");
    knownEventType(registry, type);
    if (type == "observe_contact" || type == "relation_change" ||
        type == "share_contact")
      throw std::invalid_argument("Event requires scenario settings");
    auto priority = priorityValue(node);
    auto value = node.GetString("text");
    if (type == "mode_request" && value.empty())
      throw std::invalid_argument("Mode request needs text");
    std::string rule;
    if (type == "interaction") {
      rule = required(node, "rule");
      if (!rules.count(rule))
        throw std::invalid_argument("Unknown interaction rule");
    }
    double amount = 0;
    if (type == "transfer_supply" || type == "interaction") {
      auto field = node.GetObj("amount");
      if (value.empty() || !field.IsValid() ||
          (field.GetType() != CPLJSONObject::Type::Integer &&
           field.GetType() != CPLJSONObject::Type::Long &&
           field.GetType() != CPLJSONObject::Type::Double) ||
          !std::isfinite(field.ToDouble()) || field.ToDouble() <= 0)
        throw std::invalid_argument("Invalid behavior supply transfer");
      amount = field.ToDouble();
    }
    return std::make_shared<Action>([type, priority, value, amount, rule](BehaviorFrame &frame) {
      Event event;
      event.at = frame.now;
      event.priority = priority;
      event.type = type;
      event.entity = frame.entity.id;
      event.text = value;
      if (type == "transfer_supply" || type == "interaction")
        event.numbers["amount"] = amount;
      if (type == "interaction")
        event.labels["rule"] = rule;
      frame.commands.emit(std::move(event));
      return Status::Success;
    });
  }
  throw std::invalid_argument("Unknown behavior node type: " + kind);
}
} // namespace

Scenario loadScenario(const std::filesystem::path &path,
                      std::optional<uint64_t> seedOverride,
                      const std::function<void(ModelRegistry &)> &configureModels) {
  CPLJSONDocument document;
  if (!document.Load(path.string()))
    throw std::invalid_argument("Cannot load scenario JSON");
  auto root = document.GetRoot();
  const auto schemaVersion = root.GetInteger("schemaVersion");
  if (schemaVersion != 1 && schemaVersion != 2)
    throw std::invalid_argument("Unsupported scenario schema version");
  if (schemaVersion == 1 && root.GetObj("conditionRules").IsValid())
    throw std::invalid_argument("Condition rules require scenario schema v2");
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
  Scenario scenario{seedOverride.value_or(uint64_t(seed))};
  Engine &engine = scenario.engine;
  scenario.duration = duration;
  auto typeDefinitions = root.GetObj("entityTypes");
  if (typeDefinitions.IsValid()) {
    if (schemaVersion != 2 ||
        typeDefinitions.GetType() != CPLJSONObject::Type::Array ||
        typeDefinitions.ToArray().Size() == 0)
      throw std::invalid_argument("Invalid entity type catalog");
    for (const auto &definition : typeDefinitions.ToArray()) {
      auto name = required(definition, "name");
      identifier(name);
      ComponentContract contract;
      auto fields = definition.GetObj("fields");
      if (fields.GetType() != CPLJSONObject::Type::Array)
        throw std::invalid_argument("Entity type fields must be an array");
      for (const auto &field : fields.ToArray()) {
        auto component = required(field, "component");
        auto key = required(field, "name");
        identifier(component);
        identifier(key);
        auto lower = field.GetObj("minimum"), upper = field.GetObj("maximum");
        auto numeric = [](const CPLJSONObject &value) {
          return value.GetType() == CPLJSONObject::Type::Integer ||
                 value.GetType() == CPLJSONObject::Type::Long ||
                 value.GetType() == CPLJSONObject::Type::Double;
        };
        if (!numeric(lower) || !numeric(upper) ||
            !std::isfinite(lower.ToDouble()) || !std::isfinite(upper.ToDouble()) ||
            lower.ToDouble() > upper.ToDouble())
          throw std::invalid_argument("Invalid entity field bounds");
        auto requiredField = field.GetObj("required");
        if (requiredField.IsValid() &&
            requiredField.GetType() != CPLJSONObject::Type::Boolean)
          throw std::invalid_argument("Invalid required field flag");
        FieldConstraint rule{lower.ToDouble(), upper.ToDouble(),
                             !requiredField.IsValid() || requiredField.ToBool()};
        if (!contract[component].emplace(key, rule).second)
          throw std::invalid_argument("Duplicate entity field contract");
      }
      engine.registerType(name, std::move(contract));
    }
  }
  for (int i = 0; i < entities.Size(); ++i) {
    auto item = entities[i];
    Entity entity;
    entity.id = required(item, "id");
    entity.side = item.GetString("side", "independent");
    entity.kind = item.GetString("kind", "generic");
    identifier(entity.side);
    identifier(entity.kind);
    entity.position = {item.GetDouble("longitude"),
                       item.GetDouble("latitude"), item.GetDouble("depth")};
    entity.eastMetersPerSecond = item.GetDouble("eastMetersPerSecond");
    entity.northMetersPerSecond = item.GetDouble("northMetersPerSecond");
    entity.verticalMetersPerSecond =
        item.GetDouble("verticalMetersPerSecond");
    auto resources = item.GetObj("resources");
    if (resources.IsValid()) {
      if (resources.GetType() != CPLJSONObject::Type::Object)
        throw std::invalid_argument("Resources must be an object");
      for (const auto &value : resources.GetChildren()) {
        identifier(value.GetName());
        if ((value.GetType() != CPLJSONObject::Type::Integer &&
             value.GetType() != CPLJSONObject::Type::Long &&
             value.GetType() != CPLJSONObject::Type::Double) ||
            !std::isfinite(value.ToDouble()) || value.ToDouble() < 0)
          throw std::invalid_argument("Invalid entity resource");
        entity.components["resources"][value.GetName()] = value.ToDouble();
      }
    }
    engine.addEntity(std::move(entity));
  }
  auto relationships = root.GetObj("relationships");
  if (relationships.IsValid() &&
      (schemaVersion != 2 ||
       relationships.GetType() != CPLJSONObject::Type::Array))
    throw std::invalid_argument("Invalid relationship declarations");
  for (const auto &item : root.GetArray("relationships")) {
    auto role = required(item, "role");
    identifier(role);
    engine.setRelationship(required(item, "from"), role,
                           required(item, "to"));
  }
  std::set<std::string> sides;
  for (const auto &entry : engine.world())
    sides.insert(entry.second.side);
  for (const auto &item : root.GetArray("sideRelations")) {
    auto status = required(item, "status");
    SideRelation relation;
    if (status == "friendly")
      relation.disposition = Disposition::Friendly;
    else if (status == "neutral")
      relation.disposition = Disposition::Neutral;
    else if (status == "hostile")
      relation.disposition = Disposition::Hostile;
    else
      throw std::invalid_argument("Unknown side relation status");
    auto sharing = item.GetObj("shareContacts");
    if (sharing.IsValid() &&
        sharing.GetType() != CPLJSONObject::Type::Boolean)
      throw std::invalid_argument("Side sharing flag must be boolean");
    relation.shareContacts = sharing.IsValid() && sharing.ToBool();
    engine.setRelation(required(item, "from"), required(item, "to"), relation);
  }
  std::map<std::string, std::string> ruleResources;
  for (const auto &item : root.GetArray("interactionRules")) {
    auto id = required(item, "id");
    auto kind = required(item, "kind");
    auto resource = required(item, "resource");
    identifier(id);
    identifier(resource);
    if (kind != "resource_transfer" || id == "transfer_supply" ||
        !ruleResources.emplace(id, resource).second)
      throw std::invalid_argument("Invalid interaction rule declaration");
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
  std::vector<std::pair<Time, int>> periods{{0, period}};
  auto timeline = root.GetObj("environmentTimeline");
  if (timeline.IsValid()) {
    if (schemaVersion != 2 ||
        timeline.GetType() != CPLJSONObject::Type::Array ||
        timeline.ToArray().Size() == 0 || timeline.ToArray().Size() > 366)
      throw std::invalid_argument("Invalid environment timeline declaration");
    periods.clear();
    for (const auto &item : timeline.ToArray()) {
      auto at = timeValue(item, "atUs");
      if (at > duration || (!periods.empty() && at <= periods.back().first))
        throw std::invalid_argument("Environment timeline must increase within duration");
      periods.emplace_back(at, OceanEnvironment::periodForDate(required(item, "date")));
    }
    if (periods.front().first != 0)
      throw std::invalid_argument("Environment timeline must begin at zero");
  }
  EnvironmentSchedule environment(periods);
  std::vector<std::filesystem::path> identityFiles;
  std::set<int> identifiedPeriods;
  for (const auto &entry : periods)
    if (identifiedPeriods.insert(entry.second).second) {
      auto code = entry.second < 10 ? "0" + std::to_string(entry.second)
                                    : std::to_string(entry.second);
      identityFiles.push_back(oceanDirectory / ("china_seas_" + code + ".nc"));
    }
  identityFiles.push_back(terrainPath && *terrainPath ? terrainPath
                                                     : ACOUSTIC_DEFAULT_TERRAIN_FILE);
  scenario.identity = inputIdentity(path.string(), identityFiles);
  if (seedOverride && *seedOverride != uint64_t(seed))
    scenario.identity += ":seed=" + std::to_string(*seedOverride);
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
  auto interactions = std::make_shared<InteractionRegistry>();
  interactions->registerRule("transfer_supply",
                             std::make_shared<SupplyTransferRule>());
  for (const auto &rule : ruleResources)
    interactions->registerRule(
        rule.first, std::make_shared<ResourceTransferRule>(rule.second));
  auto sideControl = std::make_shared<SideControlModel>();
  auto missionPlans = std::make_shared<MissionPlanModel>(state, interactions);
  ModelRegistry registry;
  registry.add({"motion", "motion", "1.0", std::make_shared<MotionModel>(motionStep), true});
  registry.add({"observe_ocean", "ocean_observation", "1.1",
                std::make_shared<OceanObservationModel>(ocean, environment), true});
  registry.add({"observe_acoustic", "acoustic_observation", "1.1",
                std::make_shared<AcousticObservationModel>(ocean, terrain, environment), true});
  registry.add({"behavior", "behavior_tree", "1.0", behavior, true});
  registry.add({"mode_request", "state_machine", "1.0", state, false});
  registry.add({"observe_contact", "contact_observation", "1.0",
                std::make_shared<ContactObservationModel>(), false});
  registry.add({"transfer_supply", "interaction_rules", "1.0", interactions, false});
  registry.add({"interaction", "interaction_rules", "1.0", interactions, false});
  registry.add({"relation_change", "side_control", "1.0", sideControl, false});
  registry.add({"share_contact", "side_control", "1.0", sideControl, false});
  registry.add({"mission_tick", "mission_plan", "1.1", missionPlans, true});
  if (configureModels)
    configureModels(registry);
  auto requirements = root.GetObj("modelRequirements");
  if (requirements.IsValid() &&
      requirements.GetType() != CPLJSONObject::Type::Array)
    throw std::invalid_argument("Model requirements must be an array");
  for (const auto &item : root.GetArray("modelRequirements"))
    if (!registry.contains(required(item, "eventType"),
                           required(item, "model"), required(item, "version")))
      throw std::invalid_argument("Required model version unavailable");
  if (schemaVersion == 2)
    scenario.identity += ":models=" + registry.manifest() +
                         "condition_rules@1.1;resource_flows@1.0";
  std::set<std::string> boundBehaviors;
  for (const auto &item : root.GetArray("behaviors")) {
    auto id = required(item, "entity");
    if (!engine.world().count(id))
      throw std::invalid_argument("Behavior references unknown entity");
    if (!boundBehaviors.insert(id).second)
      throw std::invalid_argument("Duplicate entity behavior");
    std::set<std::string> nodeIds;
    behavior->bind(id, behaviorNode(item.GetObj("tree"), nodeIds,
                                    ruleResources, sides, registry));
  }
  registry.attach(engine);
  auto conditionDefinitions = root.GetObj("conditionRules");
  if (conditionDefinitions.IsValid() &&
      conditionDefinitions.GetType() != CPLJSONObject::Type::Array)
    throw std::invalid_argument("Condition rules must be an array");
  std::set<std::string> conditionIds;
  for (const auto &item : root.GetArray("conditionRules")) {
    const auto id = required(item, "id");
    const auto owner = required(item, "entity");
    identifier(id);
    if (!conditionIds.insert(id).second || !engine.world().count(owner))
      throw std::invalid_argument("Duplicate condition or unknown entity");
    const auto first = timeValue(item, "firstUs");
    const auto interval = timeValue(item, "intervalUs");
    if (first > duration || interval == 0)
      throw std::invalid_argument("Invalid condition schedule");
    auto when = item.GetObj("when");
    auto then = item.GetObj("then");
    if (when.GetType() != CPLJSONObject::Type::Object ||
        then.GetType() != CPLJSONObject::Type::Object)
      throw std::invalid_argument("Condition needs when and then objects");
    size_t conditionNodes = 0;
    auto condition = parseCondition(when, owner, engine.world(),
                                    0, conditionNodes);
    auto action = actionEvent(then, owner, engine.world(), ruleResources);
    const auto eventType = "condition_check:" + id;
    engine.attach(eventType, std::make_shared<ConditionalEventModel>(
                                 id, std::move(condition), std::move(action)));
    // 检查排在同一时刻的常规事件之后，再触发不早于检查优先级的动作。
    engine.periodic(eventType, owner, first, interval, 100);
  }
  auto missionDefinitions = root.GetObj("missionPlans");
  if (missionDefinitions.IsValid() &&
      missionDefinitions.GetType() != CPLJSONObject::Type::Array)
    throw std::invalid_argument("Mission plans must be an array");
  for (const auto &plan : root.GetArray("missionPlans")) {
    auto owner = required(plan, "entity");
    if (!engine.world().count(owner))
      throw std::invalid_argument("Mission plan references unknown entity");
    auto first = timeValue(plan, "firstUs");
    auto interval = timeValue(plan, "intervalUs");
    if (first > duration || interval == 0)
      throw std::invalid_argument("Invalid mission plan schedule");
    auto definitions = plan.GetObj("missions");
    if (definitions.GetType() != CPLJSONObject::Type::Array ||
        definitions.ToArray().Size() == 0 ||
        definitions.ToArray().Size() > 1000)
      throw std::invalid_argument("Invalid mission list");
    std::vector<Mission> missions;
    for (const auto &definition : definitions.ToArray()) {
      Mission mission;
      mission.id = required(definition, "id");
      identifier(mission.id);
      mission.priority = priorityValue(definition);
      size_t nodes = 0;
      mission.when = parseCondition(definition.GetObj("when"), owner,
                                    engine.world(), 0, nodes);
      mission.command = actionEvent(definition.GetObj("command"), owner,
                                    engine.world(), ruleResources);
      missions.push_back(std::move(mission));
    }
    missionPlans->bind(owner, std::move(missions));
    engine.periodic("mission_tick", owner, first, interval, 100);
  }
  auto flowDefinitions = root.GetObj("resourceFlows");
  if (flowDefinitions.IsValid() &&
      (schemaVersion != 2 ||
       flowDefinitions.GetType() != CPLJSONObject::Type::Array))
    throw std::invalid_argument("Invalid resource flow declarations");
  std::set<std::string> flowIds;
  for (const auto &item : root.GetArray("resourceFlows")) {
    auto id = required(item, "id");
    auto owner = required(item, "entity");
    auto resource = required(item, "resource");
    identifier(id);
    identifier(resource);
    if (!flowIds.insert(id).second || !engine.world().count(owner))
      throw std::invalid_argument("Duplicate resource flow or unknown entity");
    auto interval = timeValue(item, "intervalUs");
    auto first = timeValue(item, "firstUs");
    if (interval == 0 || first < interval || first > duration)
      throw std::invalid_argument("Invalid resource flow schedule");
    auto rate = item.GetObj("ratePerSecond"), floor = item.GetObj("floor"),
         ceiling = item.GetObj("ceiling");
    auto numeric = [](const CPLJSONObject &value) {
      return value.GetType() == CPLJSONObject::Type::Integer ||
             value.GetType() == CPLJSONObject::Type::Long ||
             value.GetType() == CPLJSONObject::Type::Double;
    };
    if (!numeric(rate) || !numeric(floor) || !numeric(ceiling) ||
        !std::isfinite(rate.ToDouble()) || !std::isfinite(floor.ToDouble()) ||
        !std::isfinite(ceiling.ToDouble()))
      throw std::invalid_argument("Invalid resource flow numbers");
    auto initial = engine.world().at(owner).components.find("resources");
    auto value = initial == engine.world().at(owner).components.end()
                     ? 0. : initial->second.count(resource)
                                    ? initial->second.at(resource) : 0.;
    if (value < floor.ToDouble() || value > ceiling.ToDouble())
      throw std::invalid_argument("Initial resource outside flow bounds");
    auto type = "resource_flow:" + id;
    engine.attach(type, std::make_shared<ResourceFlowModel>(
                            resource, rate.ToDouble(), floor.ToDouble(),
                            ceiling.ToDouble(), interval));
    engine.periodic(type, owner, first, interval, priorityValue(item));
  }
  for (const auto &item : root.GetArray("periodic")) {
    auto type = required(item, "type"), id = required(item, "entity");
    knownEventType(registry, type);
    if (!engine.world().count(id))
      throw std::invalid_argument("Periodic event references unknown entity");
    auto first = timeValue(item, "firstUs");
    auto interval = timeValue(item, "intervalUs");
    if (first > duration || interval == 0 || !registry.supports(type, true) ||
        (type == "motion" && interval != motionStep))
      throw std::invalid_argument("Invalid periodic model interval or time");
    engine.periodic(type, id, first, interval, priorityValue(item));
  }
  for (const auto &item : root.GetArray("events")) {
    Event event;
    event.type = required(item, "type");
    knownEventType(registry, event.type);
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
    if (event.type == "observe_contact" || event.type == "transfer_supply") {
      if (event.text.empty() || !engine.world().count(event.text) ||
          event.text == event.entity)
        throw std::invalid_argument("Interaction needs distinct target entity");
      auto value = event.type == "transfer_supply" ? item.GetObj("amount")
                                                     : item.GetObj("rangeM");
      if (!value.IsValid() ||
          (value.GetType() != CPLJSONObject::Type::Integer &&
           value.GetType() != CPLJSONObject::Type::Long &&
           value.GetType() != CPLJSONObject::Type::Double) ||
          !std::isfinite(value.ToDouble()) || value.ToDouble() <= 0)
        throw std::invalid_argument("Invalid interaction amount or range");
      if (event.type == "transfer_supply") {
        event.numbers["amount"] = value.ToDouble();
      } else {
        auto uncertainty = item.GetObj("uncertaintyM");
        auto ttl = item.GetObj("ttlUs");
        if (!uncertainty.IsValid() || !ttl.IsValid() ||
            (uncertainty.GetType() != CPLJSONObject::Type::Integer &&
             uncertainty.GetType() != CPLJSONObject::Type::Long &&
             uncertainty.GetType() != CPLJSONObject::Type::Double) ||
            !std::isfinite(uncertainty.ToDouble()) ||
            uncertainty.ToDouble() <= 0 || uncertainty.ToDouble() > 100000 ||
            (ttl.GetType() != CPLJSONObject::Type::Integer &&
             ttl.GetType() != CPLJSONObject::Type::Long) ||
            ttl.ToLong() <= 0 || ttl.ToLong() > 1000000000000LL ||
            value.ToDouble() > 1000000)
          throw std::invalid_argument("Invalid contact observation settings");
        event.numbers["range_m"] = value.ToDouble();
        event.numbers["uncertainty_m"] = uncertainty.ToDouble();
        event.numbers["ttl_us"] = double(ttl.ToLong());
        auto probability = item.GetObj("detectionProbability");
        if (probability.IsValid()) {
          if ((probability.GetType() != CPLJSONObject::Type::Integer &&
               probability.GetType() != CPLJSONObject::Type::Long &&
               probability.GetType() != CPLJSONObject::Type::Double) ||
              !std::isfinite(probability.ToDouble()) ||
              probability.ToDouble() < 0 || probability.ToDouble() > 1)
            throw std::invalid_argument("Invalid detectionProbability");
          event.numbers["detection_probability"] = probability.ToDouble();
        }
      }
    }
    if (event.type == "interaction") {
      auto rule = required(item, "rule");
      if (!ruleResources.count(rule))
        throw std::invalid_argument("Unknown interaction rule");
      event.text = required(item, "target");
      auto amount = item.GetObj("amount");
      if ((amount.GetType() != CPLJSONObject::Type::Integer &&
           amount.GetType() != CPLJSONObject::Type::Long &&
           amount.GetType() != CPLJSONObject::Type::Double) ||
          !std::isfinite(amount.ToDouble()) || amount.ToDouble() <= 0)
        throw std::invalid_argument("Invalid interaction amount");
      event.labels["rule"] = rule;
      event.numbers["amount"] = amount.ToDouble();
    }
    if (event.type == "relation_change") {
      auto to = required(item, "toSide");
      if (!sides.count(to))
        throw std::invalid_argument("Unknown relation destination side");
      auto status = required(item, "status");
      auto sharing = item.GetObj("shareContacts");
      if (status != "friendly" && status != "neutral" &&
          status != "hostile")
        throw std::invalid_argument("Invalid relation status");
      if (sharing.IsValid() &&
          sharing.GetType() != CPLJSONObject::Type::Boolean)
        throw std::invalid_argument("Invalid contact sharing flag");
      bool share = sharing.IsValid() && sharing.ToBool();
      if ((share && status != "friendly") ||
          to == engine.world().at(event.entity).side)
        throw std::invalid_argument("Invalid side relation change");
      event.labels["to_side"] = to;
      event.labels["status"] = status;
      event.labels["share_contacts"] = share ? "true" : "false";
    }
    if (event.type == "share_contact") {
      event.text = required(item, "contactId");
      event.labels["to_side"] = required(item, "toSide");
      if (!sides.count(event.labels["to_side"]))
        throw std::invalid_argument("Unknown sharing destination side");
    }
    auto range = item.GetObj("rangeM");
    if (range.IsValid() && event.type == "observe_acoustic") {
      auto kind = range.GetType();
      double meters = range.ToDouble();
      if ((kind != CPLJSONObject::Type::Integer &&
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
