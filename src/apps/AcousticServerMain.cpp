#include "AcousticRoutes.h"
#include "HttpServerConfig.h"
#include "OceanEnvironment.h"
#include "OceanRoutes.h"
#include "SimulationTaskManager.h"
#include "SimulationTaskRoutes.h"
#include "TerrainReader.h"
#include <cstdlib>
#include <iostream>
// 装配专业模型、环境数据和仿真任务路由后启动服务。
int main(int argc, char **argv) {
  try {
    int port = 8080;
    if (argc == 3 && std::string(argv[1]) == "--port") {
      size_t n = 0;
      std::string s = argv[2];
      port = std::stoi(s, &n);
      if (n != s.size() || port < 1 || port > 65535)
        throw std::invalid_argument("Invalid port");
    } else if (argc != 1)
      throw std::invalid_argument("Usage: AcousticRayServer [--port PORT]");
    const char *path = std::getenv("TERRAIN_DATA_FILE");
    auto terrain = std::make_shared<TerrainReader>(
        path && *path ? path : ACOUSTIC_DEFAULT_TERRAIN_FILE);
    auto ocean = std::make_shared<OceanEnvironment>();
    const char *runsPath = std::getenv("SIMULATION_RUN_DIR");
    auto tasks = std::make_shared<simulation::SimulationTaskManager>(
        runsPath && *runsPath ? runsPath : "simulation-runs");
    httplib::Server server;
    configureHttpServer(server);
    registerOceanRoutes(server, ocean);
    registerAcousticRoutes(server, ocean, terrain);
    registerSimulationTaskRoutes(server, tasks,
                                 SIMULATION_DEFAULT_SCENARIO_DIR);
    std::cout << "AcousticRayServer listening on 127.0.0.1:" << port
              << std::endl;
    return server.listen("127.0.0.1", port) ? 0 : 1;
  } catch (const std::exception &e) {
    std::cerr << "Startup failed: " << e.what() << std::endl;
    return 1;
  }
}
