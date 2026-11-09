#pragma once
#include "SimulationCore.h"
#include <filesystem>

namespace simulation {
// 文件格式包含版本、场景身份和校验值；恢复前须重新注册相同模型。
void saveCheckpoint(const std::filesystem::path &path, const Checkpoint &state,
                    const std::string &scenarioIdentity);
Checkpoint loadCheckpoint(const std::filesystem::path &path,
                          const std::string &scenarioIdentity);
} // namespace simulation
