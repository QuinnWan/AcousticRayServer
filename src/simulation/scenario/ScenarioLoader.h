#pragma once
#include "SimulationCore.h"
#include "SimulationModelRegistry.h"
#include <filesystem>
#include <functional>
#include <optional>
#include <string>

namespace simulation {
struct Scenario {
  // 以确定性随机种子初始化想定引擎。
  explicit Scenario(uint64_t seed) : engine(seed) {}
  Engine engine;
  Time duration = 0;
  std::string identity;
};

// 加载并校验想定，同时装配推演模型和初始事件。
Scenario loadScenario(const std::filesystem::path &path,
                      std::optional<uint64_t> seedOverride = std::nullopt,
                      const std::function<void(ModelRegistry &)> &configureModels = {});
} // namespace simulation
