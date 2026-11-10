# 仿真推演引擎首期

首期内核为 C++17 `SimulationCore` 库，独立于 HTTP 请求周期。已有 `OceanEnvironment` 与 `AcousticModel` 通过适配器接入，原有两个服务入口和接口保留。

## 运行

```sh
cmake -S . -B build-debug -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON
cmake --build build-debug -j4
./build-debug/SimulationRunner scenarios/first_phase.json
ctest --test-dir build-debug --output-on-failure
```

`SimulationRunner` 读取 JSON 想定，使用项目现有的 WOA23 NetCDF 和地形数据运行，向标准输出写入 `仿真微秒,事件序号,事件类型,实体 ID` 事件日志及最终状态。可用 `OCEAN_DATA_DIR` 和 `TERRAIN_DATA_FILE` 选择数据版本。想定中的 `date` 是 WOA23 气候态时段，不是实时资料；`durationUs`、`firstUs`、`intervalUs`、`atUs` 单位均为微秒，距离、速度分别为米、米/秒。示例想定见 [first_phase.json](scenarios/first_phase.json)。

## 核心契约

- **时间与调度**：使用整数微秒；事件按时间、优先级、单调序号稳定排序。正常执行时同一时刻由 `step()` 处理完毕；协作中断会保留已完成事件前缀并回滚当前事件，恢复后继续处理同一时刻的剩余事件。`runUntil()` 可按目标时刻推进。周期任务可有不同更新间隔，暂停时不会推进。
- **实体与状态**：实体按 ID 管理；基础位置、速度、状态、组件扩展数据、黑板、行为树游标和观测数据分开存放。模型读取当前事件之前的不可变世界状态，通过 `Commands` 申请修改和后续事件；内核按确定顺序提交。
- **行为**：提供 Sequence、Selector、Action 节点和 Success/Failure/Running 结果，游标按实体保存；分层状态机按完整状态优先、随后父状态查找转换。
- **专业模型**：`MotionModel` 负责位置更新；`OceanObservationModel` 将声速写入观测；`AcousticObservationModel` 调用现有原始声学求解并写入**未标定**的射线密度诊断值。行为规则只读取观测，不读取环境真实场。
- **复现**：种子驱动随机流；检查点包含时间、实体、事件队列、周期任务、随机状态及日志位置。`restore()` 后可重放并比较事件序列与状态；事件失败时回滚本次事件的时钟、状态和随机流。事件日志只记录已处理事件，可分段输出并释放。

程序化集成可使用 [SimulationCore.h](src/simulation/core/SimulationCore.h)、[SimulationBehavior.h](src/simulation/core/SimulationBehavior.h)、[SimulationModels.h](src/simulation/adapters/SimulationModels.h)。自定义专业模型只需实现 `Model::handle` 并按事件类型注册；行为节点可自行组合。模型实例在检查点重放期间应保持配置不变，并将运行中状态写入实体，避免隐藏的不可复现状态。

## 验收与当前边界

`SimulationTests` 使用独立生成的 NetCDF/GeoTIFF 环境，验证同一时刻事件次序、多速率更新、行为触发状态转换、海洋和声学模型接入、实体隔离、暂停、检查点恢复后重放，以及非法状态转换的回滚。`SimulationRunner` 使用真实安装资料运行示例想定。

首期先实现了进程内检查点；第二阶段的跨进程文件恢复见下节。运动适配器是局部地理坐标近似，仅作为内核接口验证；水声结果仍是未标定诊断量，不能直接作为传播损失或通信链路指标。分布式协同、完整想定编辑器与物理模型外部认证属于后续建设范围。

## 第二阶段：跨进程恢复与声明式行为

想定现在要求 `schemaVersion: 1`。`stateTransitions` 定义状态转换，`behaviors[].tree` 定义行为树。节点支持 `sequence`、`selector`、`observation_present`、`mode_equals`、`emit_event`；组合节点必须有唯一 `id` 和非空 `children`。运行器不再写死示例行为。示例格式见 [first_phase.json](scenarios/first_phase.json)。

```sh
./build-debug/SimulationRunner scenarios/first_phase.json \
  --checkpoint /tmp/run.chk --until-us 1000000 --checkpoint-every-us 500000
./build-debug/SimulationRunner scenarios/first_phase.json \
  --resume /tmp/run.chk --checkpoint /tmp/run.chk --until-us 2000000
```

检查点采用版本化二进制格式，含完整实体、行为游标、待处理事件、周期任务、随机流、仿真时间和全局事件计数。写入时先创建同目录临时文件，再原子改名；读取时检查格式、长度、校验值及想定身份。身份由想定内容、模型版本标识及专业数据文件路径、大小和修改时间构成。恢复时仍须由同一想定重新注册模型；模型若持有可变运行状态，必须把状态写入实体或扩展检查点契约。

`SimulationRunner` 分段推进并输出后释放事件记录。事件记录仅保存事件，不再复制每次提交后的整个世界状态；全局事件计数仍持续累加。标准输出在恢复后只包含本次进程执行的新事件。若要留存完整事件流，应将各次运行的输出写入外部日志系统。

当前身份校验依赖数据文件的路径、大小和修改时间，不能检测保留这些属性的内容替换；正式归档应增加内容摘要或不可变数据版本标识。HTTP 推演任务服务见 [SIMULATION_TASKS.md](SIMULATION_TASKS.md)。物理模型的误差基准和长期性能基准仍需继续建设。

后续增加的阵营视图、接触记录和跨实体资源裁决见 [SIMULATION_MULTI_SIDE.md](SIMULATION_MULTI_SIDE.md)。
