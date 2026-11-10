#include "ScenarioLoader.h"
#include "SimulationPersistence.h"
#include <cpl_json.h>
#include <algorithm>
#include <cmath>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

using namespace simulation;
namespace {
// 从输入中读取非负整数，避免隐式截断和带符号转换。
uint64_t unsignedValue(const CPLJSONObject &object, const char *key) {
  auto value = object.GetObj(key);
  if ((value.GetType() != CPLJSONObject::Type::Integer &&
       value.GetType() != CPLJSONObject::Type::Long) || value.ToLong() < 0)
    throw std::invalid_argument(std::string("Invalid nonnegative integer: ") + key);
  return uint64_t(value.ToLong());
}

// 读取有限数值并拒绝非数值 JSON 字段。
double finiteNumber(const CPLJSONObject &object, const char *key) {
  auto value = object.GetObj(key);
  if ((value.GetType() != CPLJSONObject::Type::Integer &&
       value.GetType() != CPLJSONObject::Type::Long &&
       value.GetType() != CPLJSONObject::Type::Double) ||
      !std::isfinite(value.ToDouble()))
    throw std::invalid_argument(std::string("Invalid finite number: ") + key);
  return value.ToDouble();
}

// 读取非空文本，供分叉和目标配置使用。
std::string required(const CPLJSONObject &object, const char *key) {
  auto value = object.GetString(key);
  if (value.empty())
    throw std::invalid_argument(std::string("Missing field: ") + key);
  return value;
}

// 校验用户输入的种子列表，并维持指定顺序。
std::vector<uint64_t> parseSeeds(const std::string &input) {
  std::vector<uint64_t> seeds;
  std::set<uint64_t> unique;
  size_t start = 0;
  while (start < input.size()) {
    auto end = input.find(',', start);
    if (end == std::string::npos)
      end = input.size();
    auto part = input.substr(start, end - start);
    if (part.empty() || part.size() > 19 ||
        part.find_first_not_of("0123456789") != std::string::npos)
      throw std::invalid_argument("Invalid seed list");
    auto seed = std::stoull(part);
    if (seed > uint64_t(std::numeric_limits<int64_t>::max()) ||
        !unique.insert(seed).second || seeds.size() >= 1000)
      throw std::invalid_argument("Duplicate, out-of-range or too many seeds");
    seeds.push_back(seed);
    start = end + 1;
  }
  if (seeds.empty() || input.back() == ',')
    throw std::invalid_argument("Empty seed list");
  return seeds;
}

// 将 JSON Pointer 拆成对象键与数组下标，并解码标准转义。
std::vector<std::string> pointerTokens(const std::string &path) {
  if (path.size() < 2 || path.size() > 256 || path[0] != '/')
    throw std::invalid_argument("Invalid matrix JSON pointer");
  std::vector<std::string> result;
  size_t start = 1;
  while (start <= path.size()) {
    auto end = path.find('/', start);
    if (end == std::string::npos)
      end = path.size();
    std::string token;
    for (size_t i = start; i < end; ++i) {
      if (path[i] == '~') {
        if (++i == end || (path[i] != '0' && path[i] != '1'))
          throw std::invalid_argument("Invalid matrix pointer escape");
        token.push_back(path[i] == '0' ? '~' : '/');
      } else {
        token.push_back(path[i]);
      }
    }
    if (token.empty())
      throw std::invalid_argument("Empty matrix pointer token");
    result.push_back(std::move(token));
    start = end + 1;
    if (end == path.size())
      break;
  }
  return result;
}

// 严格遍历现有中间节点，仅在最终对象字段写入矩阵值。
void setPointer(CPLJSONObject root, const std::string &path,
                const CPLJSONObject &value) {
  auto tokens = pointerTokens(path);
  auto current = root;
  for (size_t i = 0; i + 1 < tokens.size(); ++i) {
    if (current.GetType() == CPLJSONObject::Type::Object) {
      current = current.GetObj(tokens[i]);
    } else if (current.GetType() == CPLJSONObject::Type::Array) {
      const auto &index = tokens[i];
      if (index.find_first_not_of("0123456789") != std::string::npos ||
          index.size() > 8)
        throw std::invalid_argument("Invalid matrix array index");
      auto parsed = std::stoul(index);
      if (parsed >= size_t(current.ToArray().Size()))
        throw std::invalid_argument("Matrix array index out of range");
      current = current.ToArray()[size_t(parsed)];
    } else {
      throw std::invalid_argument("Matrix pointer traverses scalar");
    }
    if (!current.IsValid())
      throw std::invalid_argument("Matrix pointer field missing");
  }
  if (current.GetType() != CPLJSONObject::Type::Object)
    throw std::invalid_argument("Matrix pointer must end at object field");
  if (!current.GetObj(tokens.back()).IsValid())
    throw std::invalid_argument("Matrix pointer field missing");
  current.Set(tokens.back(), value);
}

struct Objective {
  std::string id, side, entity, kind, value;
  double minimum = 0, points = 0;
};

// 校验评分规则的归属、指标类型及非负权重。
std::vector<Objective> loadObjectives(const std::filesystem::path &path,
                                      const World &world) {
  CPLJSONDocument document;
  if (!document.Load(path.string()))
    throw std::invalid_argument("Cannot load analysis scenario");
  std::vector<Objective> result;
  std::set<std::string> ids;
  auto definitions = document.GetRoot().GetObj("analysisObjectives");
  if (definitions.IsValid() &&
      definitions.GetType() != CPLJSONObject::Type::Array)
    throw std::invalid_argument("analysisObjectives must be an array");
  for (const auto &item : document.GetRoot().GetArray("analysisObjectives")) {
    Objective objective;
    objective.id = required(item, "id");
    objective.side = required(item, "side");
    objective.entity = required(item, "entity");
    objective.kind = required(item, "kind");
    objective.points = finiteNumber(item, "points");
    auto owner = world.find(objective.entity);
    if (!ids.insert(objective.id).second || owner == world.end() ||
        owner->second.side != objective.side || objective.points < 0 ||
        result.size() >= 1000)
      throw std::invalid_argument("Invalid analysis objective ownership or score");
    if (objective.kind == "mode_equals") {
      objective.value = required(item, "value");
    } else if (objective.kind == "resource_at_least") {
      objective.value = required(item, "resource");
      objective.minimum = finiteNumber(item, "minimum");
      if (objective.minimum < 0)
        throw std::invalid_argument("Invalid objective resource minimum");
    } else if (objective.kind != "contact_count_at_least") {
      throw std::invalid_argument("Unknown analysis objective kind");
    } else {
      objective.minimum = finiteNumber(item, "minimum");
      if (objective.minimum < 0 || std::floor(objective.minimum) != objective.minimum)
        throw std::invalid_argument("Invalid objective contact count");
    }
    result.push_back(std::move(objective));
  }
  return result;
}

// 从独立运行的终态评估目标，不向其他阵营泄露接触真值。
bool achieved(const Objective &objective, const Engine &engine) {
  const auto &entity = engine.world().at(objective.entity);
  if (objective.kind == "mode_equals")
    return entity.mode == objective.value;
  if (objective.kind == "contact_count_at_least")
    return engine.view(objective.side).contacts.size() >= objective.minimum;
  auto component = entity.components.find("resources");
  if (component == entity.components.end())
    return false;
  auto resource = component->second.find(objective.value);
  return resource != component->second.end() &&
         resource->second >= objective.minimum;
}

// 将世界终态、事件统计及评分转换成稳定的结构化报告。
CPLJSONObject report(const std::string &id, const std::string &identity,
                     const Engine &engine,
                     const std::vector<Objective> &objectives) {
  CPLJSONObject result;
  result.Add("reportVersion", 1);
  result.Add("id", id);
  result.Add("scenarioIdentity", identity);
  result.Add("nowUs", GInt64(engine.now()));
  result.Add("eventCount", uint64_t(engine.journalCount()));
  CPLJSONObject counts;
  std::map<std::string, uint64_t> byType;
  uint64_t accepted = 0, rejected = 0;
  CPLJSONArray audit;
  bool auditTruncated = false;
  for (const auto &record : engine.journal()) {
    const auto &event = record.event;
    ++byType[event.type];
    if (event.type == "interaction_result") {
      auto status = event.numbers.find("accepted");
      if (status != event.numbers.end() && status->second == 1)
        ++accepted;
      else
        ++rejected;
    }
    if (event.type == "interaction_result" ||
        event.type == "mission_selection" || event.type == "share_result") {
      if (audit.Size() >= 10000) {
        auditTruncated = true;
      } else {
        CPLJSONObject item;
        item.Add("atUs", GInt64(event.at));
        item.Add("sequence", uint64_t(event.sequence));
        item.Add("type", event.type);
        item.Add("entity", event.entity);
        CPLJSONObject labels, numbers;
        for (const auto &label : event.labels)
          labels.Add(label.first, label.second);
        for (const auto &number : event.numbers)
          numbers.Add(number.first, number.second);
        item.Add("labels", labels);
        item.Add("numbers", numbers);
        audit.Add(item);
      }
    }
  }
  for (const auto &entry : byType)
    counts.Add(entry.first, entry.second);
  result.Add("eventTypesSinceCheckpoint", counts);
  result.Add("acceptedInteractionsSinceCheckpoint", accepted);
  result.Add("rejectedInteractionsSinceCheckpoint", rejected);
  result.Add("auditEventsSinceCheckpoint", audit);
  result.Add("auditEventsTruncated", auditTruncated);
  CPLJSONArray entities;
  for (const auto &entry : engine.world()) {
    const auto &entity = entry.second;
    CPLJSONObject state;
    state.Add("id", entity.id);
    state.Add("side", entity.side);
    state.Add("mode", entity.mode);
    state.Add("kind", entity.kind);
    CPLJSONObject relationships;
    for (const auto &relation : entity.relationships)
      relationships.Add(relation.first, relation.second);
    state.Add("relationships", relationships);
    state.Add("longitude", entity.position.longitude);
    state.Add("latitude", entity.position.latitude);
    state.Add("depth", entity.position.depth);
    CPLJSONObject resources;
    auto found = entity.components.find("resources");
    if (found != entity.components.end())
      for (const auto &resource : found->second)
        resources.Add(resource.first, resource.second);
    state.Add("resources", resources);
    entities.Add(state);
  }
  result.Add("entities", entities);
  CPLJSONArray evaluations;
  std::map<std::string, double> sideScores;
  for (const auto &objective : objectives) {
    sideScores.emplace(objective.side, 0.);
    bool success = achieved(objective, engine);
    CPLJSONObject item;
    item.Add("id", objective.id);
    item.Add("side", objective.side);
    item.Add("achieved", success);
    item.Add("points", success ? objective.points : 0.);
    evaluations.Add(item);
    if (success)
      sideScores[objective.side] += objective.points;
  }
  result.Add("objectives", evaluations);
  CPLJSONObject scores;
  for (const auto &entry : sideScores)
    scores.Add(entry.first, entry.second);
  result.Add("sideScores", scores);
  return result;
}

// 从分叉规范构造事件，仅允许调用已装配模型且时间落在检查点之后。
Event branchEvent(const CPLJSONObject &item, const Engine &engine,
                  Time duration) {
  Event event;
  event.type = required(item, "type");
  event.entity = required(item, "entity");
  auto at = unsignedValue(item, "atUs");
  if (!engine.hasModel(event.type) ||
      event.type.compare(0, 16, "condition_check:") == 0 ||
      event.type.compare(0, 14, "resource_flow:") == 0 ||
      event.type == "mission_tick" ||
      !engine.world().count(event.entity) || at < uint64_t(engine.now()) ||
      at > uint64_t(duration))
    throw std::invalid_argument("Invalid branch event type, entity or time");
  event.at = Time(at);
  auto priority = item.GetObj("priority");
  if (priority.IsValid()) {
    if ((priority.GetType() != CPLJSONObject::Type::Integer &&
         priority.GetType() != CPLJSONObject::Type::Long) ||
        priority.ToLong() < std::numeric_limits<int>::min() ||
        priority.ToLong() > std::numeric_limits<int>::max())
      throw std::invalid_argument("Invalid branch event priority");
    event.priority = int(priority.ToLong());
  }
  event.text = item.GetString("text");
  auto labels = item.GetObj("labels");
  auto numbers = item.GetObj("numbers");
  if ((labels.IsValid() && labels.GetType() != CPLJSONObject::Type::Object) ||
      (numbers.IsValid() && numbers.GetType() != CPLJSONObject::Type::Object))
    throw std::invalid_argument("Invalid branch event payload");
  for (const auto &label : labels.GetChildren()) {
    if (label.GetType() != CPLJSONObject::Type::String)
      throw std::invalid_argument("Invalid branch event label");
    event.labels[label.GetName()] = label.ToString();
  }
  for (const auto &number : numbers.GetChildren())
    event.numbers[number.GetName()] = finiteNumber(numbers, number.GetName().c_str());
  return event;
}

// 运行多种子试验，并按事件数和阵营分值汇总均值。
CPLJSONObject batch(const std::filesystem::path &scenarioPath,
                    const std::vector<uint64_t> &seeds) {
  CPLJSONObject result;
  result.Add("kind", "batch");
  CPLJSONArray runs;
  double meanEvents = 0;
  double eventM2 = 0;
  uint64_t minimumEvents = std::numeric_limits<uint64_t>::max();
  uint64_t maximumEvents = 0;
  std::map<std::string, double> meanScores;
  for (size_t index = 0; index < seeds.size(); ++index) {
    auto scenario = loadScenario(scenarioPath, seeds[index]);
    auto objectives = loadObjectives(scenarioPath, scenario.engine.world());
    for (const auto &objective : objectives)
      meanScores.emplace(objective.side, 0.);
    scenario.engine.runUntil(scenario.duration);
    auto run = report(std::to_string(seeds[index]), scenario.identity,
                      scenario.engine, objectives);
    const auto count = uint64_t(scenario.engine.journalCount());
    minimumEvents = std::min(minimumEvents, count);
    maximumEvents = std::max(maximumEvents, count);
    double delta = double(count) - meanEvents;
    meanEvents += delta / double(index + 1);
    eventM2 += delta * (double(count) - meanEvents);
    auto scores = run.GetObj("sideScores");
    for (const auto &score : scores.GetChildren())
      meanScores[score.GetName()] += score.ToDouble();
    runs.Add(run);
  }
  result.Add("runs", runs);
  CPLJSONObject summary;
  summary.Add("runs", uint64_t(seeds.size()));
  summary.Add("meanEventCount", meanEvents);
  summary.Add("eventCountStandardDeviation",
              std::sqrt(eventM2 / double(seeds.size())));
  summary.Add("minimumEventCount", minimumEvents);
  summary.Add("maximumEventCount", maximumEvents);
  CPLJSONObject scores;
  for (const auto &entry : meanScores)
    scores.Add(entry.first, entry.second / double(seeds.size()));
  summary.Add("meanSideScores", scores);
  result.Add("summary", summary);
  return result;
}

// 枚举有限笛卡尔积，每种参数组合均执行完整多种子实验与指标分析。
CPLJSONObject matrix(const std::filesystem::path &scenarioPath,
                     const std::filesystem::path &definitionPath) {
  CPLJSONDocument definition;
  if (!definition.Load(definitionPath.string()))
    throw std::invalid_argument("Cannot load matrix definition");
  auto root = definition.GetRoot();
  auto seedValues = root.GetObj("seeds");
  auto parameters = root.GetObj("parameters");
  if (seedValues.GetType() != CPLJSONObject::Type::Array ||
      seedValues.ToArray().Size() == 0 ||
      parameters.GetType() != CPLJSONObject::Type::Array ||
      parameters.ToArray().Size() == 0 ||
      parameters.ToArray().Size() > 8)
    throw std::invalid_argument("Matrix needs seeds and 1 to 8 parameters");
  std::vector<uint64_t> seeds;
  std::set<uint64_t> uniqueSeeds;
  for (const auto &seed : seedValues.ToArray()) {
    if ((seed.GetType() != CPLJSONObject::Type::Integer &&
         seed.GetType() != CPLJSONObject::Type::Long) || seed.ToLong() < 0 ||
        !uniqueSeeds.insert(uint64_t(seed.ToLong())).second)
      throw std::invalid_argument("Invalid matrix seed");
    seeds.push_back(uint64_t(seed.ToLong()));
  }
  struct Parameter {
    std::string path;
    std::vector<CPLJSONObject> values;
  };
  std::vector<Parameter> dimensions;
  std::set<std::string> uniquePaths;
  size_t combinations = 1;
  for (const auto &item : parameters.ToArray()) {
    Parameter dimension;
    dimension.path = required(item, "path");
    pointerTokens(dimension.path);
    auto values = item.GetObj("values");
    if (!uniquePaths.insert(dimension.path).second ||
        values.GetType() != CPLJSONObject::Type::Array ||
        values.ToArray().Size() == 0 || values.ToArray().Size() > 50)
      throw std::invalid_argument("Invalid matrix parameter values");
    for (const auto &value : values.ToArray()) {
      auto type = value.GetType();
      if (type != CPLJSONObject::Type::Integer &&
          type != CPLJSONObject::Type::Long &&
          type != CPLJSONObject::Type::Double &&
          type != CPLJSONObject::Type::String &&
          type != CPLJSONObject::Type::Boolean)
        throw std::invalid_argument("Matrix values must be scalar");
      dimension.values.push_back(value);
    }
    if (combinations > 1000 / dimension.values.size())
      throw std::invalid_argument("Matrix exceeds one thousand combinations");
    combinations *= dimension.values.size();
    dimensions.push_back(std::move(dimension));
  }
  if (seeds.size() > 1000 / combinations)
    throw std::invalid_argument("Matrix exceeds one thousand runs");
  auto temporary = std::filesystem::temp_directory_path() /
      ("simulation-matrix-" + std::to_string(
          std::chrono::steady_clock::now().time_since_epoch().count()) + ".json");
  CPLJSONArray variants;
  try {
    for (size_t combination = 0; combination < combinations; ++combination) {
      CPLJSONDocument scenarioDocument;
      if (!scenarioDocument.Load(scenarioPath.string()))
        throw std::invalid_argument("Cannot reload matrix scenario");
      auto scenarioRoot = scenarioDocument.GetRoot();
      CPLJSONObject assigned;
      size_t offset = combination;
      for (const auto &dimension : dimensions) {
        const auto &value = dimension.values[offset % dimension.values.size()];
        offset /= dimension.values.size();
        setPointer(scenarioRoot, dimension.path, value);
        assigned.Add(dimension.path, value);
      }
      std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
      if (!output)
        throw std::runtime_error("Cannot create matrix scenario");
      output << scenarioRoot.Format(CPLJSONObject::PrettyFormat::Plain);
      output.close();
      if (!output)
        throw std::runtime_error("Cannot write matrix scenario");
      CPLJSONObject variant;
      variant.Add("index", uint64_t(combination));
      variant.Add("parameters", assigned);
      variant.Add("analysis", batch(temporary, seeds));
      variants.Add(variant);
    }
  } catch (...) {
    std::error_code ignored;
    std::filesystem::remove(temporary, ignored);
    throw;
  }
  std::filesystem::remove(temporary);
  CPLJSONObject result;
  result.Add("kind", "matrix");
  result.Add("variantCount", uint64_t(combinations));
  result.Add("runCount", uint64_t(combinations * seeds.size()));
  result.Add("variants", variants);
  return result;
}

// 从初始状态或已确认检查点依次推进，返回指定时刻的世界快照。
CPLJSONObject replay(const std::filesystem::path &scenarioPath,
                     const std::vector<uint64_t> &times,
                     const std::filesystem::path &checkpointPath) {
  auto scenario = loadScenario(scenarioPath);
  auto objectives = loadObjectives(scenarioPath, scenario.engine.world());
  if (!checkpointPath.empty())
    scenario.engine.restore(loadCheckpoint(checkpointPath, scenario.identity));
  const auto origin = scenario.engine.now();
  CPLJSONArray snapshots;
  Time previous = origin;
  for (auto value : times) {
    if (value < uint64_t(previous) || value > uint64_t(scenario.duration))
      throw std::invalid_argument("Replay times must increase within scenario duration");
    scenario.engine.runUntil(Time(value));
    snapshots.Add(report(std::to_string(value), scenario.identity,
                         scenario.engine, objectives));
    previous = Time(value);
  }
  CPLJSONObject result;
  result.Add("kind", "replay");
  result.Add("originUs", GInt64(origin));
  result.Add("snapshots", snapshots);
  return result;
}

// 从相同检查点分别运行基线和分叉，并输出相对于基线的终态差异。
CPLJSONObject branches(const std::filesystem::path &scenarioPath,
                       const std::filesystem::path &checkpointPath,
                       const std::filesystem::path &definitionPath) {
  auto reference = loadScenario(scenarioPath);
  auto checkpoint = loadCheckpoint(checkpointPath, reference.identity);
  if (checkpoint.now > reference.duration)
    throw std::invalid_argument("Checkpoint exceeds scenario duration");
  auto objectives = loadObjectives(scenarioPath, reference.engine.world());
  CPLJSONDocument document;
  if (!document.Load(definitionPath.string()))
    throw std::invalid_argument("Cannot load branch definition");
  auto variants = document.GetRoot().GetObj("branches");
  if (variants.GetType() != CPLJSONObject::Type::Array ||
      variants.ToArray().Size() == 0 || variants.ToArray().Size() > 100)
    throw std::invalid_argument("Branch definitions need 1 to 100 variants");
  reference.engine.restore(checkpoint);
  reference.engine.runUntil(reference.duration);
  auto baseline = report("baseline", reference.identity,
                         reference.engine, objectives);
  CPLJSONArray runs;
  std::set<std::string> ids;
  for (const auto &item : variants.ToArray()) {
    auto id = required(item, "id");
    if (!ids.insert(id).second || id == "baseline")
      throw std::invalid_argument("Duplicate or reserved branch ID");
    auto events = item.GetObj("events");
    if (events.GetType() != CPLJSONObject::Type::Array ||
        events.ToArray().Size() > 1000)
      throw std::invalid_argument("Invalid branch event list");
    auto variant = loadScenario(scenarioPath);
    variant.engine.restore(checkpoint);
    for (const auto &event : events.ToArray())
      variant.engine.schedule(branchEvent(event, variant.engine, variant.duration));
    variant.engine.runUntil(variant.duration);
    auto run = report(id, variant.identity, variant.engine, objectives);
    CPLJSONObject diff;
    diff.Add("eventCountDelta", GInt64(variant.engine.journalCount()) -
                                    GInt64(reference.engine.journalCount()));
    CPLJSONArray changed;
    for (const auto &entry : variant.engine.world()) {
      const auto &before = reference.engine.world().at(entry.first);
      const auto &after = entry.second;
      if (before.mode != after.mode || before.position.longitude != after.position.longitude ||
          before.position.latitude != after.position.latitude ||
          before.position.depth != after.position.depth ||
          before.components != after.components)
        changed.Add(entry.first);
    }
    diff.Add("changedEntities", changed);
    run.Add("differenceFromBaseline", diff);
    runs.Add(run);
  }
  CPLJSONObject result;
  result.Add("kind", "branches");
  result.Add("checkpointUs", GInt64(checkpoint.now));
  result.Add("baseline", baseline);
  result.Add("branches", runs);
  return result;
}

// 将报告写入目标文件或标准输出，文件写入失败会传播错误。
void outputReport(const CPLJSONObject &reportValue,
                  const std::filesystem::path &path) {
  const auto content = reportValue.Format(CPLJSONObject::PrettyFormat::Pretty) + "\n";
  if (path.empty()) {
    std::cout << content;
    return;
  }
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  output << content;
  output.close();
  if (!output)
    throw std::runtime_error("Cannot write analysis report");
}
} // namespace

// 执行独立批量试验或从已确认检查点分叉的对比分析。
int main(int argc, char **argv) {
  try {
    if (argc < 4 || (argc % 2) != 0)
      throw std::invalid_argument("Usage: SimulationAnalysis SCENARIO --seeds CSV | --matrix FILE | --replay-times CSV [--checkpoint FILE] | --checkpoint FILE --branches FILE [--output FILE]");
    std::filesystem::path scenario = argv[1], checkpoint, definition, matrixFile, output;
    std::string seeds, replayTimes;
    for (int i = 2; i < argc; i += 2) {
      const std::string option = argv[i], value = argv[i + 1];
      if (option == "--seeds") seeds = value;
      else if (option == "--matrix") matrixFile = value;
      else if (option == "--replay-times") replayTimes = value;
      else if (option == "--checkpoint") checkpoint = value;
      else if (option == "--branches") definition = value;
      else if (option == "--output") output = value;
      else throw std::invalid_argument("Unknown analysis option: " + option);
    }
    if (!seeds.empty() && replayTimes.empty() && checkpoint.empty() &&
        definition.empty() && matrixFile.empty())
      outputReport(batch(scenario, parseSeeds(seeds)), output);
    else if (seeds.empty() && !matrixFile.empty() && replayTimes.empty() &&
             checkpoint.empty() && definition.empty())
      outputReport(matrix(scenario, matrixFile), output);
    else if (seeds.empty() && matrixFile.empty() && !replayTimes.empty() &&
             definition.empty())
      outputReport(replay(scenario, parseSeeds(replayTimes), checkpoint), output);
    else if (seeds.empty() && matrixFile.empty() && replayTimes.empty() && !checkpoint.empty() &&
             !definition.empty())
      outputReport(branches(scenario, checkpoint, definition), output);
    else
      throw std::invalid_argument("Choose either batch seeds or checkpoint branches");
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "Simulation analysis failed: " << error.what() << '\n';
    return 1;
  }
}
