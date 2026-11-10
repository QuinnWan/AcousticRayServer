#include "SimulationModelRegistry.h"

namespace simulation {
namespace {
// 将模型名称和版本限制为可读且稳定的短标识符。
bool validToken(const std::string &token) {
  if (token.empty() || token.size() > 64)
    return false;
  for (unsigned char c : token)
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
          (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.'))
      return false;
  return true;
}
} // namespace

// 保存模型共享所有权并拒绝相同事件类型下的重复模型名。
void ModelRegistry::add(ModelRegistration registration) {
  if (!validToken(registration.eventType) || !validToken(registration.name) ||
      !validToken(registration.version) || !registration.model)
    throw std::invalid_argument("Invalid model registration");
  auto &models = entries_[registration.eventType];
  auto name = registration.name;
  if (!models.emplace(std::move(name), std::move(registration)).second)
    throw std::invalid_argument("Duplicate model registration");
}

// 周期事件仅在至少一个注册模型明确支持时可配置。
bool ModelRegistry::supports(const std::string &eventType, bool periodic) const {
  auto found = entries_.find(eventType);
  if (found == entries_.end() || found->second.empty())
    return false;
  if (!periodic)
    return true;
  for (const auto &entry : found->second)
    if (entry.second.periodic)
      return true;
  return false;
}

// 比较运行时注册版本与想定声明的精确版本。
bool ModelRegistry::contains(const std::string &eventType,
                             const std::string &name,
                             const std::string &version) const {
  auto type = entries_.find(eventType);
  if (type == entries_.end())
    return false;
  auto model = type->second.find(name);
  return model != type->second.end() && model->second.version == version;
}

// 将目录中的共享模型注册到引擎，不转移模型所有权。
void ModelRegistry::attach(Engine &engine) const {
  for (const auto &type : entries_)
    for (const auto &model : type.second)
      engine.attach(type.first, model.second.model);
}

// 构造无顺序歧义的模型版本字符串。
std::string ModelRegistry::manifest() const {
  std::string result;
  for (const auto &type : entries_)
    for (const auto &model : type.second)
      result += type.first + "/" + model.first + "@" +
                model.second.version + ";";
  return result;
}
} // namespace simulation
