# 专业模型层接口与验证

本次将海洋环境、地形与声学模型作为独立可调用的库组织；它们不包含仿真时钟、行为树或状态机。调用方负责提供仿真时刻对应的环境时段，管理任务及消费计算结果。

## 模块边界

| CMake 目标 | 职责 | 主要入口 |
| --- | --- | --- |
| `OceanEnvironment` | 原生 NetCDF 数据缓存、点采样、声速剖面 | `OceanEnvironment.h` |
| `AcousticModels` | 地形采样、声速剖面、射线积分、原始网格 | `AcousticModel.h` |
| `AcousticPresentation` | 原始结果的显示转换和旧接口兼容门面 | `AcousticDisplay.h`、`AcousticMapper.h` |
| `HttpCommon` | 共用 HTTP 服务配置与请求处理 | `HttpServerConfig.h`、`HttpRequestSupport.h` |
| `OceanData`（别名 `OceanHttp`） | 海洋 HTTP 协议适配 | `OceanRoutes.h` |
| `AcousticHttp` | 声学及地形 HTTP 适配、参数校验与请求准入 | `AcousticRoutes.h` |

`OceanEnvironment` 与 `AcousticModels` 可以脱离 HTTP 服务器直接链接使用。`AcousticMapper` 属于 `AcousticPresentation`，保留为旧调用方式的兼容门面；新集成应直接保留 `AcousticResult`。

```cpp
OceanEnvironment ocean; // 可在构造时指定数据目录
TerrainReader terrain("/data/ocean_terrain.tif");
AcousticRequest request;
request.longitude = 120;
request.latitude = 18;
request.period = OceanEnvironment::periodForDate("01");
request.maxRange = 10000; // 米
request.maxDepth = 2000; // 米：原始结果覆盖盒子，可大于资料深度
// C++ 调用可设为 0，让模型从本次读取的地形剖面确定显示深度。
request.sourceDepth = 200;
request.control.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
AcousticResult result = AcousticModel().solve(request, ocean, terrain);
// result.rayDensity、valid、profileDepths/profileSpeeds、终止计数用于模型集成。
auto texture = AcousticDisplay::packLegacy(result); // 只在显示出口调用
```

## 环境、坐标与缺测语义

- 经纬度单位为度，深度和距离为米，深度向下为正，频率为 Hz。
- `OceanEnvironment::sample` 提供温度、盐度、密度、声速的水平双线性及垂向线性插值。参与插值的有效权重中有缺测则返回 NaN；覆盖范围外报错。
- `soundSpeedProfile` 提取指定位置和时段从表层开始连续有效的声速剖面，遇到缺测立即截断，不跨缺测层连接。至少需要两个有效深度层。
- 日期仍选择 WOA23 1991–2020 气候态月份，不表示对应日期的实时环境。
- 当前声学模型采用**声源位置的水平分层声速剖面**，各方位共享该剖面；不是三维非均匀声速求解器。
- 射线越出声速资料深度覆盖时终止，并计入 `coverageTerminations`；不向深层常值外推。低于剖面范围和海底以下的网格标为无效。
- 地形模型只接受 WGS84、北向上的地理栅格，沿球面大圆计算采样位置。地形越界、NoData 或读取失败均报错，不替换成深海。
- 真实地形仍按 50 米间距构造分段线性剖面，不能恢复源栅格未解析的地形细节；射线步进会在剖面折点处拆步。
- 环境实例缓存不可变数据；跨实例的本库 NetCDF 调用串行化。同一个地形实例的 GDAL 读取受互斥保护。数据集应在一次推演期间保持不变；替换资料后创建新环境实例。

## 数值与物理含义

求解器修正了 RK4 第四阶段的步长，并输出累计路径长度、传播时间及终止原因。海面采用理想镜面反射；海底按分段线性坡度的局部法向反射，保持反射前后的慢度模长。`bottomEnergyRetention` 是显式的每次海底反射能量保留系数，默认 1（理想无损），不是经验沙底参数。

原始网格 `rayDensity` 是**未标定的非相干射线能量驻留密度**，量纲 `m^-1`：各发射射线等权，按每个路径段的弧长和沿累计路径计算的吸收加权，再除以网格单元面积。以此避免原来“每个轨迹点加一次”导致结果直接随积分步长缩放。每个方位独立处理，不代表三维体能量密度；默认发射角区间为 -30°～30°。

该量不包含经过验证的射线管幅度、复声压相位、相干干涉、海面粗糙散射或海底介质声学模型；**不是绝对 SPL，也不是经过标定的传播损失 TL**。不能直接代入声呐方程或通信误码模型。达到覆盖、路径长度或回转限制的射线可能使结果不完整，调用方必须检查终止计数；`valid` 仅表示环境覆盖有效，不代表射线结果已经数值收敛。

`AcousticDisplay` 才执行平滑、峰值相对 dB 映射和 Uint8 量化。显示 dB 的峰值由 `maxDb` 指定，默认 120；各场景的相同像素不代表相同绝对声学量。平滑保留环境有效掩码，不向海底以下扩散；不会修改原始结果。

## HTTP 接口

旧 `POST /api/compute` 保留 20 字节头加 Uint8 纹理布局，新 `POST /api/acoustic/solve` 返回原始结果。两者接受查询参数或 `application/x-www-form-urlencoded`，JSON 请求明确返回 400。

| 参数 | 单位 / 默认 / 限制 |
| --- | --- |
| `lng` / `lat` | 默认 120 / 18；经度 [-180,180]，纬度 (-85,85) |
| `maxRange` | **HTTP 单位为千米**；默认 10，最大 100；C++ 接口为米 |
| `sourceDepth` | 米，默认 200；不得位于海底以下，不再自动改变声源深度 |
| `frequency` | Hz，默认 1000，支持 [100,100000] |
| `date` | 默认 annual；支持原有月份/日期格式 |
| `maxDepth` | 米，(0,11000]；省略则从本次求解已读取的方位地形剖面推定显示范围 |
| `depthCount` / `rangeCount` / `azimuthCount` | 默认 251 / 1001 / 18；范围 [2,512] / [2,2048] / [1,72] |
| `raysPerAzimuth` | 默认 360，范围 [2,4096] |
| `rayStep` | 米，默认 10，范围 [1,50] |
| `minLaunchAngle` / `maxLaunchAngle` | 度，默认 -30 / 30，均严格位于 (-89,89)，最小值不大于最大值 |
| `bottomEnergyRetention` | [0,1]，默认 1 |
| `timeoutSeconds` | 默认 30，范围 [0.001,120] |

额外限制：HTTP 请求体最多 64 KiB；最多 16M 网格单元；工作量估计最多 50M 射线步；每个请求最多 4 个计算工作线程；声学/地形重请求共享 2 个准入名额。求解器支持步数、累计路径、取消与期限控制，所有工作线程完成或退出后才返回。客户端断开连接会触发协作取消。期限是协作检查，不能中断正在执行的单次 GDAL/NetCDF 调用。

声学响应头包括 `X-Acoustic-Quantity`、`X-Acoustic-Unit`、`X-Acoustic-Scale`、`X-Acoustic-Period` 及两类终止计数。旧纹理头、形状保持兼容，**计算值、环境来源、默认距离和边界错误处理已变化**：旧 SSP 文件不再是服务器声学请求的环境来源；无效源深度不再静默调整；缺测环境不再伪装成有效水深。

错误状态：400 参数/预算配置错误，404 所需时段未安装，422 环境覆盖不足、地形缺测或运行步数限制，499 客户端取消，503 准入已满，504 协作计算超时，500 文件损坏或内部计算错误。

### 原始结果二进制格式 v1

全部数值为小端：

```text
ASCII[4]       "ASR1"
Uint32         JSON 元数据的 UTF-8 字节数 M
UTF8[M]        JSON 元数据
Float32[N]     rayDensity
Uint8[N]       valid：0 无效，1 有效
```

`N = azimuthCount * depthCount * rangeCount`，距离索引最快，其次深度、方位。距离和深度均包含两个端点，方位为 `360*i/azimuthCount` 度，0° 正北、顺时针递增。

元数据包含网格形状、物理范围、声源、频率、时段、实际声速剖面、模型输出含义、发射角区间、积分步长、反射参数及终止计数。`valid=0` 时密度存储为 0，消费者必须同时读取掩码。

```sh
curl -X POST 'http://127.0.0.1:8080/api/acoustic/solve' \
  --data-urlencode 'lng=120' --data-urlencode 'lat=18' \
  --data-urlencode 'maxRange=1' --data-urlencode 'sourceDepth=100' \
  --data-urlencode 'date=01' --output acoustic.asr
```

可用 `OCEAN_DATA_DIR` 和 `TERRAIN_DATA_FILE` 配置数据位置；默认路径由 CMake 固定到项目数据目录，不依赖启动工作目录。完整服务器支持 `--port PORT`，默认仅监听 `127.0.0.1`。浏览器跨域默认允许 `http://localhost:8082`；如需其他可信前端来源，可设置 `ACOUSTIC_ALLOWED_ORIGIN`。服务未实现远程鉴权，部署为远程服务前须另行设计访问控制。

## 验证与适用边界

```sh
cmake -S . -B build-debug -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON
cmake --build build-debug -j4
ctest --test-dir build-debug --output-on-failure
# Release 同样需要验证：将以上 build-debug 改为 build-release，Debug 改为 Release。
```

| 测试 | 独立参考 / 验证内容 |
| --- | --- |
| `OceanNativeTests` | 现有 13 时段×4 类型、实际 NetCDF 格点值、协议、缺测、参数和并发 |
| `ModelTests` | 等声速直线路径与传播时间、慢度不变量、平面/斜坡反射解析角度、线性声速剖面解析解及四阶收敛 |
| `ModelTests` | 水平射线的网格积分与解析吸收路径积分一致；改变步长不改变累计量尺度 |
| `ModelTests` | 地形部分越界裁剪回归、缺测拒绝、多线程读取、声速覆盖终止、期限/取消/步数控制 |
| `ModelTests` | 环境三线性插值、月份来源、重复求解确定性、原始结果不受显示处理修改、海底掩码 |
| `ModelValidationTests` | 固定合成场景的 13 项数值门槛、JSON 报告契约及重复运行一致性 |
| `AcousticHttpTests` | 新原始格式、元数据与掩码、旧纹理、月份切换、错误状态、CORS 与共享环境路由 |

这些验证建立了实现正确性的基线，不等同于对复杂海洋声场的物理认证。独立的数值验证程序、固定场景、阈值和 JSON 报告见 [MODEL_VALIDATION.md](MODEL_VALIDATION.md)。后续需要选定适用频段、环境和误差指标，与独立传播模型及实测数据比较，再决定是否发布可供传感器/通信模型使用的 TL、到达结构等物理产品。
