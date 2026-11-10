#pragma once
#include "SimulationCore.h"

namespace simulation {
// 按固定仿真间隔消耗或补充某一实体资源，结果限制在声明边界内。
class ResourceFlowModel : public Model {
public:
  // rate 单位为每秒资源量；interval 单位为仿真微秒。
  ResourceFlowModel(std::string resource, double ratePerSecond,
                    double floor, double ceiling, Time interval);
  // 将单次资源流转作为事件事务中的实体变更。
  void handle(const Event &, const World &, Context &, Commands &) override;

private:
  std::string resource_;
  double ratePerSecond_, floor_, ceiling_;
  Time interval_;
};
} // namespace simulation
