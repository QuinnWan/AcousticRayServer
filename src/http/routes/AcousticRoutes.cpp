#include "AcousticRoutes.h"
#include "AcousticDisplay.h"
#include "AcousticModel.h"
#include "HttpRequestSupport.h"
#include "OceanEnvironment.h"
#include "TerrainReader.h"
#include <atomic>
#include <cctype>
#include <cpl_json.h>
#include <cstring>
#include <set>
namespace {
// 从请求中读取有限浮点参数或使用默认值。
double number(const httplib::Request &req, const std::string &key,
              double fallback) {
  if (!req.has_param(key))
    return fallback;
  return httpSupport::parseFiniteNumber(req.get_param_value(key), key);
}
// 读取并约束整数参数范围。
int integer(const httplib::Request &req, const std::string &key, int fallback,
            int maximum) {
  double n = number(req, key, fallback);
  if (n < 1 || n > maximum || n != std::floor(n))
    throw std::invalid_argument(key + " must be an integer within limits");
  return int(n);
}
// 将 32 位整数写入二进制 HTTP 响应。
void put32(std::string &out, uint32_t v) {
  for (int i = 0; i < 4; ++i)
    out.push_back(char(v >> (8 * i)));
}
// 把声学求解网格打包为原始二进制响应。
std::string packRaw(const AcousticResult &result, const RayOptions &control) {
  checkComputation(control);
  const auto &q = result.request;
  CPLJSONObject meta;
  meta.Add("version", 1);
  meta.Add("quantity", result.quantity);
  meta.Add("unit", result.unit);
  meta.Add("calibrated", false);
  meta.Add("source", result.source);
  meta.Add("period", q.period);
  meta.Add("longitude", q.longitude);
  meta.Add("latitude", q.latitude);
  meta.Add("sourceDepth", q.sourceDepth);
  meta.Add("frequencyHz", q.frequencyHz);
  meta.Add("depthCount", q.depthCount);
  meta.Add("rangeCount", q.rangeCount);
  meta.Add("azimuthCount", q.azimuthCount);
  meta.Add("maxDepth", q.maxDepth);
  meta.Add("maxRange", q.maxRange);
  meta.Add("raysPerAzimuth", q.raysPerAzimuth);
  meta.Add("rayStep", q.rayStep);
  meta.Add("minLaunchAngle", q.minLaunchAngle);
  meta.Add("maxLaunchAngle", q.maxLaunchAngle);
  meta.Add("bottomEnergyRetention", q.bottomEnergyRetention);
  meta.Add("coverageTerminations",
           static_cast<GInt64>(result.coverageTerminations));
  meta.Add("otherTerminations", static_cast<GInt64>(result.otherTerminations));
  meta.Add(
      "layout",
      "azimuth,depth,range; endpoints included; azimuth=360*i/azimuthCount");
  meta.Add("boundaryModel", "ideal specular surface; specular piecewise-linear "
                            "bottom with explicit energy retention");
  CPLJSONArray depths, speeds;
  for (double v : result.profileDepths)
    depths.Add(v);
  for (double v : result.profileSpeeds)
    speeds.Add(v);
  meta.Add("profileDepths", depths);
  meta.Add("profileSpeeds", speeds);
  auto json = meta.Format(CPLJSONObject::PrettyFormat::Plain);
  std::string out = "ASR1";
  out.reserve(8 + json.size() + result.rayDensity.size() * 5);
  put32(out, uint32_t(json.size()));
  out += json;
  size_t i = 0;
  for (float v : result.rayDensity) {
    if (i++ % 65536 == 0)
      checkComputation(control);
    uint32_t bits;
    std::memcpy(&bits, &v, 4);
    put32(out, bits);
  }
  out.append(reinterpret_cast<const char *>(result.valid.data()),
             result.valid.size());
  return out;
}
// 将模型和参数异常统一映射为两个声学 HTTP 接口的状态码。
template <class Action>
void withAcousticErrors(httplib::Response &response, Action &&action) {
  try {
    action();
  } catch (const ComputationTimeout &e) {
    httpSupport::sendError(response, 504, e.what());
  } catch (const ComputationCancelled &e) {
    httpSupport::sendError(response, 499, e.what());
  } catch (const ComputationLimit &e) {
    httpSupport::sendError(response, 422, e.what());
  } catch (const httpSupport::RequestCapacityError &) {
    httpSupport::sendError(response, 503, "Acoustic capacity reached");
  } catch (const OceanDataError &e) {
    httpSupport::sendError(response, e.status, e.what());
  } catch (const std::invalid_argument &e) {
    httpSupport::sendError(response, 400, e.what());
  } catch (const std::length_error &e) {
    httpSupport::sendError(response, 400, e.what());
  } catch (const std::out_of_range &e) {
    httpSupport::sendError(response, 422, e.what());
  } catch (const std::exception &e) {
    httpSupport::sendError(response, 500, e.what());
  }
}
} // namespace
void registerAcousticRoutes(httplib::Server &server,
                            std::shared_ptr<OceanEnvironment> ocean,
                            std::shared_ptr<TerrainReader> terrain) {
  if (!ocean || !terrain)
    throw std::invalid_argument("Null model services");
  auto active = std::make_shared<std::atomic<int>>(0);
  auto solve = [ocean, terrain, active](const httplib::Request &req,
                                        httplib::Response &res) {
    withAcousticErrors(res, [&] {
      httpSupport::RequestSlot slot(*active, 2);
      if (req.get_header_value("Content-Type").find("application/json") !=
          std::string::npos)
        throw std::invalid_argument(
            "Use query parameters or application/x-www-form-urlencoded");
      const std::set<std::string> supported = {"lng",
                                               "lat",
                                               "maxRange",
                                               "sourceDepth",
                                               "frequency",
                                               "date",
                                               "maxDepth",
                                               "depthCount",
                                               "rangeCount",
                                               "azimuthCount",
                                               "raysPerAzimuth",
                                               "rayStep",
                                               "bottomEnergyRetention",
                                               "timeoutSeconds",
                                               "minLaunchAngle",
                                               "maxLaunchAngle"};
      std::set<std::string> seen;
      for (const auto &p : req.params)
        if (!supported.count(p.first) || !seen.insert(p.first).second)
          throw std::invalid_argument(
              "Unknown or duplicate acoustic parameter: " + p.first);
      AcousticRequest q;
      q.longitude = number(req, "lng", q.longitude);
      q.latitude = number(req, "lat", q.latitude);
      q.maxRange = number(req, "maxRange", q.maxRange / 1000) * 1000;
      q.sourceDepth = number(req, "sourceDepth", q.sourceDepth);
      q.frequencyHz = number(req, "frequency", q.frequencyHz);
      q.period = OceanEnvironment::periodForDate(req.get_param_value("date"));
      q.depthCount = integer(req, "depthCount", q.depthCount, 512);
      q.rangeCount = integer(req, "rangeCount", q.rangeCount, 2048);
      q.azimuthCount = integer(req, "azimuthCount", q.azimuthCount, 72);
      q.raysPerAzimuth = integer(req, "raysPerAzimuth", q.raysPerAzimuth, 4096);
      q.rayStep = number(req, "rayStep", q.rayStep);
      q.minLaunchAngle = number(req, "minLaunchAngle", q.minLaunchAngle);
      q.maxLaunchAngle = number(req, "maxLaunchAngle", q.maxLaunchAngle);
      q.bottomEnergyRetention =
          number(req, "bottomEnergyRetention", q.bottomEnergyRetention);
      q.maxDepth = number(req, "maxDepth",
                          0); // 0 selects the maximum of sampled profiles.
      if (req.has_param("maxDepth") && q.maxDepth == 0)
        throw std::invalid_argument("maxDepth must be in (0,11000]");
      q.validate();
      double seconds = number(req, "timeoutSeconds", 30);
      if (seconds < 0.001 || seconds > 120)
        throw std::invalid_argument("timeoutSeconds must be in [0.001,120]");
      q.control.deadline = std::chrono::steady_clock::now() +
                           std::chrono::milliseconds(int(seconds * 1000));
      q.control.cancelled = [&req] {
        return req.is_connection_closed && req.is_connection_closed();
      };
      auto result = AcousticModel().solve(q, *ocean, *terrain);
      res.set_header("X-Acoustic-Quantity", result.quantity);
      res.set_header("X-Acoustic-Unit", result.unit);
      res.set_header("X-Acoustic-Period", std::to_string(q.period));
      res.set_header("X-Acoustic-Coverage-Terminations",
                     std::to_string(result.coverageTerminations));
      res.set_header("X-Acoustic-Other-Terminations",
                     std::to_string(result.otherTerminations));
      if (req.path == "/api/compute") {
        auto out = AcousticDisplay::packLegacy(result, {}, q.control);
        res.set_header("X-Acoustic-Scale",
                       "relative-display-db; peak=120; uncalibrated");
        res.set_content(reinterpret_cast<const char *>(out.data()), out.size(),
                        "application/octet-stream");
      } else {
        res.set_header("X-Acoustic-Scale", "raw-uncalibrated");
        res.set_content(packRaw(result, q.control), "application/octet-stream");
      }
    });
  };
  server.Post("/api/compute", solve);
  server.Post("/api/acoustic/solve", solve);
  // 读取地形剖面并应用请求容量限制。
  server.Get("/environ/terrain", [terrain, active](const httplib::Request &req,
                                                   httplib::Response &res) {
    withAcousticErrors(res, [&] {
      httpSupport::RequestSlot slot(*active, 2);
      for (const char *key : {"lng_min", "lng_max", "lat_min", "lat_max"})
        if (!req.has_param(key) || req.get_param_value_count(key) != 1)
          throw std::invalid_argument("Missing or duplicate bbox parameter");
      auto out = terrain->getTerrainBinary(
          number(req, "lng_min", 0), number(req, "lng_max", 0),
          number(req, "lat_min", 0), number(req, "lat_max", 0));
      res.set_content(reinterpret_cast<const char *>(out.data()), out.size(),
                      "application/octet-stream");
    });
  });
}
