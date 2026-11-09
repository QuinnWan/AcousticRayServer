#include "TerrainReader.h"
#include <algorithm>
#include <cmath>
#include <gdal_priv.h>
#include <limits>
#include <memory>
#include <ogr_spatialref.h>
#include <stdexcept>
namespace {
// 拒绝非有限地形查询参数。
void finite(double v) {
  if (!std::isfinite(v))
    throw std::invalid_argument("Terrain coordinates must be finite");
}
// 按协议顺序写入 16 位整数。
void put16(std::vector<uint8_t> &out, uint16_t v) {
  out.push_back(uint8_t(v));
  out.push_back(uint8_t(v >> 8));
}
} // namespace
TerrainReader::TerrainReader(const std::string &filepath)
    : m_filepath(filepath) {
  static std::once_flag flag;
  std::call_once(flag, [] { GDALAllRegister(); });
  std::unique_ptr<GDALDataset, decltype(&GDALClose)> ds(
      static_cast<GDALDataset *>(GDALOpen(filepath.c_str(), GA_ReadOnly)),
      GDALClose);
  if (!ds)
    throw std::runtime_error("Cannot open terrain: " + filepath);
  if (ds->GetRasterCount() < 1 || ds->GetGeoTransform(m_gt) != CE_None ||
      !GDALInvGeoTransform(m_gt, m_inv_gt))
    throw std::runtime_error("Invalid terrain georeferencing");
  if (m_gt[1] <= 0 || m_gt[5] >= 0 || m_gt[2] != 0 || m_gt[4] != 0)
    throw std::runtime_error("Terrain must be a north-up geographic raster");
  const auto *srs = ds->GetSpatialRef();
  OGRSpatialReference wgs;
  wgs.SetWellKnownGeogCS("WGS84");
  if (!srs || !srs->IsGeographic() || !srs->IsSameGeogCS(&wgs))
    throw std::runtime_error(
        "Terrain CRS must be WGS84 geographic coordinates");
  m_poDataset = ds.release();
}
// 释放 GDAL 地形数据句柄。
TerrainReader::~TerrainReader() {
  if (m_poDataset)
    GDALClose(m_poDataset);
}
std::vector<uint8_t> TerrainReader::getTerrainBinary(double xmin, double xmax,
                                                     double ymin, double ymax) {
  for (double v : {xmin, xmax, ymin, ymax})
    finite(v);
  if (xmin >= xmax || ymin >= ymax)
    throw std::invalid_argument(
        "Terrain bbox minimum must be smaller than maximum");
  std::lock_guard<std::mutex> lock(m_mutex);
  int width = m_poDataset->GetRasterXSize(),
      height = m_poDataset->GetRasterYSize();
  // Clamp in floating point before conversion, including arbitrarily large
  // finite inputs.
  int x0 = int(
      std::clamp(std::floor((xmin - m_gt[0]) / m_gt[1]), 0., double(width)));
  int x1 =
      int(std::clamp(std::ceil((xmax - m_gt[0]) / m_gt[1]), 0., double(width)));
  int y0 = int(
      std::clamp(std::floor((ymax - m_gt[3]) / m_gt[5]), 0., double(height)));
  int y1 = int(
      std::clamp(std::ceil((ymin - m_gt[3]) / m_gt[5]), 0., double(height)));
  int nx = x1 - x0, ny = y1 - y0;
  if (nx <= 0 || ny <= 0)
    throw std::out_of_range("Terrain bbox outside coverage");
  if (nx > 65535 || ny > 65535 || size_t(nx) * ny > 16777216)
    throw std::length_error("Terrain window exceeds 16M cells");
  std::vector<int16_t> values(size_t(nx) * ny);
  auto band = m_poDataset->GetRasterBand(1);
  int has;
  double nodata = band->GetNoDataValue(&has);
  if (band->RasterIO(GF_Read, x0, y0, nx, ny, values.data(), nx, ny, GDT_Int16,
                     0, 0) != CE_None)
    throw std::runtime_error("Terrain window read failed");
  std::vector<uint8_t> out;
  out.reserve(4 + values.size() * 2);
  put16(out, uint16_t(nx));
  put16(out, uint16_t(ny));
  for (int y = ny - 1; y >= 0; --y)
    for (int x = 0; x < nx; ++x) {
      auto v = values[size_t(y) * nx + x];
      put16(out, uint16_t(has && v == nodata ? 0 : v));
    }
  return out;
}
std::vector<double>
// 沿方位角从地形栅格采样海底距离剖面。
TerrainReader::extractProfile(double lng, double lat, double azimuth,
                              const std::vector<double> &ranges) {
  for (double v : {lng, lat, azimuth})
    finite(v);
  if (lng < -180 || lng > 180 || lat <= -85 || lat >= 85)
    throw std::invalid_argument(
        "Terrain profile requires longitude [-180,180], latitude (-85,85)");
  if (ranges.empty() || ranges.size() > 20001)
    throw std::invalid_argument("Invalid terrain profile sample count");
  for (size_t i = 0; i < ranges.size(); ++i)
    if (!std::isfinite(ranges[i]) || ranges[i] < 0 || ranges[i] > 100000 ||
        (i && ranges[i] <= ranges[i - 1]))
      throw std::invalid_argument(
          "Terrain ranges must ascend within [0,100000] metres");
  std::lock_guard<std::mutex> lock(m_mutex);
  auto band = m_poDataset->GetRasterBand(1);
  int has;
  double nodata = band->GetNoDataValue(&has);
  std::vector<double> depths;
  depths.reserve(ranges.size());
  // Spherical direct geodesic; no division by cos(latitude) and no flat-earth
  // drift.
  constexpr double rad = 3.14159265358979323846 / 180., earth = 6371008.8;
  for (double range : ranges) {
    double d = range / earth, b = azimuth * rad, p = lat * rad;
    double py = std::asin(std::sin(p) * std::cos(d) +
                          std::cos(p) * std::sin(d) * std::cos(b));
    double px =
        lng * rad + std::atan2(std::sin(b) * std::sin(d) * std::cos(p),
                               std::cos(d) - std::sin(p) * std::sin(py));
    double x = std::remainder(px / rad, 360.), y = py / rad;
    double ix = std::floor(m_inv_gt[0] + m_inv_gt[1] * x + m_inv_gt[2] * y),
           iy = std::floor(m_inv_gt[3] + m_inv_gt[4] * x + m_inv_gt[5] * y);
    if (ix < 0 || iy < 0 || ix >= m_poDataset->GetRasterXSize() ||
        iy >= m_poDataset->GetRasterYSize())
      throw std::out_of_range("Terrain profile exceeds data coverage");
    double v;
    if (band->RasterIO(GF_Read, int(ix), int(iy), 1, 1, &v, 1, 1, GDT_Float64,
                       0, 0) != CE_None)
      throw std::runtime_error("Terrain point read failed");
    if (!std::isfinite(v) || (has && v == nodata))
      throw std::out_of_range("Terrain profile contains missing data");
    depths.push_back(std::max(0., -v));
  }
  return depths;
}
// 统计指定半径范围内的最大有效水深。
double TerrainReader::getMaxDepthArea(double lng, double lat, double radius) {
  finite(radius);
  if (radius <= 0 || radius > 100000)
    throw std::invalid_argument("Radius must be in (0,100000] metres");
  std::vector<double> ranges{0};
  for (double r = 200; r < radius; r += 200)
    ranges.push_back(r);
  ranges.push_back(radius);
  double maximum = 0;
  for (int a = 0; a < 18; ++a) {
    auto depths = extractProfile(lng, lat, a * 20., ranges);
    maximum =
        std::max(maximum, *std::max_element(depths.begin(), depths.end()));
  }
  if (maximum <= 0)
    throw std::out_of_range("No water in terrain region");
  return maximum;
}
