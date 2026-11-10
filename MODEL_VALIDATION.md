# 声学模型数值验证基准

`ModelValidation` 使用固定的合成海洋与地形数据，计算解析参考值和误差阈值，并输出机器可读的 JSON 报告。此基准验证当前实现的数值与边界行为，**不构成海上实测或独立传播模型的物理验证**。报告中的 `physicalValidation: false` 明确保留这一边界。

## 运行与产物

```sh
cmake -S . -B build-debug -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON
cmake --build build-debug --target ModelValidation
ctest --test-dir build-debug -R ModelValidationTests --output-on-failure
```

CTest 将报告写入 `build-debug/model-validation.json`。也可直接运行 `build-debug/ModelValidation --report PATH`，不传参数时向标准输出写 JSON。`ModelValidationTests` 连续运行两次，要求报告逐字节相同、字段完整、全部门槛通过。Release 构建以相同方式使用 `build-release/model-validation.json`。

报告记录项目版本、合成数据版本、GDAL/NetCDF 版本、适用场景、每项观测值、解析参考值、阈值和结论。`fixtureId` 表示由测试代码生成的确定性**逻辑数据版本**；它不是外部 WOA23 或实测数据的内容摘要。项目版本由 CMake 提供，也不等同于源码提交哈希。

## 固定场景与判据

基础场景使用 1500 m/s 常声速、400 m 平坦海底、100 m 声源深度、500 m 距离、1 kHz 频率。射线解析检查还使用独立的浅水、斜坡和线性声速剖面。所有单位与阈值都在报告中逐项记录。

| 检查 | 独立参考 | 通过门槛 |
| --- | --- | --- |
| 常声速直线终点及传播时间 | 几何直线与路径长度 / 声速 | 深度误差 ≤ 1e-8 m；时间误差 ≤ 1e-10 s |
| 海面、平底及斜坡反射 | 镜像几何与局部法向镜面反射 | 深度误差 ≤ 1e-8 m；角度误差 ≤ 1e-9 rad |
| 海底能量系数与反射慢度 | 指定保留系数及慢度模长守恒 | 误差分别 ≤ 1e-12、1e-10 |
| 线性声速场的 RK4 收敛 | 水平慢度守恒给出的解析终点 | 步长 100→50 m 与 50→25 m 的误差比均 ≥ 10 |
| 网格积分、射线步长与网格细化 | 常声速水平射线的指数衰减路径积分 | 相对误差 ≤ 1e-6 |
| 合成环境读取 | 已写入的 1500 m/s 格点值 | 精确匹配 |

这些门槛针对上述合成场景和当前数值算法。它们不能外推到其他频率、海底介质、复杂声速梯度或实际海况，也不证明 `rayDensity` 是绝对声压、传播损失或通信链路指标。物理验证的下一步是选定目标用途与适用域，取得独立传播模型或实测参考数据，记录其不确定度，并建立针对到达结构或传播损失等**已定义物理量**的误差准则。
