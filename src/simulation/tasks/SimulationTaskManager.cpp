#include "SimulationTaskManager.h"
#include "SimulationPersistence.h"
#include <array>
#include <cpl_json.h>
#include <fstream>
#include <iomanip>
#include <limits>
#include <random>
#include <sstream>

namespace simulation {
namespace fs = std::filesystem;
namespace {
constexpr size_t maxScenarioBytes = 64 * 1024;

// 任务 ID 仅由本服务生成，目录名固定为 32 位十六进制字符。
std::string newId() {
  std::random_device random;
  std::ostringstream output;
  output << std::hex << std::setfill('0');
  for (int i = 0; i < 16; ++i)
    output << std::setw(2) << (random() & 0xff);
  return output.str();
}
// 生成 256 位任务能力凭证，返回仅含小写十六进制字符的文本。
std::string newToken() {
  std::array<unsigned char, 32> bytes{};
#if defined(__unix__) || defined(__APPLE__)
  std::ifstream entropy("/dev/urandom", std::ios::binary);
  entropy.read(reinterpret_cast<char *>(bytes.data()), bytes.size());
  if (!entropy)
    throw std::runtime_error("Cannot read operating system entropy");
#else
  std::random_device random;
  for (auto &byte : bytes)
    byte = static_cast<unsigned char>(random());
#endif
  std::ostringstream output;
  output << std::hex << std::setfill('0');
  for (auto byte : bytes)
    output << std::setw(2) << unsigned(byte);
  return output.str();
}
// 检查持久化凭证格式，拒绝截断或异常字符。
bool validToken(const std::string &token) {
  if (token.size() != 64)
    return false;
  for (char c : token)
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
      return false;
  return true;
}
// 以固定长度逐字节比较凭证，避免根据首个不同字符提前退出。
bool tokenEquals(const std::string &expected, const std::string &actual) {
  if (!validToken(expected) || actual.size() != expected.size())
    return false;
  unsigned char difference = 0;
  for (size_t i = 0; i < expected.size(); ++i)
    difference |= static_cast<unsigned char>(expected[i] ^ actual[i]);
  return difference == 0;
}
// 拒绝非服务生成格式的目录名，防止恢复时越过任务目录边界。
bool validId(const std::string &id) {
  if (id.size() != 32)
    return false;
  for (char c : id)
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
      return false;
  return true;
}
// 将持久化名称还原为任务状态，未知状态视为损坏元数据。
TaskState parseState(const std::string &name) {
  if (name == "created") return TaskState::Created;
  if (name == "running") return TaskState::Running;
  if (name == "paused") return TaskState::Paused;
  if (name == "completed") return TaskState::Completed;
  if (name == "stopped") return TaskState::Stopped;
  if (name == "failed") return TaskState::Failed;
  throw std::invalid_argument("Invalid persisted task state");
}
// 事件以独立 JSON 行存储，游标与检查点中的总事件数对应。
std::string eventLine(const Event &event, size_t cursor) {
  CPLJSONObject result;
  result.Add("cursor", GInt64(cursor));
  result.Add("atUs", GInt64(event.at));
  result.Add("priority", event.priority);
  result.Add("sequence", GInt64(event.sequence));
  result.Add("periodicId", GInt64(event.periodicId));
  result.Add("type", event.type);
  result.Add("entity", event.entity);
  result.Add("text", event.text);
  CPLJSONObject labels;
  for (const auto &entry : event.labels)
    labels.Add(entry.first, entry.second);
  result.Add("labels", labels);
  CPLJSONObject numbers;
  for (const auto &entry : event.numbers)
    numbers.Add(entry.first, entry.second);
  result.Add("numbers", numbers);
  return result.Format(CPLJSONObject::PrettyFormat::Plain);
}
// 崩溃发生在日志写入和检查点替换之间时，只保留检查点确认的前缀。
void reconcileEvents(const fs::path &path, size_t expected) {
  std::ifstream input(path, std::ios::binary);
  if (!input)
    throw std::runtime_error("Missing task event log");
  size_t count = 0, offset = 0, committedOffset = 0;
  const auto fileSize = fs::file_size(path);
  std::string line;
  while (std::getline(input, line)) {
    offset += line.size() + 1;
    if (offset > fileSize) {
      if (count >= expected) {
        fs::resize_file(path, committedOffset);
        return;
      }
      throw std::runtime_error("Incomplete task event record");
    }
    if (count < expected) {
      CPLJSONDocument document;
      if (!document.LoadMemory(line) ||
          document.GetRoot().GetLong("cursor", -1) != GInt64(count))
        throw std::runtime_error("Invalid task event record");
    }
    ++count;
    if (count == expected)
      committedOffset = offset;
  }
  if (count < expected)
    throw std::runtime_error("Task event log shorter than checkpoint");
  if (count > expected || offset != fileSize)
    fs::resize_file(path, committedOffset);
}
// 同目录替换元数据，避免读到半写入的任务状态。
void atomicText(const fs::path &path, const std::string &content) {
  auto temporary = path;
  temporary += ".tmp";
  std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
  if (!output)
    throw std::runtime_error("Cannot create task metadata");
  output << content;
  output.close();
  if (!output)
    throw std::runtime_error("Cannot write task metadata");
  fs::rename(temporary, path);
}
} // namespace

// 返回任务状态在 HTTP 和清单中的稳定名称。
const char *taskStateName(TaskState state) {
  switch (state) {
  case TaskState::Created: return "created";
  case TaskState::Running: return "running";
  case TaskState::Paused: return "paused";
  case TaskState::Completed: return "completed";
  case TaskState::Stopped: return "stopped";
  case TaskState::Failed: return "failed";
  }
  return "invalid";
}

struct SimulationTaskManager::Task {
  // 为新任务建立零时刻快照，供不访问引擎的查询接口读取。
  Task(std::string taskId, fs::path taskDirectory, Scenario loaded)
      : id(std::move(taskId)), directory(std::move(taskDirectory)),
        scenario(std::move(loaded)) {
    published = {id, TaskState::Created, scenario.engine.now(),
                 scenario.duration, 0, scenario.engine.journalCount(), {},
                 scenario.engine.world()};
    credentials.adminToken = newToken();
    for (const auto &entry : scenario.engine.world())
      if (!credentials.sideTokens.count(entry.second.side))
        credentials.sideTokens.emplace(entry.second.side, newToken());
    for (const auto &entry : credentials.sideTokens)
      publishedViews.emplace(entry.first, scenario.engine.view(entry.first));
  }
  std::string id;
  fs::path directory;
  Scenario scenario;
  mutable std::mutex mutex; // 仅工作线程、单步和恢复操作访问 Engine。
  mutable std::mutex controlMutex; // 与模型计算无关的控制请求。
  mutable std::mutex snapshotMutex; // 最近一次已提交的只读状态。
  TaskInfo published;
  std::map<std::string, SideView> publishedViews;
  TaskCredentials credentials;
  std::thread worker;
  std::atomic<TaskState> state{TaskState::Created};
  // 模型工作线程只原子读取；写入和状态决策仍由 controlMutex 串行化。
  std::atomic<bool> pauseRequested{false}, stopRequested{false};
  Time target = 0;
  std::string error;
};

// 扫描已有任务，并将进程中断时的 running 状态恢复为 paused。
SimulationTaskManager::SimulationTaskManager(fs::path directory,
                                             size_t maxRunning,
                                             Time segmentUs)
    : directory_(fs::absolute(std::move(directory))),
      maxRunning_(maxRunning), segmentUs_(segmentUs) {
  if (maxRunning_ == 0 || segmentUs_ <= 0)
    throw std::invalid_argument("Invalid task manager limits");
  fs::create_directories(directory_);
  for (const auto &entry : fs::directory_iterator(directory_)) {
    if (entry.is_symlink() || !entry.is_directory() ||
        !validId(entry.path().filename().string()) ||
        !fs::exists(entry.path() / "manifest.json"))
      continue;
    const auto id = entry.path().filename().string();
    try {
      fs::permissions(entry.path(), fs::perms::owner_all,
                      fs::perm_options::replace);
      CPLJSONDocument manifest;
      if (!manifest.Load((entry.path() / "manifest.json").string()))
        throw std::runtime_error("Invalid task manifest");
      auto root = manifest.GetRoot();
      auto version = root.GetInteger("version");
      if ((version != 1 && version != 2) || root.GetString("id") != id)
        throw std::runtime_error("Task manifest version or ID mismatch");
      auto scenario = loadScenario(entry.path() / "scenario.json");
      auto checkpoint = loadCheckpoint(entry.path() / "checkpoint.bin",
                                       scenario.identity);
      reconcileEvents(entry.path() / "events.jsonl", checkpoint.journalSize);
      auto task = std::make_shared<Task>(id, entry.path(), std::move(scenario));
      if (version == 2) {
        task->credentials.adminToken = root.GetString("adminToken");
        if (!validToken(task->credentials.adminToken))
          throw std::runtime_error("Invalid task admin credential");
        task->credentials.sideTokens.clear();
        auto sides = root.GetObj("sideTokens");
        if (sides.GetType() != CPLJSONObject::Type::Object)
          throw std::runtime_error("Invalid task side credentials");
        for (const auto &value : sides.GetChildren()) {
          auto token = sides.GetString(value.GetName());
          if (value.GetType() != CPLJSONObject::Type::String ||
              !validToken(token) ||
              !task->credentials.sideTokens
                   .emplace(value.GetName(), token).second)
            throw std::runtime_error("Invalid task side credential");
        }
        for (const auto &entity : task->scenario.engine.world())
          if (!task->credentials.sideTokens.count(entity.second.side))
            throw std::runtime_error("Missing task side credential");
      }
      task->scenario.engine.restore(checkpoint);
      task->target = root.GetLong("targetUs", 0);
      if (task->target < 0 || task->target > task->scenario.duration)
        throw std::runtime_error("Invalid persisted task target");
      task->error = root.GetString("error");
      auto state = parseState(root.GetString("state"));
      task->state = state == TaskState::Running ? TaskState::Paused : state;
      if (state == TaskState::Running || version == 1)
        writeManifest(*task);
      publish(*task);
      tasks_.emplace(id, task);
    } catch (const std::exception &error) {
      // 单个任务损坏时仍让其他任务及专业模型服务正常启动。
      auto task = std::make_shared<Task>(id, entry.path(), Scenario{0});
      task->state = TaskState::Failed;
      task->error = error.what();
      publish(*task);
      tasks_.emplace(id, task);
    }
  }
}

// 停机时等待当前分段完成并落盘。
SimulationTaskManager::~SimulationTaskManager() {
  for (const auto &entry : tasks_) {
    std::lock_guard<std::mutex> control(entry.second->controlMutex);
    entry.second->pauseRequested = true;
  }
  for (const auto &entry : tasks_)
    if (entry.second->worker.joinable())
      entry.second->worker.join();
}

// 从任务索引获取共享所有权，允许索引锁释放后继续访问任务。
std::shared_ptr<SimulationTaskManager::Task>
SimulationTaskManager::find(const std::string &id) const {
  std::lock_guard<std::mutex> guard(mutex_);
  auto found = tasks_.find(id);
  if (found == tasks_.end())
    throw TaskNotFound("Simulation task not found");
  return found->second;
}

// 创建想定副本与零时刻检查点，成功后才将任务加入索引。
std::string SimulationTaskManager::create(const std::string &scenarioJson) {
  if (scenarioJson.empty() || scenarioJson.size() > maxScenarioBytes)
    throw std::invalid_argument("Scenario JSON exceeds size limit");
  std::string id;
  fs::path taskDirectory;
  do {
    id = newId();
    taskDirectory = directory_ / id;
  } while (!fs::create_directory(taskDirectory));
  try {
    fs::permissions(taskDirectory, fs::perms::owner_all,
                    fs::perm_options::replace);
    atomicText(taskDirectory / "scenario.json", scenarioJson);
    auto scenario = loadScenario(taskDirectory / "scenario.json");
    auto task = std::make_shared<Task>(id, taskDirectory, std::move(scenario));
    {
      std::ofstream events(taskDirectory / "events.jsonl", std::ios::binary);
      if (!events)
        throw std::runtime_error("Cannot create task event log");
    }
    saveCheckpoint(taskDirectory / "checkpoint.bin",
                   task->scenario.engine.checkpoint(), task->scenario.identity);
    writeManifest(*task);
    std::lock_guard<std::mutex> guard(mutex_);
    tasks_.emplace(id, task);
    return id;
  } catch (...) {
    std::error_code ignored;
    fs::remove_all(taskDirectory, ignored);
    throw;
  }
}
// 返回新任务的管理和阵营凭证，仅由创建响应调用。
TaskCredentials SimulationTaskManager::credentials(const std::string &id) const {
  return find(id)->credentials;
}
// 校验管理令牌以保护完整真值与控制操作。
void SimulationTaskManager::authorizeAdmin(const std::string &id,
                                           const std::string &token) const {
  auto task = find(id);
  if (!tokenEquals(task->credentials.adminToken, token))
    throw TaskUnauthorized("Task admin credential required");
}
// 从已发布快照返回阵营可见状态，不读取运行中的引擎。
SideTaskInfo SimulationTaskManager::sideInfo(
    const std::string &id, const std::string &side,
    const std::string &token) const {
  auto task = find(id);
  auto credential = task->credentials.sideTokens.find(side);
  if (credential == task->credentials.sideTokens.end() ||
      !tokenEquals(credential->second, token))
    throw TaskUnauthorized("Side credential required");
  std::lock_guard<std::mutex> guard(task->snapshotMutex);
  const auto &saved = task->published;
  auto view = task->publishedViews.find(side);
  if (view == task->publishedViews.end())
    throw std::runtime_error("Missing published side view");
  return {saved.id, saved.state, saved.now, saved.duration,
          saved.eventCount, view->second};
}

// 复制状态快照，避免向调用方暴露运行中的可变世界。
TaskInfo SimulationTaskManager::info(const std::string &id,
                                     bool includeWorld) const {
  auto task = find(id);
  return copyPublished(*task, includeWorld);
}

// 列出已提交摘要；每个任务的快照锁只在复制期间持有。
std::vector<TaskInfo> SimulationTaskManager::list() const {
  std::vector<std::shared_ptr<Task>> tasks;
  {
    std::lock_guard<std::mutex> guard(mutex_);
    for (const auto &entry : tasks_)
      tasks.push_back(entry.second);
  }
  std::vector<TaskInfo> result;
  for (const auto &task : tasks)
    result.push_back(copyPublished(*task, false));
  return result;
}

// 只复制已提交快照；摘要接口不会复制整个实体世界。
TaskInfo SimulationTaskManager::copyPublished(const Task &task,
                                              bool includeWorld) const {
  std::lock_guard<std::mutex> guard(task.snapshotMutex);
  const auto &saved = task.published;
  TaskInfo result{saved.id, saved.state, saved.now, saved.duration,
                  saved.target, saved.eventCount, saved.error, {}};
  if (includeWorld)
    result.world = saved.world;
  return result;
}

// 在引擎锁内构造快照，并以短暂的快照锁替换已发布状态。
void SimulationTaskManager::publish(Task &task) const {
  TaskInfo next{task.id, task.state.load(), task.scenario.engine.now(),
                task.scenario.duration, task.target,
                task.scenario.engine.journalCount(), task.error,
                task.scenario.engine.world()};
  std::map<std::string, SideView> views;
  for (const auto &entry : task.credentials.sideTokens)
    views.emplace(entry.first, task.scenario.engine.view(entry.first));
  std::lock_guard<std::mutex> guard(task.snapshotMutex);
  task.published = std::move(next);
  task.publishedViews = std::move(views);
}

// 将本段事件先写入日志，随后替换检查点和任务元数据。
void SimulationTaskManager::commit(Task &task) {
  auto records = task.scenario.engine.drainJournal();
  if (!records.empty()) {
    std::ofstream output(task.directory / "events.jsonl",
                         std::ios::binary | std::ios::app);
    if (!output)
      throw std::runtime_error("Cannot append task event log");
    auto cursor = task.scenario.engine.journalCount() - records.size();
    for (const auto &record : records)
      output << eventLine(record.event, cursor++) << '\n';
    output.close();
    if (!output)
      throw std::runtime_error("Cannot write task event log");
  }
  saveCheckpoint(task.directory / "checkpoint.bin",
                 task.scenario.engine.checkpoint(), task.scenario.identity);
  writeManifest(task);
  publish(task);
}

// 以原子替换记录任务状态、目标和错误信息。
void SimulationTaskManager::writeManifest(const Task &task) const {
  CPLJSONObject manifest;
  manifest.Add("version", 2);
  manifest.Add("id", task.id);
  manifest.Add("state", taskStateName(task.state.load()));
  manifest.Add("targetUs", GInt64(task.target));
  manifest.Add("error", task.error);
  manifest.Add("adminToken", task.credentials.adminToken);
  CPLJSONObject sides;
  for (const auto &entry : task.credentials.sideTokens)
    sides.Add(entry.first, entry.second);
  manifest.Add("sideTokens", sides);
  atomicText(task.directory / "manifest.json",
             manifest.Format(CPLJSONObject::PrettyFormat::Plain));
}

// 每个任务在自己的工作线程中按固定仿真时段推进。
void SimulationTaskManager::execute(const std::shared_ptr<Task> &task) {
  try {
    bool first = true;
    while (true) {
      // Engine 只由工作线程推进；控制请求读已发布快照，不等待模型求解。
      std::lock_guard<std::mutex> guard(task->mutex);
      {
        std::lock_guard<std::mutex> control(task->controlMutex);
        if (task->stopRequested)
          task->state = TaskState::Stopped;
        else if (task->pauseRequested)
          task->state = TaskState::Paused;
      }
      if (task->state != TaskState::Running) {
        writeManifest(*task);
        publish(*task);
        return;
      }
      auto &engine = task->scenario.engine;
      if (!first && engine.now() >= task->target) {
        {
          std::lock_guard<std::mutex> control(task->controlMutex);
          task->state = task->stopRequested
                            ? TaskState::Stopped
                            : engine.now() >= task->scenario.duration
                                  ? TaskState::Completed : TaskState::Paused;
        }
        writeManifest(*task);
        publish(*task);
        return;
      }
      first = false;
      Time next = task->target - engine.now() > segmentUs_
                      ? engine.now() + segmentUs_ : task->target;
      // 回调只读原子信号，可安全地由声学模型的并行射线线程调用。
      const std::function<bool()> interrupted = [task] {
        return task->pauseRequested.load() || task->stopRequested.load();
      };
      try {
        engine.runUntil(next, interrupted);
      } catch (const SimulationInterrupted &) {
        // 当前事件已回滚；提交本分段此前完成的事件和剩余队列。
        {
          std::lock_guard<std::mutex> control(task->controlMutex);
          task->state = task->stopRequested ? TaskState::Stopped
                                            : TaskState::Paused;
        }
        commit(*task);
        return;
      }
      commit(*task);
    }
  } catch (const std::exception &error) {
    std::lock_guard<std::mutex> guard(task->mutex);
    task->error = error.what();
    {
      std::lock_guard<std::mutex> control(task->controlMutex);
      task->state = TaskState::Failed;
    }
    try { writeManifest(*task); } catch (...) {}
    try { publish(*task); } catch (...) {}
  }
}

// 并发名额按正在运行的任务统计，结束的线程在复用前回收。
void SimulationTaskManager::run(const std::string &id, Time target) {
  std::lock_guard<std::mutex> managerGuard(mutex_);
  auto found = tasks_.find(id);
  if (found == tasks_.end())
    throw TaskNotFound("Simulation task not found");
  auto task = found->second;
  std::lock_guard<std::mutex> taskGuard(task->mutex);
  auto previous = task->state.load();
  if (previous != TaskState::Created && previous != TaskState::Paused)
    throw std::logic_error("Task cannot start in current state");
  if (target < task->scenario.engine.now() || target > task->scenario.duration)
    throw std::invalid_argument("Target outside remaining scenario duration");
  size_t active = 0;
  for (const auto &entry : tasks_)
    active += entry.second->state == TaskState::Running;
  if (active >= maxRunning_)
    throw TaskCapacityError("Simulation task capacity reached");
  if (task->worker.joinable())
    task->worker.join();
  task->target = target;
  {
    std::lock_guard<std::mutex> control(task->controlMutex);
    task->pauseRequested = false;
    task->stopRequested = false;
    task->state = TaskState::Running;
  }
  try {
    writeManifest(*task);
    publish(*task);
    task->worker = std::thread([this, task] { execute(task); });
  } catch (...) {
    {
      std::lock_guard<std::mutex> control(task->controlMutex);
      task->state = previous;
    }
    writeManifest(*task);
    publish(*task);
    throw;
  }
}

// 立即记录暂停意图；工作线程在当前引擎推进结束后执行。
void SimulationTaskManager::pause(const std::string &id) {
  auto task = find(id);
  std::lock_guard<std::mutex> control(task->controlMutex);
  if (task->state != TaskState::Running)
    throw std::logic_error("Only running tasks can be paused");
  task->pauseRequested = true;
}

// 单步处理同一仿真时刻的全部事件，并立即持久化结果。
void SimulationTaskManager::step(const std::string &id) {
  auto task = find(id);
  std::lock_guard<std::mutex> guard(task->mutex);
  auto state = task->state.load();
  if (state != TaskState::Created && state != TaskState::Paused)
    throw std::logic_error("Task cannot step in current state");
  try {
    auto &engine = task->scenario.engine;
    auto next = engine.nextEventTime();
    if (next && *next > task->scenario.duration) {
      engine.runUntil(task->scenario.duration);
      commit(*task);
    } else if (engine.step()) {
      commit(*task);
    }
    {
      std::lock_guard<std::mutex> control(task->controlMutex);
      task->state = task->scenario.engine.now() >= task->scenario.duration
                        ? TaskState::Completed : TaskState::Paused;
    }
    writeManifest(*task);
    publish(*task);
  } catch (const std::exception &error) {
    task->error = error.what();
    {
      std::lock_guard<std::mutex> control(task->controlMutex);
      task->state = TaskState::Failed;
    }
    writeManifest(*task);
    publish(*task);
    throw;
  }
}

// 运行中只登记终止意图；未运行任务直接持久化终态。
void SimulationTaskManager::stop(const std::string &id) {
  auto task = find(id);
  {
    std::lock_guard<std::mutex> control(task->controlMutex);
    if (task->state == TaskState::Running) {
      task->stopRequested = true;
      return;
    }
  }
  std::lock_guard<std::mutex> guard(task->mutex);
  {
    std::lock_guard<std::mutex> control(task->controlMutex);
    if (task->state == TaskState::Running) {
      task->stopRequested = true;
      return;
    }
    if (task->state != TaskState::Created && task->state != TaskState::Paused)
      throw std::logic_error("Task cannot stop in current state");
    task->state = TaskState::Stopped;
  }
  writeManifest(*task);
  publish(*task);
}

// 按从零开始的游标分页读取已提交事件。
EventPage SimulationTaskManager::events(const std::string &id, size_t cursor,
                                        size_t limit) const {
  if (limit == 0 || limit > 1000)
    throw std::invalid_argument("Event page limit must be 1..1000");
  auto task = find(id);
  std::lock_guard<std::mutex> guard(task->mutex);
  EventPage page;
  page.total = task->scenario.engine.journalCount();
  if (cursor > page.total)
    throw std::invalid_argument("Event cursor exceeds task event count");
  std::ifstream input(task->directory / "events.jsonl", std::ios::binary);
  if (!input)
    throw std::runtime_error("Cannot read task event log");
  std::string line;
  size_t index = 0;
  while (index < cursor && std::getline(input, line))
    ++index;
  if (index != cursor)
    throw std::runtime_error("Task event log is incomplete");
  while (page.records.size() < limit && index < page.total &&
         std::getline(input, line)) {
    page.records.push_back(line);
    ++index;
  }
  if (index < page.total && page.records.size() < limit)
    throw std::runtime_error("Task event log is incomplete");
  page.nextCursor = index;
  return page;
}
} // namespace simulation
