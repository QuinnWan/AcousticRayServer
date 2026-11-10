#pragma once
#include "SimulationCore.h"

namespace simulation {
// 在球面坐标上按局部东/北速度推进位置；深度按向下为正的速度积分。
Position advancePosition(const Position &start, double eastMetersPerSecond,
                         double northMetersPerSecond,
                         double verticalMetersPerSecond, double seconds);
// 返回球面最短水平弧与深度差构成的三维距离，单位为米。
double geographicDistanceMeters(const Position &a, const Position &b);
} // namespace simulation
