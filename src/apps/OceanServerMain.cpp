#include "HttpServerConfig.h"
#include "OceanRoutes.h"
#include <iostream>
// 启动海洋环境 HTTP 服务并处理监听参数。
int main(int argc, char **argv) {
  int port = 8080;
  if (argc == 3 && std::string(argv[1]) == "--port") {
    try {
      size_t end = 0;
      port = std::stoi(argv[2], &end);
      if (end != std::string(argv[2]).size() || port < 1 || port > 65535) throw std::invalid_argument("port");
    } catch (...) { std::cerr << "Invalid port" << std::endl; return 1; }
  } else if (argc != 1) { std::cerr << "Usage: OceanDataServer [--port PORT]" << std::endl; return 1; }
  httplib::Server server;
  configureHttpServer(server);
  registerOceanRoutes(server);
  std::cout << "OceanDataServer (native C++): http://127.0.0.1:" << port << std::endl;
  return server.listen("127.0.0.1", port) ? 0 : 1;
}
