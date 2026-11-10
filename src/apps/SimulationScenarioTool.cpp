#include "ScenarioLoader.h"
#include <cpl_json.h>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
// 加载并完整校验想定，返回与模型装配一致的摘要。
CPLJSONObject summary(const std::filesystem::path &path) {
  auto scenario = simulation::loadScenario(path);
  CPLJSONObject result;
  result.Add("valid", true);
  result.Add("schemaVersion", 2);
  result.Add("durationUs", GInt64(scenario.duration));
  result.Add("entityCount", uint64_t(scenario.engine.world().size()));
  result.Add("scenarioIdentity", scenario.identity);
  return result;
}

// 在同目录写入临时文件并原子替换迁移目标。
void writeAtomically(const std::filesystem::path &target,
                     const std::string &content) {
  auto temporary = target;
  temporary += ".tmp-" + std::to_string(
      std::chrono::steady_clock::now().time_since_epoch().count());
  try {
    std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
    if (!output)
      throw std::runtime_error("Cannot create migrated scenario");
    output << content;
    output.close();
    if (!output)
      throw std::runtime_error("Cannot write migrated scenario");
    std::filesystem::rename(temporary, target);
  } catch (...) {
    std::error_code ignored;
    std::filesystem::remove(temporary, ignored);
    throw;
  }
}
} // namespace

// 校验现有想定或将已校验 v1 想定迁移到 v2 并重新校验。
int main(int argc, char **argv) {
  try {
    if (argc == 3 && std::string(argv[1]) == "--validate") {
      auto scenario = simulation::loadScenario(argv[2]);
      CPLJSONObject result;
      result.Add("valid", true);
      CPLJSONDocument source;
      if (!source.Load(argv[2]))
        throw std::invalid_argument("Cannot load scenario JSON");
      result.Add("schemaVersion", source.GetRoot().GetInteger("schemaVersion"));
      result.Add("durationUs", GInt64(scenario.duration));
      result.Add("entityCount", uint64_t(scenario.engine.world().size()));
      result.Add("scenarioIdentity", scenario.identity);
      std::cout << result.Format(CPLJSONObject::PrettyFormat::Pretty) << '\n';
      return 0;
    }
    if (argc == 5 && std::string(argv[1]) == "--migrate-v1" &&
        std::string(argv[3]) == "--output") {
      auto sourcePath = std::filesystem::path(argv[2]);
      auto targetPath = std::filesystem::path(argv[4]);
      if (std::filesystem::absolute(sourcePath) ==
          std::filesystem::absolute(targetPath))
        throw std::invalid_argument("Migration output must differ from input");
      CPLJSONDocument document;
      if (!document.Load(sourcePath.string()) ||
          document.GetRoot().GetInteger("schemaVersion") != 1)
        throw std::invalid_argument("Migration requires schema v1 input");
      simulation::loadScenario(sourcePath);
      auto root = document.GetRoot();
      root.Set("schemaVersion", 2);
      auto candidate = targetPath;
      candidate += ".validate-" + std::to_string(
          std::chrono::steady_clock::now().time_since_epoch().count());
      try {
        std::ofstream temporary(candidate, std::ios::binary | std::ios::trunc);
        if (!temporary)
          throw std::runtime_error("Cannot create migration validation file");
        temporary << root.Format(CPLJSONObject::PrettyFormat::Pretty) << '\n';
        temporary.close();
        if (!temporary)
          throw std::runtime_error("Cannot write migration validation file");
        auto checked = summary(candidate);
        writeAtomically(targetPath, root.Format(CPLJSONObject::PrettyFormat::Pretty) + "\n");
        std::filesystem::remove(candidate);
        checked.Add("output", targetPath.string());
        std::cout << checked.Format(CPLJSONObject::PrettyFormat::Pretty) << '\n';
        return 0;
      } catch (...) {
        std::error_code ignored;
        std::filesystem::remove(candidate, ignored);
        throw;
      }
    }
    throw std::invalid_argument("Usage: SimulationScenarioTool --validate SCENARIO | --migrate-v1 SCENARIO --output FILE");
  } catch (const std::exception &error) {
    std::cerr << "Scenario tool failed: " << error.what() << '\n';
    return 1;
  }
}
