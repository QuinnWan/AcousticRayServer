#pragma once
#include "httplib.h"
#include <filesystem>
#include <memory>
namespace simulation { class SimulationTaskManager; }

// 注册推演任务的创建、控制、状态与事件查询接口。
void registerSimulationTaskRoutes(
    httplib::Server &server,
    std::shared_ptr<simulation::SimulationTaskManager> tasks,
    std::filesystem::path scenarioDirectory);
