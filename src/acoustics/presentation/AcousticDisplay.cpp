#include "AcousticDisplay.h"
#include <algorithm>
#include <cstring>
#include <limits>
#include <stdexcept>
namespace {
// 按协议顺序写入 32 位整数。
void put32(std::vector<uint8_t> &b, uint32_t v) {
  for (int i = 0; i < 4; ++i)
    b.push_back(uint8_t(v >> (8 * i)));
}
// 按协议顺序写入单精度浮点位型。
void putFloat(std::vector<uint8_t> &b, float v) {
  static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559);
  uint32_t bits;
  std::memcpy(&bits, &v, 4);
  put32(b, bits);
}
} // namespace
std::vector<uint8_t>
AcousticDisplay::packLegacy(const AcousticResult &result,
                            const AcousticDisplayOptions &opt,
                            const RayOptions &control) {
  checkComputation(control);
  const auto &q = result.request;
  q.validate();
  size_t count = size_t(q.depthCount) * q.rangeCount * q.azimuthCount;
  if (result.rayDensity.size() != count || result.valid.size() != count ||
      !std::isfinite(opt.minDb) || !std::isfinite(opt.maxDb) ||
      opt.minDb >= opt.maxDb || opt.blurRadius < 0 || opt.blurRadius > 16 ||
      !std::isfinite(opt.sigma) || opt.sigma <= 0)
    throw std::invalid_argument("Invalid display data or options");
  auto grid = result.rayDensity;
  for (float v : grid)
    if (!std::isfinite(v) || v < 0)
      throw std::invalid_argument(
          "Display density must be finite and nonnegative");
  if (opt.blurRadius) {
    std::vector<float> kernel(2 * opt.blurRadius + 1), temp(count, 0);
    for (int k = -opt.blurRadius; k <= opt.blurRadius; ++k)
      kernel[k + opt.blurRadius] =
          std::exp(-double(k * k) / (2 * opt.sigma * opt.sigma));
    auto blur = [&](const std::vector<float> &in, std::vector<float> &out,
                    bool horizontal) {
      for (int a = 0; a < q.azimuthCount; ++a)
        for (int z = 0; z < q.depthCount; ++z)
          for (int r = 0; r < q.rangeCount; ++r) {
            size_t i = (size_t(a) * q.depthCount + z) * q.rangeCount + r;
            if (r == 0)
              checkComputation(control);
            out[i] = 0;
            if (!result.valid[i])
              continue;
            double sum = 0, weight = 0;
            for (int k = -opt.blurRadius; k <= opt.blurRadius; ++k) {
              int x = r + (horizontal ? k : 0), y = z + (horizontal ? 0 : k);
              if (x < 0 || x >= q.rangeCount || y < 0 || y >= q.depthCount)
                continue;
              size_t j = (size_t(a) * q.depthCount + y) * q.rangeCount + x;
              if (result.valid[j]) {
                double w = kernel[k + opt.blurRadius];
                sum += in[j] * w;
                weight += w;
              }
            }
            out[i] = weight ? float(sum / weight) : 0;
          }
    };
    blur(grid, temp, true);
    blur(temp, grid, false);
  }
  float peak = 0;
  for (size_t i = 0; i < count; ++i)
    if (result.valid[i])
      peak = std::max(peak, grid[i]);
  std::vector<uint8_t> out;
  out.reserve(20 + count);
  put32(out, uint32_t(q.depthCount));
  put32(out, uint32_t(q.rangeCount));
  put32(out, uint32_t(q.maxDepth));
  putFloat(out, opt.minDb);
  putFloat(out, opt.maxDb);
  for (size_t i = 0; i < count; ++i) {
    if (i % 65536 == 0)
      checkComputation(control);
    uint8_t pixel = 0;
    if (result.valid[i] && grid[i] > 0 && peak > 0) {
      double db = opt.maxDb + 10 * std::log10(double(grid[i]) / peak);
      double t = std::clamp((db - opt.minDb) / (opt.maxDb - opt.minDb), 0., 1.);
      pixel = uint8_t(15 + std::lround(t * 240));
    }
    out.push_back(pixel);
  }
  return out;
}
