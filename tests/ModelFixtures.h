#pragma once
#include <gdal_priv.h>
#include <limits>
#include <netcdf.h>
#include <ogr_spatialref.h>
// 检查 NetCDF 调用结果并报告失败。
inline void nc(int code) {
  if (code != NC_NOERR)
    throw std::runtime_error(nc_strerror(code));
}
// 写入可控声速的最小海洋数据文件供模型测试。
inline void oceanFixture(const fs::path &path, double speed) {
  int id;
  nc(nc_create(path.c_str(), NC_CLOBBER | NC_NETCDF4, &id));
  int dims[3], vars[3];
  const char *axes[] = {"depth", "lat", "lon"};
  for (int i = 0; i < 3; ++i) {
    nc(nc_def_dim(id, axes[i], i == 0 ? 3 : 2, &dims[i]));
    nc(nc_def_var(id, axes[i], NC_DOUBLE, 1, &dims[i], &vars[i]));
  }
  const char *names[] = {"temperature", "salinity", "density", "sound_speed"};
  int fields[4];
  float fill = -9999;
  for (int f = 0; f < 4; ++f) {
    nc(nc_def_var(id, names[f], NC_FLOAT, 3, dims, &fields[f]));
    nc(nc_put_att_float(id, fields[f], "_FillValue", NC_FLOAT, 1, &fill));
  }
  nc(nc_enddef(id));
  double depth[] = {0, 100, 500}, axis[] = {0, 1};
  nc(nc_put_var_double(id, vars[0], depth));
  for (int i = 1; i < 3; ++i)
    nc(nc_put_var_double(id, vars[i], axis));
  for (int f = 0; f < 4; ++f) {
    float data[12];
    for (int z = 0; z < 3; ++z)
      for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 2; ++x)
          data[(z * 2 + y) * 2 + x] =
              f == 3 ? speed : float(depth[z] + 2 * y + 3 * x);
    nc(nc_put_var_float(id, fields[f], data));
  }
  nc(nc_close(id));
}
// 写入平坦海底或全缺测地形，供声学模型测试复用。
inline void terrainFixture(const fs::path &path, bool missing = false,
                           bool nanSentinel = false) {
  GDALAllRegister();
  auto ds = GetGDALDriverManager()->GetDriverByName("GTiff")->Create(
      path.c_str(), 4, 4, 1, nanSentinel ? GDT_Float32 : GDT_Int16, nullptr);
  require(ds, "Create terrain fixture");
  double gt[] = {0, 0.25, 0, 1, 0, -0.25};
  ds->SetGeoTransform(gt);
  OGRSpatialReference srs;
  srs.SetWellKnownGeogCS("WGS84");
  ds->SetSpatialRef(&srs);
  short data[16];
  for (auto &v : data)
    v = missing ? -9999 : -400;
  auto band = ds->GetRasterBand(1);
  band->SetNoDataValue(nanSentinel ? std::numeric_limits<double>::quiet_NaN()
                                   : -9999);
  require(band->RasterIO(GF_Write, 0, 0, 4, 4, data, 4, 4, GDT_Int16, 0, 0) ==
              CE_None,
          "Write fixture");
  GDALClose(ds);
}
