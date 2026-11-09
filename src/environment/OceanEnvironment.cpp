#include "OceanEnvironment.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <map>
#include <mutex>
#include <netcdf.h>
#include <regex>
namespace fs = std::filesystem;
namespace {
std::mutex netcdfMutex;
// 将气候态周期转换为对外显示名称。
std::string periodName(int p) {
  return p == 0 ? "annual" : (p < 10 ? "0" : "") + std::to_string(p);
}
// 将周期转换为数据文件中的两位编号。
std::string filePeriod(int p) { return p == 0 ? "00" : periodName(p); }
// 将 NetCDF 错误码转换为异常。
void ncCheck(int code) {
  if (code != NC_NOERR)
    throw std::runtime_error(nc_strerror(code));
}
struct NCFile {
  int id = -1;
  // 打开只读 NetCDF 文件并持有句柄。
  explicit NCFile(const fs::path &path) {
    ncCheck(nc_open(path.string().c_str(), NC_NOWRITE, &id));
  }
  // 关闭本对象持有的 NetCDF 句柄。
  ~NCFile() {
    if (id >= 0)
      nc_close(id);
  }
  NCFile(const NCFile &) = delete;
  NCFile &operator=(const NCFile &) = delete;
};
// 读取可选数值属性并限制其长度。
std::vector<double> attribute(int id, int var, const char *name) {
  size_t length = 0;
  int code = nc_inq_attlen(id, var, name, &length);
  if (code == NC_ENOTATT)
    return {};
  ncCheck(code);
  if (length > 1024)
    throw std::runtime_error("Oversized NetCDF numeric attribute");
  std::vector<double> result(length);
  if (length)
    ncCheck(nc_get_att_double(id, var, name, result.data()));
  return result;
}
// 读取并校验一维递增坐标轴。
std::vector<double> coordinate(int id, const char *name, int &dimension) {
  int var, count;
  ncCheck(nc_inq_varid(id, name, &var));
  ncCheck(nc_inq_varndims(id, var, &count));
  if (count != 1)
    throw std::runtime_error("NC coordinates must be one-dimensional");
  ncCheck(nc_inq_vardimid(id, var, &dimension));
  size_t n;
  ncCheck(nc_inq_dimlen(id, dimension, &n));
  if (n < 2 || n > 1000000)
    throw std::runtime_error("Invalid NC coordinate length");
  std::vector<double> result(n);
  ncCheck(nc_get_var_double(id, var, result.data()));
  for (size_t i = 0; i < n; ++i)
    if (!std::isfinite(result[i]) || (i && result[i] <= result[i - 1]))
      throw std::runtime_error("NC coordinates must be finite and ascending");
  return result;
}

} // namespace
struct OceanEnvironment::Impl {
  fs::path directory;
  mutable std::mutex mutex;
  std::map<int, std::shared_ptr<const OceanDataset>> datasets;
};
// 选择数据目录并建立延迟加载缓存。
OceanEnvironment::OceanEnvironment(std::string directory)
    : impl(std::make_unique<Impl>()) {
  if (directory.empty()) {
    const char *v = std::getenv("OCEAN_DATA_DIR");
    directory = v && *v ? v : OCEAN_DEFAULT_DATA_DIR;
  }
  impl->directory = std::move(directory);
}
// 释放环境数据缓存及其资源。
OceanEnvironment::~OceanEnvironment() = default;
// 把支持的日期格式映射到年均或月度气候态。
int OceanEnvironment::periodForDate(const std::string &value) {
  if (value.empty() || value == "annual" || value == "1991-2020")
    return 0;
  if (std::regex_match(value, std::regex("([1-9]|1[0-2])月")))
    return std::stoi(value.substr(0, value.size() - std::string("月").size()));
  if (std::regex_match(value, std::regex("[0-9]{2}"))) {
    int p = std::stoi(value);
    if (p >= 1 && p <= 12)
      return p;
  }
  if (std::regex_match(value, std::regex("[0-9]{6}([0-9]{2})?"))) {
    int year = std::stoi(value.substr(0, 4)),
        month = std::stoi(value.substr(4, 2));
    if (year > 0 && month >= 1 && month <= 12) {
      if (value.size() == 6)
        return month;
      const int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
      bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
      int day = std::stoi(value.substr(6, 2));
      if (day >= 1 && day <= days[month - 1] + (month == 2 && leap))
        return month;
    }
  }
  throw OceanDataError(
      400, "date must be annual, 1991-2020, MM, YYYYMM, YYYYMMDD or 1月–12月; "
           "dates select climatological month, not real-time observations");
}
// 按周期加载并缓存经维度和缺失值校验的数据集。
std::shared_ptr<const OceanDataset> OceanEnvironment::load(int period) const {
  if (period < 0 || period > 12)
    throw std::invalid_argument("period must be in [0,12]");
  static const char *names[] = {"temperature", "salinity", "density",
                                "sound_speed"};
  std::lock_guard<std::mutex> lock(impl->mutex);
  auto found = impl->datasets.find(period);
  if (found != impl->datasets.end())
    return found->second;
  fs::path path =
      impl->directory / ("china_seas_" + filePeriod(period) + ".nc");
  if (!fs::exists(path))
    throw OceanDataError(404, "Climatology period " + filePeriod(period) +
                                  " is not installed");
  std::lock_guard<std::mutex> netcdfLock(netcdfMutex);
  NCFile nc(path);
  auto data = std::make_shared<OceanDataset>();
  std::array<int, 3> dims;
  data->depth = coordinate(nc.id, "depth", dims[0]);
  data->lat = coordinate(nc.id, "lat", dims[1]);
  data->lon = coordinate(nc.id, "lon", dims[2]);
  size_t n = data->depth.size();
  for (size_t size : {data->lat.size(), data->lon.size()}) {
    if (n > 200000000 / size)
      throw std::runtime_error("NC dataset exceeds supported size");
    n *= size;
  }
  for (size_t f = 0; f < 4; ++f) {
    int var, ndims;
    ncCheck(nc_inq_varid(nc.id, names[f], &var));
    ncCheck(nc_inq_varndims(nc.id, var, &ndims));
    if (ndims != 3)
      throw std::runtime_error("NC field dimensions must be depth,lat,lon");
    std::array<int, 3> fieldDims;
    ncCheck(nc_inq_vardimid(nc.id, var, fieldDims.data()));
    if (fieldDims != dims)
      throw std::runtime_error("NC field dimensions must be depth,lat,lon");
    auto fill = attribute(nc.id, var, "_FillValue"),
         missing = attribute(nc.id, var, "missing_value");
    fill.insert(fill.end(), missing.begin(), missing.end());
    auto scale = attribute(nc.id, var, "scale_factor"),
         offset = attribute(nc.id, var, "add_offset");
    double a = scale.empty() ? 1 : scale.front(),
           b = offset.empty() ? 0 : offset.front();
    auto &array = data->fields[f];
    array.resize(n);
    ncCheck(nc_get_var_float(nc.id, var, array.data()));
    for (float &v : array) {
      bool invalid = !std::isfinite(v);
      for (double sentinel : fill)
        if (v == static_cast<float>(sentinel))
          invalid = true;
      v = invalid ? std::numeric_limits<float>::quiet_NaN()
                  : static_cast<float>(v * a + b);
    }
  }
  impl->datasets[period] = data;
  return data;
}
// 列出数据目录中已安装的气候态周期。
std::vector<int> OceanEnvironment::periods() const {
  std::vector<int> result;
  for (int p = 0; p <= 12; ++p)
    if (fs::is_regular_file(impl->directory /
                            ("china_seas_" + filePeriod(p) + ".nc")))
      result.push_back(p);
  if (result.empty())
    throw OceanDataError(503, "No ocean data installed");
  return result;
}

namespace {
// 查找值所在的坐标轴区间并限制边界索引。
size_t interval(const std::vector<double> &a, double v) {
  auto i = std::upper_bound(a.begin(), a.end(), v);
  return i == a.begin() ? 0 : std::min(size_t(i - a.begin() - 1), a.size() - 2);
}
// 在同一深度层对四邻点做双线性插值。
double horizontal(const OceanDataset &d, size_t field, size_t z, double x,
                  double y) {
  size_t ix = interval(d.lon, x), iy = interval(d.lat, y);
  double wx = (x - d.lon[ix]) / (d.lon[ix + 1] - d.lon[ix]),
         wy = (y - d.lat[iy]) / (d.lat[iy + 1] - d.lat[iy]);
  double value = 0;
  for (size_t dy = 0; dy < 2; ++dy)
    for (size_t dx = 0; dx < 2; ++dx) {
      double w = (dx ? wx : 1 - wx) * (dy ? wy : 1 - wy);
      if (w <= 1e-14)
        continue;
      float v = d.fields[field]
                        [(z * d.lat.size() + iy + dy) * d.lon.size() + ix + dx];
      if (!std::isfinite(v))
        return std::numeric_limits<double>::quiet_NaN();
      value += w * v;
    }
  return value;
}
// 拒绝非有限坐标或数据覆盖范围之外的位置。
void checkPoint(const OceanDataset &d, double x, double y) {
  if (!std::isfinite(x) || !std::isfinite(y))
    throw std::invalid_argument("coordinates must be finite");
  if (x < d.lon.front() || x > d.lon.back() || y < d.lat.front() ||
      y > d.lat.back())
    throw OceanDataError(422, "Point exceeds installed ocean coverage");
}
} // namespace
// 在经纬度和深度上插值指定海洋场。
double OceanEnvironment::sample(OceanField field, int period, double x,
                                double y, double z) const {
  auto d = load(period);
  checkPoint(*d, x, y);
  auto f = static_cast<size_t>(field);
  if (f >= 4)
    throw std::invalid_argument("Invalid ocean field");
  if (!std::isfinite(z) || z < d->depth.front() || z > d->depth.back())
    throw OceanDataError(422, "Depth exceeds installed ocean coverage");
  size_t i = interval(d->depth, z);
  double w = (z - d->depth[i]) / (d->depth[i + 1] - d->depth[i]);
  if (w <= 1e-14)
    return horizontal(*d, f, i, x, y);
  if (w >= 1 - 1e-14)
    return horizontal(*d, f, i + 1, x, y);
  double a = horizontal(*d, f, i, x, y), b = horizontal(*d, f, i + 1, x, y);
  return (1 - w) * a + w * b;
}
// 提取源点连续有效深度层的声速剖面。
SoundSpeedProfile OceanEnvironment::soundSpeedProfile(int period, double x,
                                                      double y) const {
  auto d = load(period);
  checkPoint(*d, x, y);
  SoundSpeedProfile out;
  out.period = period;
  out.source = "NOAA WOA23 1991-2020 climatology; horizontally layered "
               "source-point profile";
  for (size_t z = 0; z < d->depth.size(); ++z) {
    double c = horizontal(*d, 3, z, x, y);
    if (!std::isfinite(c))
      break; // Never bridge a missing layer or extend below bathymetric
             // coverage.
    if (c <= 0)
      throw OceanDataError(422, "Nonpositive sound speed");
    out.depths.push_back(d->depth[z]);
    out.speeds.push_back(c);
  }
  if (out.depths.size() < 2)
    throw OceanDataError(422, "No contiguous sound-speed profile at source");
  return out;
}
