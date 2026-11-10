# 仿真推演 P1 工程工作流

P1 以 `schemaVersion: 2` 想定为入口。旧版 v1 仍可运行，`SimulationScenarioTool` 可校验和迁移 v1；迁移会改变想定身份，因此旧检查点不能用迁移后的文件继续运行。检查点文件格式为 v7，读取器兼容 v1–v6。

## 可配置能力

| 能力 | JSON v2 字段或接口 | 运行契约 |
| --- | --- | --- |
| 实体类型 | `entityTypes`、实体 `kind` | 组件字段有必填标记、有限上下界；引擎在初始化、事件提交及恢复时校验 |
| 同方关系 | `relationships` | 只允许已存在的同阵营实体，关系在运行中不可改；阵营视图只暴露己方实体 |
| 资源生命周期 | `resourceFlows` | 固定仿真间隔按每秒流率增减，在声明上下界内饱和；与事件事务和检查点一致 |
| 条件事件 | `conditionRules` | 支持模式、资源、己方接触、同方实体模式和 `all`、`any`、`not` 组合；首次满足后只触发一次 |
| 任务编排 | `missionPlans` | 按优先级和 ID 确定顺序；状态请求或交互在选择事务内裁决，拒绝时回退到下一任务；条件变化后可切换 |
| 模型装配 | `modelRequirements`、`ModelRegistry` | 明确事件类型、模型名、版本与周期能力；C++ 调用方可注册自有模型 |
| 空间与环境 | `SimulationGeometry`、`environmentTimeline` | 球面大圆距离与运动可跨日期变更线；时间表切换年均/月度气候态，非实时海况 |
| 批量与分析 | `analysisObjectives`、`SimulationAnalysis` | 多种子实验、分值、事件统计、关键裁决时间线、检查点分叉、任意指定时刻回放 |

## 命令行

```sh
SimulationScenarioTool --validate scenarios/p1_conditions.json
SimulationScenarioTool --migrate-v1 scenarios/first_phase.json --output /tmp/first_phase_v2.json
SimulationAnalysis scenarios/p1_conditions.json --seeds 1,2,3 --output /tmp/batch.json
SimulationAnalysis scenarios/p1_conditions.json --matrix /tmp/matrix.json --output /tmp/matrix-report.json
SimulationAnalysis scenarios/p1_conditions.json --replay-times 0,2,4,6
SimulationAnalysis scenarios/p1_conditions.json --checkpoint /tmp/run.chk --branches /tmp/branches.json
SimulationBenchmark --entities 10000 --steps 10
```

分叉定义是 `{"branches":[{"id":"variant","events":[{"atUs":1,"type":"interaction","entity":"observer","text":"partner","labels":{"rule":"fuel_transfer"},"numbers":{"amount":2}}]}]}`。报告格式有 `reportVersion: 1`，包含每次运行的实体终态、目标评分、事件类别、交互接受/拒绝数，以及最多一万条关键裁决事件；超过上限时 `auditEventsTruncated` 为 `true`。完整事件记录仍由任务事件日志提供。

参数矩阵定义示例：`{"seeds":[1,2],"parameters":[{"path":"/entities/0/resources/fuel","values":[5,10]},{"path":"/events/0/detectionProbability","values":[0.2,0.8]}]}`。`path` 使用 JSON Pointer 指向想定中**已经存在**的对象字段；矩阵最多 8 个维度、1000 个组合且组合与种子的乘积最多 1000 次运行。每组参数都重新加载并校验想定，再执行全部种子试验。

## 验证与适用边界

`ctest` 覆盖 P0 多方隔离和事务回滚，以及 P1 条件组合、任务切换、版本校验、资源饱和、分叉、回放、迁移与恢复。规模基准只测确定性运动事件，不代表接触关联、海洋数据读取或声学求解吞吐量。地理服务采用球面地球模型；环境时间表选取公开月度气候态，并不生成实时天气或海况。专业传感器概率、误差和声学物理精度仍须用独立数据集标定。
