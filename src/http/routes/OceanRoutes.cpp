#include "OceanRoutes.h"
#include "HttpRequestSupport.h"
#include "OceanEnvironment.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cpl_json.h>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <netcdf.h>
#include <regex>
#include <stdexcept>
#include <vector>

namespace {
namespace fs = std::filesystem;
constexpr const char *SOURCE =
    "NOAA WOA23 1991-2020 climatology; 1 degree grid";
struct Field {
  const char *label;
  const char *name;
  const char *unit;
  bool derived;
};
const std::array<Field, 4> FIELDS{{{"温度", "temperature", "℃", false},
                                   {"盐度", "salinity", "PSU", false},
                                   {"密度", "density", "kg/m³", true},
                                   {"声速", "sound_speed", "m/s", true}}};
using QueryError = OceanDataError;
// 将海洋气候态周期转换为响应名称。
std::string periodName(int p) {
  return p == 0 ? "annual" : (p < 10 ? "0" : "") + std::to_string(p);
}
using Params = std::map<std::string, std::string>;
std::string parameter(const Params &p, const std::string &key,
                      const std::string &fallback = "") {
  auto it = p.find(key);
  return it == p.end() ? fallback : it->second;
}
// 读取海洋查询的有限浮点参数，缺省时使用给定值。
double number(const Params &p, const std::string &key,
              double fallback = std::numeric_limits<double>::quiet_NaN()) {
  auto it = p.find(key);
  if (it == p.end()) {
    if (std::isfinite(fallback))
      return fallback;
    throw QueryError(400, key + " must be a finite number");
  }
  try {
    return httpSupport::parseFiniteNumber(it->second, key);
  } catch (const std::invalid_argument &error) {
    throw QueryError(400, error.what());
  }
}
// 读取并校验网格采样数量。
int count(const Params &p, const std::string &key) {
  double n = number(p, key, 64);
  if (n < 2 || n > 256 || n != std::floor(n))
    throw QueryError(400, key + " must be an integer in [2,256]");
  return static_cast<int>(n);
}
// Explicit little-endian serialization; does not depend on host endianness.
void put16(std::string &out, uint16_t v) {
  out.push_back(char(v & 255));
  out.push_back(char(v >> 8));
}
// 按二进制响应格式写入浮点数。
void putFloat(std::string &out, float value) {
  static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559,
                "IEEE754 float32 required");
  uint32_t v;
  std::memcpy(&v, &value, 4);
  for (int i = 0; i < 4; ++i)
    out.push_back(char((v >> (i * 8)) & 255));
}
// 定位坐标值所在的相邻轴索引。
size_t bracket(const std::vector<double> &axis, double v) {
  auto it = std::upper_bound(axis.begin(), axis.end(), v);
  if (it == axis.begin())
    return 0;
  return std::min(size_t(it - axis.begin() - 1), axis.size() - 2);
}
struct QueryResult {
  std::string body;
  int field;
  int period;
};
class OceanStore {
public:
  std::shared_ptr<OceanEnvironment> environment;
  // 持有供所有海洋路由共用的环境数据源。
  explicit OceanStore(std::shared_ptr<OceanEnvironment> value)
      : environment(std::move(value)) {}
  // 从共享环境源获取指定周期数据。
  auto load(int period) { return environment->load(period); }
  // 列出共享环境源可用的周期。
  auto periods() { return environment->periods(); }
  // 组装海洋数据目录及字段元数据。
  CPLJSONObject catalog() {
    auto ps = periods();
    auto d = load(ps.front());
    CPLJSONObject root, data, bounds;
    CPLJSONArray types, dates;
    for (const auto &f : FIELDS) {
      CPLJSONObject field;
      field.Add("label", f.label);
      field.Add("value", f.label);
      field.Add("unit", f.unit);
      field.Add("derived", f.derived);
      types.Add(field);
    }
    for (int p : ps) {
      CPLJSONObject date;
      date.Add("label", periodName(p));
      date.Add("value", periodName(p));
      date.Add("maxDepth", load(p)->depth.back());
      dates.Add(date);
    }
    bounds.Add("lng_min", d->lon.front());
    bounds.Add("lng_max", d->lon.back());
    bounds.Add("lat_min", d->lat.front());
    bounds.Add("lat_max", d->lat.back());
    data.Add("source", SOURCE);
    data.Add("types", types);
    data.Add("dates", dates);
    data.Add("bounds", bounds);
    data.Add("maxDepth", d->depth.back());
    data.Add("missingValue", 0);
    data.Add("dateMeaning",
             "YYYYMM/ YYYYMMDD selects month of 1991-2020 climatology; years "
             "and days do not select daily observations");
    root.Add("code", 200);
    root.Add("data", data);
    return root;
  }
  // 组装环境数据资源列表响应。
  CPLJSONObject environmentList() {
    auto ps = periods();
    std::rotate(ps.begin(), ps.begin() + (ps.front() == 0), ps.end());
    CPLJSONArray children, items;
    for (int p : ps) {
      CPLJSONObject date;
      date.Add("label", p == 0 ? "annual" : std::to_string(p) + "月");
      date.Add("value", periodName(p));
      date.Add("maxDepth", load(p)->depth.back());
      children.Add(date);
    }
    for (const auto &f : FIELDS) {
      CPLJSONObject item;
      item.Add("label", f.label);
      item.Add("dim", 1);
      item.Add("unit", f.unit);
      item.Add("derived", f.derived);
      item.Add("source", SOURCE);
      item.Add("children", children);
      items.Add(item);
    }
    CPLJSONObject root;
    root.Add("code", 200);
    root.Add("data", items);
    return root;
  }
  // 解析海洋查询参数并抽取指定网格数据。
  QueryResult query(const Params &params) {
    int field = -1;
    for (int i = 0; i < 4; ++i)
      if (parameter(params, "type") == FIELDS[i].label)
        field = i;
    if (field < 0)
      throw QueryError(400, "type must be 温度 / 盐度 / 密度 / 声速");
    int period = OceanEnvironment::periodForDate(parameter(params, "date"));
    double xmin = number(params, "lng_min"), xmax = number(params, "lng_max"),
           ymin = number(params, "lat_min"), ymax = number(params, "lat_max");
    if (xmin >= xmax || ymin >= ymax)
      throw QueryError(400, "bbox minimum must be smaller than maximum");
    int nx = count(params, "lng_count"), ny = count(params, "lat_count");
    auto data = load(period);
    const auto &lon = data->lon, &lat = data->lat;
    if (xmin < lon.front() || xmax > lon.back() || ymin < lat.front() ||
        ymax > lat.back())
      throw QueryError(422, "bbox exceeds installed dataset; inspect "
                            "/environ/ocean/catalog for supported bounds");
    double maxDepth = number(params, "max_depth", data->depth.back());
    if (maxDepth <= 0 || maxDepth > 11000)
      throw QueryError(400, "max_depth must be in (0,11000] meters");
    auto depths = data->depth;
    if (maxDepth > depths.back()) {
      double last = depths.back();
      depths.push_back(std::min(maxDepth, last + 1));
      if (maxDepth > depths.back())
        depths.push_back(maxDepth);
    }
    size_t nz = std::min(
        depths.size(),
        std::max(size_t(2), size_t(std::lower_bound(depths.begin(),
                                                    depths.end(), maxDepth) -
                                   depths.begin()) +
                                1));
    std::vector<double> values(nz * nx * ny,
                               std::numeric_limits<double>::quiet_NaN());
    double minV = std::numeric_limits<double>::infinity(), maxV = -minV;
    for (size_t z = 0; z < nz && z < data->depth.size(); ++z)
      for (int y = 0; y < ny; ++y)
        for (int x = 0; x < nx; ++x) {
          double px = x == nx - 1 ? xmax : xmin + (xmax - xmin) * x / (nx - 1),
                 py = y == ny - 1 ? ymax : ymin + (ymax - ymin) * y / (ny - 1);
          size_t ix = bracket(lon, px), iy = bracket(lat, py);
          double wx = (px - lon[ix]) / (lon[ix + 1] - lon[ix]),
                 wy = (py - lat[iy]) / (lat[iy + 1] - lat[iy]);
          double total = 0, weight = 0;
          for (int dy = 0; dy <= 1; ++dy)
            for (int dx = 0; dx <= 1; ++dx) {
              float a = data->fields[field][(
                  (z * lat.size() + iy + dy) * lon.size() + ix + dx)];
              double w = (dy ? wy : 1 - wy) * (dx ? wx : 1 - wx);
              if (std::isfinite(a)) {
                total += double(a) * w;
                weight += w;
              }
            }
          if (weight > 1 - 1e-6) {
            double value = total / weight;
            values[(z * ny + y) * nx + x] = value;
            minV = std::min(minV, value);
            maxV = std::max(maxV, value);
          }
        }
    if (!std::isfinite(minV))
      throw QueryError(404, "No valid ocean observations in requested area");
    double pad = std::max((maxV - minV) * 0.01, 0.01);
    minV -= pad;
    maxV += pad;
    std::string body;
    body.reserve(44 + 2048 * 4 + values.size() * 2);
    for (double value : {xmin, xmax, ymin, ymax, maxV, minV, double(nx),
                         double(ny), double(nz), maxDepth, 2048.0})
      putFloat(body, float(value));
    for (int i = 0; i < 2048; ++i) {
      double z = maxDepth * i / 2047, index;
      if (z <= depths.front())
        index = 0;
      else if (z >= depths[nz - 1])
        index = nz - 1;
      else {
        size_t j = std::min(bracket(depths, z), nz - 2);
        index = j + (z - depths[j]) / (depths[j + 1] - depths[j]);
      }
      putFloat(body, float((index + 0.5) / nz * 40));
    }
    for (double value : values) {
      double normalized =
          std::isfinite(value)
              ? std::clamp((value - minV) / (maxV - minV), 0.0, 1.0) * 65535
              : 0;
      put16(body, static_cast<uint16_t>(std::nearbyint(normalized)));
    }
    return {std::move(body), field, period};
  }
};
} // namespace

// 使用默认海洋数据源注册环境路由。
void registerOceanRoutes(httplib::Server &server) {
  registerOceanRoutes(server, std::make_shared<OceanEnvironment>());
}
// 使用指定共享数据源注册环境目录和查询路由。
void registerOceanRoutes(httplib::Server &server,
                         std::shared_ptr<OceanEnvironment> environment) {
  if (!environment)
    throw std::invalid_argument("Null ocean environment");
  auto store = std::make_shared<OceanStore>(std::move(environment));
  auto active = std::make_shared<std::atomic<int>>(0);
  // 在统一处理器中校验参数、限制并发并返回海洋数据。
  auto handler = [store, active](const httplib::Request &request,
                                 httplib::Response &response) {
    try {
      if (request.path == "/environ/list")
        return httpSupport::sendJson(response, 200, store->environmentList());
      if (request.path == "/environ/ocean/catalog")
        return httpSupport::sendJson(response, 200, store->catalog());
      httpSupport::RequestSlot slot(*active, 2);
      Params params;
      if (request.params.size() > 24)
        throw QueryError(400, "Too many query parameters");
      for (const auto &p : request.params)
        if (!params.emplace(p.first, p.second).second)
          throw QueryError(400, "Duplicate query parameters");
      auto result = store->query(params);
      response.set_header("X-Ocean-Source", "NOAA-WOA23-1991-2020-climatology");
      response.set_header("X-Ocean-Period", periodName(result.period));
      response.set_header("X-Ocean-Field", FIELDS[result.field].name);
      response.set_header("X-Ocean-Missing", "0");
      response.set_header("X-Ocean-Derived",
                          FIELDS[result.field].derived ? "TEOS-10" : "false");
      response.set_content(std::move(result.body), "application/octet-stream");
    } catch (const httpSupport::RequestCapacityError &) {
      httpSupport::sendError(response, 503,
                             "Ocean query capacity reached; retry shortly");
    } catch (const QueryError &error) {
      httpSupport::sendError(response, error.status, error.what());
    } catch (const std::exception &error) {
      std::cerr << "Ocean data error: " << error.what() << std::endl;
      httpSupport::sendError(
          response, 500, "Ocean data processing failed; inspect server log");
    }
  };
  server.Get("/environ/list", handler);
  server.Get("/environ/ocean/catalog", handler);
  server.Get("/environ/queryArea_v2", handler);
}
