#include "ScenarioLoader.h"
#include "SimulationPersistence.h"
#include <iostream>
#include <stdexcept>
#include <string>

using namespace simulation;
namespace {
// 命令行微秒值必须为非负整数。
Time argumentTime(const std::string &value) {
  size_t parsed = 0;
  auto result = std::stoll(value, &parsed);
  if (parsed != value.size() || result < 0)
    throw std::invalid_argument("Invalid time argument");
  return result;
}
} // namespace
int main(int argc, char **argv) {
  try {
    if (argc < 2)
      throw std::invalid_argument("Usage: SimulationRunner SCENARIO.json [--checkpoint FILE] [--resume FILE] [--until-us N] [--checkpoint-every-us N]");
    std::string checkpointPath, resumePath;
    Time requestedUntil = -1, checkpointInterval = 60000000;
    for (int i = 2; i < argc; i += 2) {
      if (i + 1 == argc)
        throw std::invalid_argument("Missing command-line option value");
      std::string option = argv[i], value = argv[i + 1];
      if (option == "--checkpoint")
        checkpointPath = value;
      else if (option == "--resume")
        resumePath = value;
      else if (option == "--until-us")
        requestedUntil = argumentTime(value);
      else if (option == "--checkpoint-every-us")
        checkpointInterval = argumentTime(value);
      else
        throw std::invalid_argument("Unknown command-line option: " + option);
    }
    if (checkpointInterval == 0)
      throw std::invalid_argument("Checkpoint interval must be positive");
    auto scenario = loadScenario(argv[1]);
    Time until = requestedUntil < 0 ? scenario.duration : requestedUntil;
    if (until > scenario.duration)
      throw std::invalid_argument("Target exceeds scenario duration");
    Engine &engine = scenario.engine;
    if (!resumePath.empty())
      engine.restore(loadCheckpoint(resumePath, scenario.identity));
    if (until < engine.now())
      throw std::invalid_argument("Target precedes checkpoint time");
    // 分段推进并释放已输出的事件记录，控制长期运行的内存用量。
    bool firstSegment = resumePath.empty();
    while (engine.now() < until || (firstSegment && until == 0)) {
      firstSegment = false;
      Time next = until - engine.now() > checkpointInterval
                      ? engine.now() + checkpointInterval
                      : until;
      engine.runUntil(next);
      for (const auto &record : engine.drainJournal())
        std::cout << record.event.at << ',' << record.event.sequence << ','
                  << record.event.type << ',' << record.event.entity << '\n';
      if (!checkpointPath.empty())
        saveCheckpoint(checkpointPath, engine.checkpoint(), scenario.identity);
    }
    std::cout << "final_time_us=" << engine.now()
              << " events=" << engine.journalCount() << '\n';
    for (const auto &entry : engine.world())
      std::cout << entry.first << " mode=" << entry.second.mode
                << " lon=" << entry.second.position.longitude
                << " lat=" << entry.second.position.latitude
                << " depth=" << entry.second.position.depth << '\n';
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "Simulation failed: " << error.what() << '\n';
    return 1;
  }
}
