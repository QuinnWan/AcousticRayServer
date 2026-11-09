#pragma once
#include "AcousticModel.h"
#include "OceanEnvironment.h"
#include "SimulationCore.h"
#include <memory>
namespace simulation {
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
  OceanObservationModel(std::shared_ptr<OceanEnvironment> ocean, int period)
      : ocean_(std::move(ocean)), period_(period) {
    if (!ocean_)
      throw std::invalid_argument("Null ocean model");
  }
  void handle(const Event &, const World &, Context &, Commands &) override;

private:
  std::shared_ptr<OceanEnvironment> ocean_;
  int period_;
};
class AcousticObservationModel : public Model {
public:
  // 持有观测所需的海洋和地形数据源。
  AcousticObservationModel(std::shared_ptr<OceanEnvironment> ocean,
                           std::shared_ptr<TerrainReader> terrain, int period)
      : ocean_(std::move(ocean)), terrain_(std::move(terrain)),
        period_(period) {
    if (!ocean_ || !terrain_)
      throw std::invalid_argument("Null acoustic environment");
  }
  void handle(const Event &, const World &, Context &, Commands &) override;

private:
  std::shared_ptr<OceanEnvironment> ocean_;
  std::shared_ptr<TerrainReader> terrain_;
  int period_;
};
} // namespace simulation
