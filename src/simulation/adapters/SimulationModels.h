#pragma once
#include "AcousticModel.h"
#include "OceanEnvironment.h"
#include "SimulationCore.h"
#include "SimulationInteractions.h"
#include <memory>
#include <utility>
#include <vector>
namespace simulation {
// 将仿真微秒映射到年均或月度气候态数据集，输入须从零时刻开始递增。
class EnvironmentSchedule {
public:
  explicit EnvironmentSchedule(std::vector<std::pair<Time, int>> periods);
  // 返回给定仿真时刻适用的最近一个配置周期。
  int periodAt(Time now) const;

private:
  std::vector<std::pair<Time, int>> periods_;
};
// 周期运动只更新平台真实位置；行为模型读取单独的 observations。
class MotionModel : public Model {
public:
  // 记录运动更新周期并校验为正。
  explicit MotionModel(Time period) : period_(period) {
    if (period_ <= 0)
      throw std::invalid_argument("Invalid motion period");
  }
  void handle(const Event &, const World &, Context &, Commands &) override;

private:
  Time period_;
};
class OceanObservationModel : public Model {
public:
  // 持有海洋环境并记录观测使用的气候态周期。
  OceanObservationModel(std::shared_ptr<OceanEnvironment> ocean, int period);
  // 绑定随仿真时间切换的气候态周期表。
  OceanObservationModel(std::shared_ptr<OceanEnvironment> ocean,
                        EnvironmentSchedule schedule);
  void handle(const Event &, const World &, Context &, Commands &) override;

private:
  std::shared_ptr<OceanEnvironment> ocean_;
  EnvironmentSchedule schedule_;
};
class AcousticObservationModel : public Model {
public:
  // 持有观测所需的海洋和地形数据源。
  AcousticObservationModel(std::shared_ptr<OceanEnvironment> ocean,
                           std::shared_ptr<TerrainReader> terrain, int period);
  // 使用随时间选择的环境周期进行声学观测。
  AcousticObservationModel(std::shared_ptr<OceanEnvironment> ocean,
                           std::shared_ptr<TerrainReader> terrain,
                           EnvironmentSchedule schedule);
  void handle(const Event &, const World &, Context &, Commands &) override;

private:
  std::shared_ptr<OceanEnvironment> ocean_;
  std::shared_ptr<TerrainReader> terrain_;
  EnvironmentSchedule schedule_;
};
// 以明确的观测事件从真值生成阵营接触；不会自动暴露其他实体。
struct DetectionInput {
  const Entity &observer;
  const Entity &target;
  double distanceMeters;
  double rangeMeters;
  double probability;
};
class DetectionPolicy {
public:
  virtual ~DetectionPolicy() = default;
  // 依据输入和可恢复随机流决定是否产生观测。
  virtual bool detected(const DetectionInput &, Context &) const = 0;
};
class BernoulliRangeDetection : public DetectionPolicy {
public:
  bool detected(const DetectionInput &, Context &) const override;
};
class ContactObservationModel : public Model {
public:
  explicit ContactObservationModel(
      std::shared_ptr<DetectionPolicy> policy =
          std::make_shared<BernoulliRangeDetection>());
  void handle(const Event &, const World &, Context &, Commands &) override;

private:
  std::shared_ptr<DetectionPolicy> policy_;
};
// 对同阵营或友好阵营的指定资源转移执行统一裁决。
class ResourceTransferRule : public InteractionRule {
public:
  explicit ResourceTransferRule(std::string resource);
  InteractionDecision adjudicate(const Event &, const World &, Context &,
                                 Commands &) override;

private:
  std::string resource_;
};
class SupplyTransferRule : public ResourceTransferRule {
public:
  // 将旧版补给规则固定绑定到 supply 资源。
  SupplyTransferRule() : ResourceTransferRule("supply") {}
};
// 保留原有直接挂载接口；新想定通过 InteractionRegistry 注册规则。
class SupplyTransferModel : public Model {
public:
  void handle(const Event &, const World &, Context &, Commands &) override;
};
} // namespace simulation
