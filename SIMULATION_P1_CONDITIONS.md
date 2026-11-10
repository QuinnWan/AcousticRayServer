# P1 条件事件契约

`scenarios/p1_conditions.json` 是可直接运行的 JSON v2 示例。旧 JSON v1 想定继续可加载，但不能声明 `conditionRules`。规则在想定加载时检查实体、条件、交互目标和资源数值；不合法输入会在运行前报错。

每条规则有全局唯一 `id`、归属 `entity`、首次检查时间 `firstUs`、检查间隔 `intervalUs`、`when` 和 `then`。当前条件种类：

| `when.kind` | 所需字段 | 判定范围 |
| --- | --- | --- |
| `mode_equals` | `value` | 归属实体当前模式 |
| `resource_at_least` | `resource`, `minimum` | 归属实体的 `resources` 组件 |
| `contact_present` | 可选 `id` | 归属阵营当前未过期接触；省略 `id` 表示任一接触 |

`then` 当前支持 `mode_request`（`text` 为请求）和 `interaction`（`rule`、`target`、正数 `amount`）。动作与规则归属同一实体。条件首次满足时只发出一次动作，并把触发标记写入实体状态；检查点和跨进程续跑会保留标记。检查事件优先级为 100，因此同一时刻已安排的普通事件先执行；动作在检查之后按相同或更低优先级执行。多个条件在同一时刻判断时读取各自检查事件开始前的已提交世界，某条件发出的动作对其他条件的可见性从下次检查开始。

`when` 还支持 `ally_mode_equals`（`entity`、`value`，只能引用同阵营实体），以及 `all`、`any`、`not` 组合；条件树最多 64 个节点、深度最多 8 层。示例见 `scenarios/p1_conditions.json` 与 `scenarios/p1_missions.json`。

条件触发与动作执行是两个事件。若动作模型在执行时失败，条件触发记录已经提交，任务会按原有事务错误处理机制停止；想定作者应确保状态转换和交互规则在触发时有效。需要拒绝回退与优先级切换时使用 `missionPlans`，其命令裁决与任务选择处于同一事件事务。

运行与验证：

```sh
cmake --build /private/tmp/acoustic-sim-p0-build -j4
ctest --test-dir /private/tmp/acoustic-sim-p0-build -R SimulationConditionsTests --output-on-failure
```
