# v4meeting 阶段 3（H2）：多 HBT 线网的 Add/Remove/Replace 局部自适应

## 设计

新增默认关闭的 `jdag_hbt_adaptive_*` 模块（`JdagRouter.cpp`，在 Stage 3
repair 与单 HBT 局部重分配之后运行）：

- 选择对象：已布通、HBT 数在 `[2, max_sites]` 的多 HBT 线网；按线长降序
  取前 `nets` 个。
- 候选生成：对每根网，用其当前 HBT 站点集合 S 与附近 `candidates` 个站点
  构造三类强制站点集：
  - **Remove**：S\{s}（HBT 数 −1）；
  - **Add**：S∪{t}（HBT 数 +1）；
  - **Move/Replace**：S\{s}∪{t}（数量不变）。
- 每个候选用现有联合 DP（`computeJoint`，forced站点集，整网重布）计算；
  接受条件：候选 `baseCost`（已含 `wH×k`）严格下降且
  `replacePrepared` 的严格容量事务成功。因此 k 不是预先指定，而是由
  `F_n(k)+wH·k` 自然选出（在 DP 候选空间内）。
- 预算：`jdag_hbt_adaptive_seconds` 墙钟安全上限；默认 0 = 关闭。

## 实验（2026-12-08，v4trynext detailed 批次并行负载下）

| case | 多 HBT 网(选中/考虑) | 预算 | attempts | accepted | WL | vias | HBT |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| ethmac | 182/182 | 30 s | 122 | **0** | 不变 | 不变 | 不变 |
| mor1kx | 200/200 | 30 s | 176 | **0** | 不变 | 不变 | 不变 |
| mor1kx | 200/200 | 300 s | **1,093** | **0** | 不变 | 不变 | 不变 |

对照（同负载、同 manifest、关掉自适应）：ethmac WL 373,181.6 / vias 153,218 /
HBT 3,824；mor1kx WL 1,269,266.6 / vias 351,930 / HBT 4,707。开启后三项
完全不变，仅增加 30–300 s。

## 结论（负结果）

1. 整网联合 DP 的强制站点候选空间中，**多 HBT 的 Add/Remove/Move 是
   不动点**：1,093 次候选没有一次使 `baseCost` 严格下降。这与之前
   "单 HBT 网局部 Move 收益 ≤0.004%"（`docs/paper4/hbt_study.md`）一致。
2. 原因：当前 tree 是同一联合 DP 在 Stage 1 视图下的解；在最终严格容量
   视图下，候选只能更差或持平。HBT 权重已经计入 `baseCost`，数量调整
   没有剩余空间。
3. 每次整网 DP 候选约 0.2–0.3 s（大网更贵），300 s 只能覆盖约 1,100 次；
   对 bp 的 383 根多 HBT 巨网，整网重布的候选覆盖会更低。
4. **不继续**整网 Add/Remove/Move 方向（按实验否决规则）。代码保留
   默认关闭，供消融记录。
5. 跨线网 Swap/匹配（H4/H5）是不同的候选空间（会释放对方站点），未被
   本实验否定；在投入实现前应先做提示词 §8.5 的**候选空间上界**（忽略
   站点占用时的每网最优候选代价），若上界很小则停止该方向。

## 开关

```
jdag_hbt_adaptive_nets      0      # 参与线网数；0=关闭
jdag_hbt_adaptive_seconds   30     # 墙钟安全上限
jdag_hbt_adaptive_candidates 6     # 每网附近候选站点数
jdag_hbt_adaptive_max_sites 8      # 参与的最大 HBT 数
jdag_hbt_adaptive_remove/add/move true
```

## 产物

- 代码：`src/native/JdagRouter.cpp`（HBT adaptive block）；
- 控制/实验输出：`/tmp/ethmac_{ctl,h2}`、`/tmp/mor1kx_{ctl,h2}`、
  `/tmp/mor1kx_h2_300`（临时目录，未纳入 `result-3`）；
- 说明：本次是负载下的质量探针；WL/vias/HBT 不变的结论不受负载影响，
  绝对时间只作参考。
