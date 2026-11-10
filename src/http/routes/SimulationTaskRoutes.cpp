#include "SimulationTaskRoutes.h"
#include "HttpRequestSupport.h"
#include "SimulationTaskManager.h"
#include <cpl_json.h>
#include <fstream>
#include <limits>

namespace {
using simulation::TaskInfo;

// 统一处理任务接口的参数、状态冲突与内部异常。
template <class Action>
void withTaskErrors(httplib::Response &response, Action &&action) {
  try {
    action();
  } catch (const simulation::TaskCapacityError &error) {
    httpSupport::sendError(response, 503, error.what());
  } catch (const simulation::TaskUnauthorized &error) {
    httpSupport::sendError(response, 403, error.what());
  } catch (const std::invalid_argument &error) {
    httpSupport::sendError(response, 400, error.what());
  } catch (const simulation::TaskNotFound &error) {
    httpSupport::sendError(response, 404, error.what());
  } catch (const std::out_of_range &error) {
    httpSupport::sendError(response, 422, error.what());
  } catch (const std::logic_error &error) {
    httpSupport::sendError(response, 409, error.what());
  } catch (const std::exception &error) {
    httpSupport::sendError(response, 500, error.what());
  }
}
// 从 Authorization 请求头读取任务能力凭证，不接受 URL 参数中的令牌。
std::string bearerToken(const httplib::Request &request) {
  auto value = request.get_header_value("Authorization");
  if (value.size() != 71 || value.substr(0, 7) != "Bearer ")
    throw simulation::TaskUnauthorized("Bearer credential required");
  return value.substr(7);
}
// 对完整世界与任务控制接口验证管理凭证。
void requireAdmin(const httplib::Request &request,
                  const std::shared_ptr<simulation::SimulationTaskManager> &tasks) {
  tasks->authorizeAdmin(request.matches[1].str(), bearerToken(request));
}
// 解析 JSON 对象请求体，并按接口约定决定是否接受空体。
CPLJSONObject requestObject(const httplib::Request &request, bool emptyOk) {
  if (request.body.empty() && emptyOk)
    return CPLJSONObject();
  if (request.get_header_value("Content-Type").find("application/json") != 0)
    throw std::invalid_argument("Content-Type must be application/json");
  CPLJSONDocument document;
  if (!document.LoadMemory(request.body) ||
      document.GetRoot().GetType() != CPLJSONObject::Type::Object)
    throw std::invalid_argument("Invalid JSON request body");
  return document.GetRoot();
}
// 仅允许读取预置想定目录下的单个 JSON 文件名。
std::string scenarioFromFile(const std::filesystem::path &directory,
                             const std::string &name) {
  if (name.empty() || name[0] == '.' || name.size() > 128 ||
      name.size() < 6 || name.substr(name.size() - 5) != ".json")
    throw std::invalid_argument("Invalid scenario file name");
  for (char c : name)
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
          (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.'))
      throw std::invalid_argument("Invalid scenario file name");
  auto path = directory / name;
  if (std::filesystem::is_symlink(path) || !std::filesystem::is_regular_file(path) ||
      std::filesystem::file_size(path) > 64 * 1024)
    throw std::invalid_argument("Scenario file unavailable or too large");
  std::ifstream input(path, std::ios::binary);
  if (!input)
    throw std::invalid_argument("Cannot read scenario file");
  return {std::istreambuf_iterator<char>(input),
          std::istreambuf_iterator<char>()};
}
// 读取非负分页参数，并在溢出或格式错误时报告客户端输入错误。
size_t pageNumber(const httplib::Request &request, const std::string &key,
                  size_t fallback) {
  if (!request.has_param(key))
    return fallback;
  auto value = request.get_param_value(key);
  if (value.empty() || value[0] == '-')
    throw std::invalid_argument("Invalid event page parameter: " + key);
  try {
    size_t end = 0;
    auto number = std::stoull(value, &end);
    if (end == value.size() && number <= std::numeric_limits<size_t>::max())
      return size_t(number);
  } catch (const std::exception &) {
    // 统一映射为无效分页参数。
  }
  throw std::invalid_argument("Invalid event page parameter: " + key);
}
// 将实体观测和黑板中的数值键值映射为 JSON 对象。
CPLJSONObject numberMap(const std::map<std::string, double> &values) {
  CPLJSONObject result;
  for (const auto &entry : values)
    result.Add(entry.first, entry.second);
  return result;
}
// 状态响应包含可供外部展示和继续决策的实体快照。
CPLJSONObject taskJson(const TaskInfo &info, bool includeWorld) {
  CPLJSONObject result;
  result.Add("id", info.id);
  result.Add("state", simulation::taskStateName(info.state));
  result.Add("nowUs", GInt64(info.now));
  result.Add("durationUs", GInt64(info.duration));
  result.Add("targetUs", GInt64(info.target));
  result.Add("eventCount", GInt64(info.eventCount));
  if (!info.error.empty())
    result.Add("error", info.error);
  if (includeWorld) {
    CPLJSONArray entities;
    for (const auto &entry : info.world) {
      const auto &entity = entry.second;
      CPLJSONObject item;
      item.Add("id", entity.id);
      item.Add("kind", entity.kind);
      item.Add("mode", entity.mode);
      CPLJSONObject relationships;
      for (const auto &relation : entity.relationships)
        relationships.Add(relation.first, relation.second);
      item.Add("relationships", relationships);
      item.Add("longitude", entity.position.longitude);
      item.Add("latitude", entity.position.latitude);
      item.Add("depth", entity.position.depth);
      item.Add("eastMetersPerSecond", entity.eastMetersPerSecond);
      item.Add("northMetersPerSecond", entity.northMetersPerSecond);
      item.Add("verticalMetersPerSecond", entity.verticalMetersPerSecond);
      item.Add("observations", numberMap(entity.observations));
      item.Add("blackboard", numberMap(entity.blackboard));
      entities.Add(item);
    }
    result.Add("entities", entities);
  }
  return result;
}
// 只序列化本阵营实体与已脱敏的接触轨迹。
CPLJSONObject sideJson(const simulation::SideTaskInfo &info) {
  CPLJSONObject result;
  result.Add("id", info.id);
  result.Add("state", simulation::taskStateName(info.state));
  result.Add("nowUs", GInt64(info.now));
  result.Add("durationUs", GInt64(info.duration));
  result.Add("eventCount", GInt64(info.eventCount));
  CPLJSONArray entities;
  for (const auto &entry : info.view.ownEntities) {
    const auto &entity = entry.second;
    CPLJSONObject item;
    item.Add("id", entity.id);
    item.Add("kind", entity.kind);
    item.Add("side", entity.side);
    item.Add("mode", entity.mode);
    CPLJSONObject relationships;
    for (const auto &relation : entity.relationships)
      relationships.Add(relation.first, relation.second);
    item.Add("relationships", relationships);
    item.Add("longitude", entity.position.longitude);
    item.Add("latitude", entity.position.latitude);
    item.Add("depth", entity.position.depth);
    item.Add("observations", numberMap(entity.observations));
    CPLJSONObject resources;
    auto found = entity.components.find("resources");
    if (found != entity.components.end())
      for (const auto &value : found->second)
        resources.Add(value.first, value.second);
    item.Add("resources", resources);
    entities.Add(item);
  }
  result.Add("entities", entities);
  CPLJSONArray contacts;
  for (const auto &entry : info.view.contacts) {
    const auto &contact = entry.second;
    CPLJSONObject item;
    item.Add("id", contact.id);
    item.Add("source", contact.source);
    item.Add("originSide", contact.originSide);
    item.Add("longitude", contact.estimate.longitude);
    item.Add("latitude", contact.estimate.latitude);
    item.Add("depth", contact.estimate.depth);
    item.Add("observedAtUs", GInt64(contact.observedAt));
    item.Add("expiresAtUs", GInt64(contact.expiresAt));
    item.Add("uncertaintyM", contact.uncertaintyMeters);
    item.Add("observationCount", GInt64(contact.observationCount));
    item.Add("eastMetersPerSecond", contact.eastMetersPerSecond);
    item.Add("northMetersPerSecond", contact.northMetersPerSecond);
    contacts.Add(item);
  }
  result.Add("contacts", contacts);
  return result;
}
} // namespace

// 为共享的任务管理器注册创建、控制、查询和事件分页接口。
void registerSimulationTaskRoutes(
    httplib::Server &server,
    std::shared_ptr<simulation::SimulationTaskManager> tasks,
    std::filesystem::path scenarioDirectory) {
  if (!tasks)
    throw std::invalid_argument("Null simulation task manager");
  // 创建任务并返回初始实体世界。
  server.Post("/api/simulations", [tasks, scenarioDirectory](
      const httplib::Request &request, httplib::Response &response) {
    withTaskErrors(response, [&] {
      auto body = requestObject(request, false);
      auto inlineScenario = body.GetObj("scenario");
      auto file = body.GetObj("scenarioFile");
      if ((inlineScenario.GetType() == CPLJSONObject::Type::Object) ==
          (file.GetType() == CPLJSONObject::Type::String))
        throw std::invalid_argument("Provide scenario or scenarioFile");
      std::string source = inlineScenario.GetType() == CPLJSONObject::Type::Object
                               ? inlineScenario.Format(CPLJSONObject::PrettyFormat::Plain)
                               : scenarioFromFile(scenarioDirectory, file.ToString());
      auto id = tasks->create(source);
      auto result = taskJson(tasks->info(id), true);
      auto credentials = tasks->credentials(id);
      CPLJSONObject access;
      access.Add("adminToken", credentials.adminToken);
      CPLJSONObject sides;
      for (const auto &entry : credentials.sideTokens)
        sides.Add(entry.first, entry.second);
      access.Add("sideTokens", sides);
      result.Add("capabilities", access);
      response.set_header("Location", "/api/simulations/" + id);
      httpSupport::sendJson(response, 201, result);
    });
  });
  // 列出已提交的任务摘要。
  server.Get("/api/simulations", [tasks](const httplib::Request &,
                                           httplib::Response &response) {
    withTaskErrors(response, [&] {
      CPLJSONArray items;
      for (const auto &info : tasks->list())
        items.Add(taskJson(info, false));
      CPLJSONObject result;
      result.Add("tasks", items);
      httpSupport::sendJson(response, 200, result);
    });
  });
  const std::string base = R"(/api/simulations/([0-9a-f]{32}))";
  // 返回单任务状态及最近提交的实体世界。
  server.Get(base, [tasks](const httplib::Request &request,
                           httplib::Response &response) {
    withTaskErrors(response, [&] {
      requireAdmin(request, tasks);
      httpSupport::sendJson(response, 200,
                            taskJson(tasks->info(request.matches[1]), true));
    });
  });
  // 仅凭指定阵营令牌读取该方最近提交的态势。
  server.Get(base + R"(/sides/([A-Za-z0-9_]{1,64}))",
             [tasks](const httplib::Request &request,
                     httplib::Response &response) {
    withTaskErrors(response, [&] {
      auto info = tasks->sideInfo(request.matches[1].str(),
                                  request.matches[2].str(), bearerToken(request));
      httpSupport::sendJson(response, 200, sideJson(info));
    });
  });
  // 接收运行目标并启动后台推进。
  server.Post(base + "/run", [tasks](const httplib::Request &request,
                                      httplib::Response &response) {
    withTaskErrors(response, [&] {
      requireAdmin(request, tasks);
      const auto id = request.matches[1].str();
      auto body = requestObject(request, true);
      auto target = body.GetObj("untilUs");
      if (target.IsValid() && target.GetType() != CPLJSONObject::Type::Integer &&
          target.GetType() != CPLJSONObject::Type::Long)
        throw std::invalid_argument("untilUs must be an integer");
      auto until = target.IsValid() ? target.ToLong() : tasks->info(id, false).duration;
      tasks->run(id, until);
      httpSupport::sendJson(response, 202, taskJson(tasks->info(id, false), false));
    });
  });
  // 登记暂停意图并立即返回已发布状态。
  server.Post(base + "/pause", [tasks](const httplib::Request &request,
                                        httplib::Response &response) {
    withTaskErrors(response, [&] {
      requireAdmin(request, tasks);
      const auto id = request.matches[1].str();
      tasks->pause(id);
      httpSupport::sendJson(response, 202, taskJson(tasks->info(id, false), false));
    });
  });
  // 同步推进到下一个事件时刻。
  server.Post(base + "/step", [tasks](const httplib::Request &request,
                                       httplib::Response &response) {
    withTaskErrors(response, [&] {
      requireAdmin(request, tasks);
      const auto id = request.matches[1].str();
      tasks->step(id);
      httpSupport::sendJson(response, 200, taskJson(tasks->info(id), true));
    });
  });
  // 登记停止意图或直接终止未运行任务。
  server.Post(base + "/stop", [tasks](const httplib::Request &request,
                                       httplib::Response &response) {
    withTaskErrors(response, [&] {
      requireAdmin(request, tasks);
      const auto id = request.matches[1].str();
      tasks->stop(id);
      httpSupport::sendJson(response, 202, taskJson(tasks->info(id, false), false));
    });
  });
  // 按游标分页读取已提交事件日志。
  server.Get(base + "/events", [tasks](const httplib::Request &request,
                                        httplib::Response &response) {
    withTaskErrors(response, [&] {
      requireAdmin(request, tasks);
      auto page = tasks->events(request.matches[1],
                                pageNumber(request, "cursor", 0),
                                pageNumber(request, "limit", 100));
      CPLJSONArray events;
      for (const auto &line : page.records) {
        CPLJSONDocument record;
        if (!record.LoadMemory(line))
          throw std::runtime_error("Corrupt task event record");
        events.Add(record.GetRoot());
      }
      CPLJSONObject result;
      result.Add("events", events);
      result.Add("nextCursor", GInt64(page.nextCursor));
      result.Add("total", GInt64(page.total));
      httpSupport::sendJson(response, 200, result);
    });
  });
}
