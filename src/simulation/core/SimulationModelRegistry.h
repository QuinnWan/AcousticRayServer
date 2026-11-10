#pragma once
#include "SimulationCore.h"
#include <map>

namespace simulation {
struct ModelRegistration {
  std::string eventType;
  std::string name;
  std::string version;
  std::shared_ptr<Model> model;
  bool periodic = false;
};

// 想定装配期的显式模型目录，注册完成后再绑定引擎。
class ModelRegistry {
public:
  // 注册一个具名版本模型；同一事件类型可由多个不同模型共同处理。
  void add(ModelRegistration registration);
  // 检查指定类型是否有处理模型，以及是否允许配置周期调用。
  bool supports(const std::string &eventType, bool periodic = false) const;
  // 验证想定要求的模型和版本已在指定事件类型上注册。
  bool contains(const std::string &eventType, const std::string &name,
                const std::string &version) const;
  // 按稳定顺序装配全部模型；注册对象必须在引擎运行期保持有效。
  void attach(Engine &engine) const;
  // 返回排序后的模型版本清单，用于检查点身份约束。
  std::string manifest() const;

private:
  std::map<std::string, std::map<std::string, ModelRegistration>> entries_;
};
} // namespace simulation
