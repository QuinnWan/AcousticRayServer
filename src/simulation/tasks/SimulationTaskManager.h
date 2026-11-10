#pragma once
#include "ScenarioLoader.h"
#include <atomic>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace simulation {
enum class TaskState { Created, Running, Paused, Completed, Stopped, Failed };

struct TaskInfo {
  std::string id;
  TaskState state = TaskState::Created;
  Time now = 0;
  Time duration = 0;
  Time target = 0;
  size_t eventCount = 0;
  std::string error;
  World world;
};

struct EventPage {
  size_t nextCursor = 0;
  size_t total = 0;
  std::vector<std::string> records; // 经校验的 JSON 事件记录。
};
struct TaskCredentials {
  std::string adminToken;
  std::map<std::string, std::string> sideTokens;
};
struct SideTaskInfo {
  std::string id;
  TaskState state = TaskState::Created;
  Time now = 0;
  Time duration = 0;
  size_t eventCount = 0;
  SideView view;
};
struct TaskUnauthorized : std::runtime_error {
  using std::runtime_error::runtime_error;
};
struct TaskCapacityError : std::runtime_error {
  using std::runtime_error::runtime_error;
};
struct TaskNotFound : std::out_of_range {
  using std::out_of_range::out_of_range;
};

// 按任务隔离推演引擎；持久化后可由新进程继续运行。
class SimulationTaskManager {
public:
  explicit SimulationTaskManager(std::filesystem::path directory,
                                 size_t maxRunning = 2,
                                 Time segmentUs = 1000000);
  ~SimulationTaskManager();
  SimulationTaskManager(const SimulationTaskManager &) = delete;
  SimulationTaskManager &operator=(const SimulationTaskManager &) = delete;

  std::string create(const std::string &scenarioJson);
  // 仅供创建响应返回一次任务凭证；不包含在普通状态查询中。
  TaskCredentials credentials(const std::string &id) const;
  // 校验管理凭证后才允许读取完整真值或控制任务。
  void authorizeAdmin(const std::string &id, const std::string &token) const;
  // 校验阵营凭证并复制该方最近提交的态势快照。
  SideTaskInfo sideInfo(const std::string &id, const std::string &side,
                        const std::string &token) const;
  // 返回最近已提交的状态；摘要查询可不复制实体世界，且不等待模型求解。
  TaskInfo info(const std::string &id, bool includeWorld = true) const;
  std::vector<TaskInfo> list() const;
  void run(const std::string &id, Time target);
  void pause(const std::string &id);
  void step(const std::string &id);
  void stop(const std::string &id);
  EventPage events(const std::string &id, size_t cursor,
                   size_t limit = 100) const;

private:
  struct Task;
  std::shared_ptr<Task> find(const std::string &id) const;
  void execute(const std::shared_ptr<Task> &task);
  void commit(Task &task);
  void writeManifest(const Task &task) const;
  void publish(Task &task) const;
  TaskInfo copyPublished(const Task &task, bool includeWorld) const;

  std::filesystem::path directory_;
  size_t maxRunning_;
  Time segmentUs_;
  mutable std::mutex mutex_;
  std::map<std::string, std::shared_ptr<Task>> tasks_;
};
const char *taskStateName(TaskState state);
} // namespace simulation
