# 原生 C++ 海洋数据服务

仿真推演内核首期及示例想定见 [SIMULATION_FIRST_PHASE.md](SIMULATION_FIRST_PHASE.md)。

推演任务的 HTTP 创建、控制与重启恢复见 [SIMULATION_TASKS.md](SIMULATION_TASKS.md)。

专业模型层已拆分为可直接调用的环境/声学库，原始声学结果与显示纹理分别输出。接口、兼容性变化及模型验证见 [MODEL_INTEGRATION.md](MODEL_INTEGRATION.md)。

源码目录与 CMake 模块边界见 [ARCHITECTURE.md](ARCHITECTURE.md)。

海洋接口已全部迁到 C++，与声学/地形服务在同一个进程中运行。无需 Python worker、8081端口、netCDF4/NumPy Python 包或单独启动数据服务。

## 构建与运行

依赖为 C++17、Threads、GDAL 和原生 NetCDF-C（支持 NetCDF4/HDF5）。当前 Mac 使用 Miniforge 的 `geo` 环境提供原生头文件和动态库，运行的是 C++ 程序，不会启动 Python。

```sh
# 首次配置依赖（当前机器已安装）
conda install -n geo -c conda-forge --override-channels libnetcdf

cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DBUILD_ACOUSTIC_SERVER=ON
cmake --build build -j8
cd build
./AcousticRayServer
```

VS Code 左侧选择 `AcousticRayServer (Debug)` 后按 F5，会自动构建、调试完整 C++ 服务，不需要另开 worker。

只运行海洋接口：

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DBUILD_ACOUSTIC_SERVER=OFF
cmake --build build -j8
./build/OceanDataServer
# 或 sh scripts/run_ocean.sh
# 测试用其他端口：./build/OceanDataServer --port 8090
```

`OceanDataServer` 和完整服务默认都监听 127.0.0.1:8080。不要同时启动两个占用 8080 端口的服务。

默认数据目录由 CMake 固定为项目的 `data/woa23`，不依赖海洋接口的运行目录。部署时可用 `OCEAN_DATA_DIR=/path/to/woa23` 覆盖。完整服务的地形默认路径也由 CMake 固定，可用 `TERRAIN_DATA_FILE=/path/to/terrain.tif` 覆盖。

CMake 保留 `GDAL_DIR`、`CMAKE_PREFIX_PATH`、`NETCDF_INCLUDE_DIR`、`NETCDF_LIBRARY` 配置入口；本机默认发现 `~/miniforge3/envs/geo`。

## 接口（保持前端兼容）

### GET /environ/list

无必需参数，返回前端 sandTable 使用的树形列表：

```json
{"code":200,"data":[{"label":"温度","dim":1,"unit":"℃","derived":false,"source":"NOAA WOA23 1991-2020 climatology; 1 degree grid","children":[{"label":"1月","value":"01","maxDepth":1500.0}]}]}
```

示例只展示一个分类和月份。实际列表包含温度、盐度、密度、声速四类，月份仅列出本地安装的数据文件，1～12月后列出年度 `annual`。`dim=1` 是前端的标量标记，不表示空间维度。无安装数据返回503。

前端 `apiQueryEnvironList({})`、`getAllOceanTypeList` 无需修改。

### GET /environ/ocean/catalog

返回 `{code:200,data:{source,types,dates,bounds,maxDepth,dateMeaning,missingValue}}`。`dates` 列出已安装年度/月份，并附各时段原生最大深度。

### GET /environ/queryArea_v2

| 参数 | 必需 | 含义 |
| --- | --- | --- |
| type | 是 | 温度、盐度、密度、声速 |
| date | 否 | 默认annual；支持1991-2020、01～12、1月～12月、YYYYMM、YYYYMMDD |
| lng_min / lng_max | 是 | 经度范围，必须在安装数据内，min < max |
| lat_min / lat_max | 是 | 纬度范围，必须在安装数据内，min < max |
| lng_count / lat_count | 否 | 水平网格数，默认64，整数2～256 |
| max_depth | 否 | 物理深度盒子，默认该时段原始覆盖深度，(0,11000]米 |

`20261026`选择10月的1991–2020气候态，不是2026年10月26日实测。无效日历日期会报错。超过月度覆盖深度的部分保留缺测，不重复最深层值。

```sh
curl http://127.0.0.1:8080/environ/list
curl --get http://127.0.0.1:8080/environ/queryArea_v2 \
  --data-urlencode 'type=温度' --data-urlencode 'date=1月' \
  --data-urlencode 'lng_min=120' --data-urlencode 'lng_max=122' \
  --data-urlencode 'lat_min=18' --data-urlencode 'lat_max=20' \
  --data-urlencode 'max_depth=2000' --output temperature.bin
```

成功为 `application/octet-stream`，错误返回JSON及对应HTTP状态：400参数错误，404文件不存在/区域全缺测，422超出安装范围，503无安装数据/查询并发已满，500文件损坏或内部读取失败。默认允许 `http://localhost:8082` 跨域访问（可用 `ACOUSTIC_ALLOWED_ORIGIN` 覆盖），保留原有 X-Ocean 响应头。

## 二进制格式和数值处理

保持原 OdRenderer 协议，小端：

```text
Float32[11]: lngMin, lngMax, latMin, latMax, maxV, minV,
             lngCount, latCount, depthCount, maxDepth, zInterpCnt
Float32[2048]: 非均匀深度层纹理坐标 × 40
Uint16[lngCount * latCount * depthCount]: 归一化标量；0为缺测
```

经度最快，随后纬度，最后深度。双线性插值仅在有效权重完整时返回值，不从邻海填充陆地/海底以下缺测；源文件 `_FillValue` 和 `missing_value` 转为缺测。保留非均匀原始深度及一个括界层，以2048项映射表连接物理深度和纹理层中心。min/max各外扩1%（至少0.01）以保留0缺测编码。

文件通过NetCDF-C只读加载并缓存；NetCDF/HDF5调用串行化，缓存数组只读，最多两个区域插值并发，满额返回503。科学计算模块在Release也禁用fast-math，避免破坏NaN缺测判断。

## 数据来源与预处理边界

本机已安装13份 `china_seas_00.nc`～`china_seas_12.nc`：00年度，01～12月度。来源为NOAA WOA23，1991–2020气候平均，1°网格，实际范围105.5°E～135.5°E、0.5°N～42.5°N。年度0～5500米102层；月度0～1500米57层。温度为原位温度，盐度为实用盐度。

密度（原位密度，非密度异常）和声速已在这些文件中按TEOS-10 GSW从温盐派生并保存。C++直接读取已计算的四个字段，既不重新近似计算，也不调用Python或外部服务。更换数据需保持四字段 `temperature/salinity/density/sound_speed` 与 `(depth,lat,lon)` 维度，以及对应的升序坐标。

原 `scripts/prepare_ocean.py` 仍保留为可选的离线资料下载/预处理工具；`ocean/service.py` 和旧Python测试保留作历史数值对照，不属于服务启动/请求链路。运行现有数据不需要这些Python工具。旧 `scripts/run_ocean.py` 仅转到原生启动脚本，不再启动worker。

每份NC对应的JSON manifest保留来源URL、SHA256、有效格点和数值范围。原始温盐子集位于 `data/woa23/raw`。气候态不是实时资料，插值到更密网格不会提高真实空间分辨率。

## 验证

原生C++测试无需Python：

```sh
cmake -S . -B build-debug -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON
cmake --build build-debug -j8
ctest --test-dir build-debug --output-on-failure
```

覆盖实际13时段×4类型、前端树形契约、源格点值还原、二进制格式、非均匀深度映射、缺测插值、超深缺测、稀疏安装目录、日期/参数错误和并发请求。

参考：[NOAA WOA23](https://www.ncei.noaa.gov/access/world-ocean-atlas-2023/)、[NetCDF-C](https://docs.unidata.ucar.edu/netcdf-c/current/)、[GSW密度](https://www.teos-10.org/pubs/gsw/html/gsw_rho.html)、[GSW声速](https://www.teos-10.org/pubs/gsw/html/gsw_sound_speed.html)。
