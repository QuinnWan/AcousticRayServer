# 代码目录与模块边界

`src` 按职责划分，头文件保留在所属模块旁。CMake 通过各目标的 `PUBLIC` 头文件路径暴露必要接口，不再把整个 `src` 加入搜索路径。

| 目录 | CMake 目标 | 职责 |
| --- | --- | --- |
| `src/environment` | `OceanEnvironment` | WOA23 NetCDF 环境资料读取、缓存和采样 |
| `src/acoustics/model` | `AcousticModels` | 地形、声速剖面、射线追踪和原始声学结果 |
| `src/acoustics/presentation` | `AcousticPresentation` | 显示纹理打包和旧调用兼容门面 |
| `src/simulation/core` | `SimulationCore` | 仿真时钟、事件、实体、行为树、状态机和检查点格式 |
| `src/simulation/adapters` | `SimulationAdapters` | 海洋与声学模型的推演适配器 |
| `src/simulation/scenario` | `SimulationScenario` | 想定解析、行为树构建、模型装配与输入身份 |
| `src/simulation/tasks` | `SimulationTasks` | 推演任务状态、后台执行、检查点与事件日志 |
| `src/http/common` | `HttpCommon` | HTTP 服务配置、请求校验和共用响应工具 |
| `src/http/routes` | `OceanData`（别名 `OceanHttp`）、`AcousticHttp`、`SimulationHttp` | 对外 HTTP 路由及协议适配 |
| `src/apps` | 三个可执行程序 | 服务与命令行入口 |
| `third_party/httplib` | 由 `HttpCommon` 暴露 | 第三方 cpp-httplib 头文件 |

依赖从入口指向业务适配器，再指向内核或专业模型。`SimulationCore` 不链接 GDAL、NetCDF 或声学模型；这些依赖只由 `SimulationAdapters` 和 `SimulationScenario` 持有。`OceanData` 目标名和 `libOceanData` 构建产物保留，新增 `OceanHttp` 别名用于表达路由职责。

`src/apps/SimulationRunner.cpp` 只处理命令行参数、推演推进和结果输出。想定加载及模型装配位于 `src/simulation/scenario/ScenarioLoader.cpp`。`SimulationTaskManager` 复用相同的想定加载与内核，将每个任务持久化并通过 `SimulationHttp` 暴露控制接口。Python 海洋服务仍位于 `ocean/service.py`，与 C++ 目录独立。

新增专业模型时，把求解代码放在对应模型目录，并在 `src/simulation/adapters` 增加面向事件和观测的适配器。新增 HTTP 接口时，在 `src/http/routes` 注册路由，复用 `HttpCommon`。
