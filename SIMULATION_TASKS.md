# 推演任务服务

完整服务 `AcousticRayServer` 在原有海洋和声学接口之外提供 `/api/simulations`。任务目录默认是服务工作目录下的 `simulation-runs`；可用 `SIMULATION_RUN_DIR` 指定持久化位置。预置想定从项目的 `scenarios` 目录读取。服务只监听本地地址；跨域来源沿用 `ACOUSTIC_ALLOWED_ORIGIN`。

## 接口

| 方法 | 路径 | 用途 |
| --- | --- | --- |
| `POST` | `/api/simulations` | 创建任务；响应一次性返回管理与各阵营能力凭证 |
| `GET` | `/api/simulations` | 查询任务列表 |
| `GET` | `/api/simulations/{id}` | 管理凭证查询完整实体真值 |
| `GET` | `/api/simulations/{id}/sides/{side}` | 对应阵营凭证查询自有实体与脱敏轨迹 |
| `POST` | `/api/simulations/{id}/run` | 后台运行到 `{"untilUs":2000000}`；空请求体表示运行到想定结束 |
| `POST` | `/api/simulations/{id}/pause` | 请求暂停，当前事件安全中断后生效 |
| `POST` | `/api/simulations/{id}/step` | 在已创建或暂停状态处理下一个仿真时刻 |
| `POST` | `/api/simulations/{id}/stop` | 终止任务；运行中任务在当前事件安全中断后停止 |
| `GET` | `/api/simulations/{id}/events?cursor=0&limit=100` | 按从零开始的游标读取事件，单页最多 1000 条 |

`run` 和运行中的 `pause`、`stop` 返回 202，表示请求已接收；通过状态接口确认最终状态。状态和列表读取最近一次已提交的快照，模型正在计算时也可查询，快照可能暂时落后于实际计算进度。任务状态有 `created`、`running`、`paused`、`completed`、`stopped` 和 `failed`。默认最多同时运行两个任务，每个任务按 1,000,000 仿真微秒提交一次。任务之间各有独立引擎、随机流、事件队列和检查点。

除创建和任务摘要列表外，完整查询、控制及事件日志接口都要求 `Authorization: Bearer ADMIN_TOKEN`。阵营接口只接受该阵营令牌，不接受管理令牌或其他阵营令牌。缺失或错误凭证返回 403。令牌随任务持久化；创建响应中的 `capabilities.adminToken` 与 `capabilities.sideTokens` 应由调用方保存，普通状态接口不会再次返回。任务目录限制为当前用户访问，并包含凭证；部署时需保护任务目录与 HTTP 传输。旧版清单在首次重启时生成新凭证，管理员可从受保护的任务目录 `manifest.json` 读取。

想定 v1 支持运动、海洋和声学观测、行为、状态转换及[多方推演事件](SIMULATION_MULTI_SIDE.md)。时间字段必须是非负整数微秒；`motionStepUs` 指定运动模型步长，周期运动事件的 `intervalUs` 必须与之相同。`observe_acoustic` 的 `rangeM` 单位为米，取值为 `(0,100000]`。未知事件、越过想定时长的初始事件及重复状态转换会在创建时拒绝。

```sh
curl -X POST http://127.0.0.1:8080/api/simulations \
  -H 'Content-Type: application/json' \
  -d '{"scenarioFile":"first_phase.json"}'

curl -X POST http://127.0.0.1:8080/api/simulations/TASK_ID/run \
  -H 'Authorization: Bearer ADMIN_TOKEN' \
  -H 'Content-Type: application/json' \
  -d '{"untilUs":2000000}'

curl http://127.0.0.1:8080/api/simulations/TASK_ID/sides/blue \
  -H 'Authorization: Bearer BLUE_SIDE_TOKEN'
```

每个任务目录包含 `scenario.json`、`checkpoint.bin`、`events.jsonl` 和 `manifest.json`。提交时先追加事件记录，再替换检查点；重启时依据检查点的事件数裁掉未确认的日志尾部。服务异常退出时，原为 `running` 的任务恢复为 `paused`，可继续运行。单个损坏任务显示为 `failed`，不会阻止其他任务或原有接口启动。任务身份由想定内容、模型版本标识及专业数据文件路径、大小和修改时间组成；恢复时不接受身份不一致的数据。

接口限制：想定请求体受服务器 64 KiB 限制，`scenarioFile` 只接受预置目录中的单个 JSON 文件名。运行中任务的暂停和终止请求不等待模型计算；声学求解在内部检查点协作退出，当前事件回滚，此前已完成的事件作为可恢复前缀落盘。同一仿真时刻的事件组可因此分段完成。无法在单次 GDAL/NetCDF 调用中途强制中断。当前检查点采用原有进程重启恢复语义，未提供跨主机迁移或电源故障级持久化保证。
