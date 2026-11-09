#include "AcousticRoutes.h"
#include "HttpServerConfig.h"
#include "OceanEnvironment.h"
#include "OceanRoutes.h"
#include "TerrainReader.h"
#include <chrono>
#include <cpl_json.h>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <thread>
namespace fs = std::filesystem;
// 在 HTTP 断言失败时抛出可读错误。
void require(bool ok, const std::string &message) {
  if (!ok)
    throw std::runtime_error(message);
}
#include "ModelFixtures.h"
// 按小端序解读响应中的 32 位整数。
uint32_t u32(const std::string &s, size_t pos) {
  require(pos + 4 <= s.size(), "Read u32 bounds");
  uint32_t v = 0;
  for (int i = 0; i < 4; ++i)
    v |= uint32_t(uint8_t(s[pos + i])) << (8 * i);
  return v;
}
// 构造声学接口的有效基础请求参数。
httplib::Params params() {
  return {{"lng", "0.5"},           {"lat", "0.5"},
          {"maxRange", "0.5"},      {"sourceDepth", "100"},
          {"maxDepth", "500"},      {"depthCount", "21"},
          {"rangeCount", "51"},     {"azimuthCount", "2"},
          {"raysPerAzimuth", "21"}, {"rayStep", "5"}};
}
// 发送请求并检查预期 HTTP 状态。
void status(httplib::Client &client, httplib::Params p, int expected) {
  auto r = client.Post("/api/acoustic/solve", p);
  require(r && r->status == expected,
          "HTTP expected " + std::to_string(expected) + " got " +
              (r ? std::to_string(r->status) : "transport failure"));
}
// 覆盖声学接口的成功、错误和并发路径。
int main() {
  auto dir = fs::temp_directory_path() /
             ("acoustic-http-tests-" +
              std::to_string(
                  std::chrono::steady_clock::now().time_since_epoch().count()));
  httplib::Server server;
  std::thread thread;
  try {
    fs::create_directories(dir);
    oceanFixture(dir / "china_seas_00.nc", 1500);
    oceanFixture(dir / "china_seas_01.nc", 1600);
    terrainFixture(dir / "terrain.tif");
    auto ocean = std::make_shared<OceanEnvironment>(dir.string());
    auto terrain =
        std::make_shared<TerrainReader>((dir / "terrain.tif").string());
    configureHttpServer(server);
    registerOceanRoutes(server, ocean);
    registerAcousticRoutes(server, ocean, terrain);
    int port = server.bind_to_any_port("127.0.0.1");
    require(port > 0, "Bind acoustic HTTP tests");
    thread = std::thread([&] { server.listen_after_bind(); });
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!server.is_running()) {
      require(std::chrono::steady_clock::now() < deadline,
              "Server startup deadline");
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    httplib::Client client("127.0.0.1", port);
    client.set_read_timeout(10);
    auto p = params();
    auto raw = client.Post("/api/acoustic/solve", p);
    require(raw && raw->status == 200, "Raw solve status");
    const auto &body = raw->body;
    require(body.substr(0, 4) == "ASR1", "Versioned raw magic");
    size_t len = u32(body, 4);
    require(len < body.size() - 8, "Metadata bounds");
    CPLJSONDocument doc;
    require(doc.LoadMemory(body.substr(8, len)), "Raw metadata JSON");
    auto meta = doc.GetRoot();
    size_t cells = 21 * 51 * 2;
    require(body.size() == 8 + len + cells * 5,
            "Raw body density and mask lengths");
    require(!meta.GetBool("calibrated") &&
                meta.GetString("quantity") == "relative_ray_energy_density",
            "Physical quantity explicitly uncalibrated");
    require(meta.GetArray("profileSpeeds")[0].ToDouble() == 1500,
            "Raw profile provenance");
    for (size_t i = 0; i < cells; ++i) {
      uint32_t bits = u32(body, 8 + len + i * 4);
      float v;
      std::memcpy(&v, &bits, 4);
      require(std::isfinite(v) && v >= 0, "Raw floats finite");
      if (body[8 + len + cells * 4 + i] == 0)
        require(v == 0, "Missing cells have zero density");
    }
    auto automatic = params();
    automatic.erase("maxDepth");
    auto inferred = client.Post("/api/acoustic/solve", automatic);
    require(inferred && inferred->status == 200, "Automatic depth solve");
    CPLJSONDocument inferredMeta;
    require(inferredMeta.LoadMemory(
                inferred->body.substr(8, u32(inferred->body, 4))),
            "Automatic depth metadata");
    require(inferredMeta.GetRoot().GetDouble("maxDepth") == 400,
            "Depth inferred from solver terrain profiles");
    auto zeroDepth = params();
    zeroDepth.erase("maxDepth");
    zeroDepth.emplace("maxDepth", "0");
    status(client, zeroDepth, 400);
    auto oversized =
        client.Post("/api/acoustic/solve", std::string(70 * 1024, 'x'),
                    "application/x-www-form-urlencoded");
    require(oversized && oversized->status == 413,
            "Reject oversized request before route handling");
    auto legacy = client.Post("/api/compute", p);
    require(legacy && legacy->status == 200 &&
                legacy->body.size() == 20 + cells,
            "Legacy texture contract");
    require(
        legacy->get_header_value("X-Acoustic-Scale").find("relative-display") !=
            std::string::npos,
        "Legacy relative label");
    p.emplace("date", "01");
    auto month = client.Post("/api/acoustic/solve", p);
    require(month && month->status == 200, "Monthly solve");
    CPLJSONDocument monthly;
    require(monthly.LoadMemory(month->body.substr(8, u32(month->body, 4))),
            "Monthly metadata");
    require(monthly.GetRoot().GetArray("profileSpeeds")[0].ToDouble() == 1600,
            "Monthly SSP used by HTTP solver");
    for (auto entry : httplib::Params{{"lng", "nan"},
                                      {"lat", "inf"},
                                      {"maxRange", "-1"},
                                      {"maxRange", "10000"},
                                      {"frequency", "1000junk"},
                                      {"sourceDepth", "-2"},
                                      {"depthCount", "2.5"},
                                      {"timeoutSeconds", "0"},
                                      {"date", "20260230"}}) {
      auto bad = params();
      bad.erase(entry.first);
      bad.insert(entry);
      status(client, bad, 400);
    }
    auto duplicate = params();
    duplicate.emplace("lng", "0.6");
    status(client, duplicate, 400);
    auto unknown = params();
    unknown.emplace("typo", "1");
    status(client, unknown, 400);
    auto outside = params();
    outside.erase("lng");
    outside.emplace("lng", "2");
    status(client, outside, 422);
    auto buried = params();
    buried.erase("sourceDepth");
    buried.emplace("sourceDepth", "450");
    status(client, buried, 400);
    auto json = client.Post("/api/compute", "{}", "application/json");
    require(json && json->status == 400,
            "Unsupported JSON rejected explicitly");
    auto area = client.Get(
        "/environ/terrain?lng_min=-0.25&lng_max=0.5&lat_min=0.25&lat_max=0.75");
    require(area && area->status == 200 && area->body.size() == 12,
            "Clipped terrain HTTP");
    auto list = client.Get("/environ/list");
    require(list && list->status == 200, "Shared ocean route works");
    auto cors = client.Options("/api/acoustic/solve",
                               {{"Origin", "http://localhost:8082"}});
    require(cors && cors->status == 204 &&
                cors->get_header_value("Access-Control-Allow-Origin") ==
                    "http://localhost:8082",
            "Allowed acoustic preflight");
    auto foreign = client.Options("/api/acoustic/solve",
                                  {{"Origin", "https://example.com"}});
    require(foreign && foreign->status == 204 &&
                foreign->get_header_value("Access-Control-Allow-Origin") !=
                    "https://example.com",
            "Unlisted browser origin is not granted access");
    server.stop();
    thread.join();
    fs::remove_all(dir);
    std::cout << "Acoustic HTTP validation passed\n";
    return 0;
  } catch (const std::exception &e) {
    server.stop();
    if (thread.joinable())
      thread.join();
    fs::remove_all(dir);
    std::cerr << "FAIL: " << e.what() << "\n";
    return 1;
  }
}
