#include "SimulationCore.h"
#include "SimulationModels.h"
#include <cpl_json.h>
#include <chrono>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>

using namespace simulation;
namespace {
// 将命令行正整数限制在可重复运行的基准规模内。
int positiveArgument(const std::string &value, int maximum) {
  if (value.empty() || value.find_first_not_of("0123456789") != std::string::npos)
    throw std::invalid_argument("Invalid benchmark integer");
  auto parsed = std::stoull(value);
  if (parsed == 0 || parsed > uint64_t(maximum))
    throw std::invalid_argument("Benchmark integer outside supported range");
  return int(parsed);
}
} // namespace

// 构造确定性多实体运动场景，报告事件吞吐量而不设置硬编码机器门槛。
int main(int argc, char **argv) {
  try {
    int entities = 100, steps = 10;
    if (argc != 1 && argc != 5)
      throw std::invalid_argument("Usage: SimulationBenchmark [--entities N --steps N]");
    if (argc == 5) {
      for (int i = 1; i < argc; i += 2) {
        std::string option = argv[i];
        if (option == "--entities")
          entities = positiveArgument(argv[i + 1], 10000);
        else if (option == "--steps")
          steps = positiveArgument(argv[i + 1], 10000);
        else
          throw std::invalid_argument("Unknown benchmark option");
      }
    }
    if (uint64_t(entities) * uint64_t(steps) > 1000000)
      throw std::invalid_argument("Benchmark exceeds one million events");
    Engine engine(2026);
    engine.attach("motion", std::make_shared<MotionModel>(1000000));
    for (int i = 0; i < entities; ++i) {
      Entity entity;
      entity.id = "unit_" + std::to_string(i);
      entity.position = {120. + double(i % 100) * .01,
                         20. + double(i / 100) * .01, 100};
      entity.eastMetersPerSecond = 1;
      engine.addEntity(std::move(entity));
    }
    for (const auto &entry : engine.world())
      engine.periodic("motion", entry.first, 0, 1000000);
    const auto begin = std::chrono::steady_clock::now();
    engine.runUntil(Time(steps - 1) * 1000000);
    const auto end = std::chrono::steady_clock::now();
    auto seconds = std::chrono::duration<double>(end - begin).count();
    if (!std::isfinite(seconds) || seconds <= 0 ||
        engine.journalCount() != size_t(entities) * size_t(steps))
      throw std::runtime_error("Invalid benchmark execution");
    CPLJSONObject report;
    report.Add("entities", entities);
    report.Add("steps", steps);
    report.Add("events", uint64_t(engine.journalCount()));
    report.Add("elapsedSeconds", seconds);
    report.Add("eventsPerSecond", double(engine.journalCount()) / seconds);
    report.Add("finalTimeUs", GInt64(engine.now()));
    std::cout << report.Format(CPLJSONObject::PrettyFormat::Pretty) << '\n';
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "Simulation benchmark failed: " << error.what() << '\n';
    return 1;
  }
}
