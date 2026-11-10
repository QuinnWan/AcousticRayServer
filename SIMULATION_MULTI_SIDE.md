# 多方推演 P0

`Entity::side` 标记阵营，旧想定省略时使用 `independent`。`Engine::view(side)` 返回该阵营的自有实体和未过期轨迹，不返回其他阵营实体真值。完整 `World` 只在引擎内部和持有任务管理凭证的接口中使用；阵营查询须提供对应阵营凭证。阵营 ID、资源名和规则 ID 使用 1～64 位 ASCII 字母、数字或下划线。

想定仍采用 `schemaVersion: 1`，新增字段和事件均为可选。基础示例见 [multiside_demo.json](scenarios/multiside_demo.json)；[p0_closure.json](scenarios/p0_closure.json) 展示动态关系、显式共享和通用交互命令。

- `entities[].side`：阵营 ID；`entities[].resources`：各类非负初始资源，例如 `fuel` 或 `supply`。
- `sideRelations[]`：`from`、`to`、`status`（`friendly`、`neutral`、`hostile`）组成有向阵营关系；`shareContacts: true` 仅允许友好关系使用。未声明的跨阵营关系按无授权处理，反向关系须单独声明。
- `relation_change`：`entity` 属于关系发起方，`toSide`、`status`、`shareContacts` 指定新的有向关系。变更按事件顺序原子提交；撤销共享权限阻止后续传递，已合法获知的接触仍保留到过期。
- `observe_contact`：`entity` 是观测者，`text` 是内部真值目标 ID；必填 `rangeM`、`uncertaintyM`、`ttlUs`，可选 `detectionProbability`（0～1，默认 1）。默认伯努利量程策略使用检查点内的随机流；C++ `DetectionPolicy` 接口允许替换。成功观测按当前有向规则自动共享。轨迹按三维距离与误差门限关联，关联歧义时新建轨迹；固定增益 alpha-beta 滤波估计平面位置和速度，过期后重新发现分配新 ID。真值目标 ID 不进入阵营视图。
- `share_contact`：`entity` 为原始观测阵营实体，`contactId` 为该方已有轨迹 ID，`toSide` 为接收阵营。`share_result.numbers.accepted` 为 1 或 0。行为树可用 `share_first_contact` 节点发出这类事件。转发其他阵营共享来的接触目前不允许。
- `contact_present`：行为节点；不填 `id` 时检查是否有任何有效接触，填写时检查指定不透明接触 ID。
- `interactionRules[]`：`id` 为规则 ID，`kind: "resource_transfer"` 与 `resource` 指定内置资源转移规则；C++ 可向 `InteractionRegistry` 注册其他规则。`interaction` 事件通过 `rule`、`entity`、`target`、`amount` 调用已声明规则。旧版 `transfer_supply` 仍可用。接受时资源原子更新，拒绝时不提交候选变更。两种结果都会产生 `interaction_result`；`numbers.accepted` 为 1 或 0，`numbers.reason_code` 为 0 成功、1 目标无效、2 未授权、3 资源不足，`text` 保留目标 ID。输入格式错误仍作为事件错误处理。

阵营关系、轨迹、下一轨迹 ID、事件字符串标签及随机流写入版本 5 检查点；读取器仍接受版本 1～4，旧版缺少的字段恢复为默认值。相同输入、数据和随机种子在暂停、重启后应产生相同的接触、关系与交互事件序列。

P0 验证使用合成运动轨迹、固定种子伯努利试验、三方信息隔离、关系撤销、规则接受/拒绝、进程重启与 HTTP 凭证测试。默认探测和滤波实现是可复现的工程基线，**没有外部海试数据标定**，不能据此声称真实传感器精度。任意领域规则的动态库加载、密集目标高级关联和真实模型标定属于后续模型与平台工作。
