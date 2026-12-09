# F2F-JDAG 性能剖析报告（只读，2026-12-09）

> 目的：在不改变算法、代价函数、路由策略、参数和结果的前提下，找出当前
> Ours 运行时间约为 H3D 2.23 倍的具体原因。
>
> 代码分支：`v4time-stage3`（从 v4meeting 的最终代码切出）；新增的只有
> `steady_clock`/`CLOCK_PROCESS_CPUTIME_ID` 计时和调用计数，**不参与任何
> 路由决策**。最终配置（B0，run2）的 WL/vias/HBT 与改动前一致。

---

## 0. 结论摘要

1. **2.23× 的主因是严格容量三维迷宫（Stage 3）。** 七个案例的 Stage-3
   合计 **141.6 s**，比 H3D 作者二进制的**全流程 86.4 s** 还多；其中迷宫
   搜索本身合计 **105.4 s**（已超过 H3D 的全流程）。H3D 的流程是"投影
   二维 RSMT → 按 HBT 切开 → 每个 die 跑 pattern/maze"，没有统一的严格
   容量三维搜索；我们的 Stage 3 在统一 wire/via/HBT 账本上做 HBT 感知的
   三维搜索，这是时间差的根本来源。
2. **Stage-3 内部**：bp 的 512+ 脚巨网 31.2 s（占 bp 的 38%）、大量小跨
   die 网（ariane ≤15 脚 13.4 s、jpeg 12.2 s、bp 15.2 s）、最近引脚选择
   `select` 扫描（ariane 8.5 s、bp 10.0 s）、逐网 validation+commit
   （七案例合计 20.2 s，占 10.3%）。
3. **额外实现开销（重复工作）**：最终 `publish` 把全部网 release 后
   重新 commit 一遍（idle 推算 bp ~7.1 s、ariane ~3.4 s、jpeg ~3.0 s，
   合计约 19.3 s，占 9.8%）；`saveBest` 对整份 state 做 3–4 次全量拷贝
   + `qualityOf` 扫描（0.7–1.6 s/大案例）。这两块不是算法必需，是当前
   "最优快照"机制的副作用。
4. **不是原因**：资源图只构建一次（0.05–1.04 s）；没有重复的候选代价
   计算（最终配置 `computeJoint` 调用 0，Stage-1 只有 130–393 次
   `attempt`）；没有无效路径搜索（Stage-3 的 attempts 全部被接受，
   ariane/jpeg 0 reroute，bp 42/3575 reroute）；Stage 2 关闭。
5. **串行执行**：当前 routing 是单线程；代码里已有的并行 Stage-3 在
   v4time 实测更慢或 PARTIAL_ROUTE（快照/HBT 冲突），不是简单开线程能
   解决的。guide 输出用 8 线程（CPU 是 wall 的 4–5 倍，但不计入 RT）。

---

## 1. 方法与口径

- **计时**：每个阶段同时记录 `steady_clock` wall 和
  `CLOCK_PROCESS_CPUTIME_ID` CPU；新增调用计数（attempt、mazeAttempt、
  validate、prepare、commit、saveBest、publish 等）。计时点只在阶段
  边界和每次 attempt 内部，不改变任何判断。
- **负载**：机器 128 核，剖析时 load average ≈87（seed=0.5 的详细验证
  在后台跑）。CPU 时间会因内存/频率争用而膨胀，wall 也会膨胀；因此
  **主表用空闲 run2 的 wall**（最终配置的权威数据），instrumented CPU
  只用于相对归因（publish/saveBest/validation/commit 的比例）。
- **有效/无效运行**：
  - `jpegencode`、`ariane`、`bp` 的 instrumented 运行完整跑完
    （SUCCESS），WL/vias/HBT 与 B0 一致（差异 <0.01%），可用。
  - `aes`、`tinyRocket`、`ethmac`、`mor1kx` 的 instrumented 运行在负载
    下被 wall-clock 预算截断（PARTIAL_ROUTE），**不作为结果**；它们的
    阶段 wall 取自空闲 run2（最终配置）。
- **H3D 基线**：作者二进制 86.4 s（论文 per-case 和 87.8 s）；`h3d-dp`
  是作者流程的代码复现，用于 Background 对照，不作为计时基线。
- **输入读取**：`main` 里 `MultiDieDesign` 构造（DEF/LEF 解析 +
  Boost 序列化快照）单独计时；CPU 0.06–1.24 s，不计入 `routing_total`。
- **RT 口径**：`routing_total_seconds` = router 进入 → 最终 commit，
  不含 guide 输出；`process_wall` 额外含 guide 输出和结果准备。

---

## 2. 分阶段耗时表（idle run2，单位 s）

| case | import CPU | init/graph | Stage-1 (DP) | Pattern | Stage-3 | ├ maze | ├ valid | ├ commit | └ other | saveBest+publish* | **RT** | guide 输出（不计 RT） |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| aes | 0.06 | 0.05 | 1.02 | 0 | 1.75 | 1.25 | 0.15 | 0.12 | 0.22 | 0.21 | **3.04** | 0.36 |
| tinyRocket | 0.13 | 0.10 | 1.76 | 0 | 4.01 | 2.87 | 0.33 | 0.30 | 0.50 | 0.54 | **6.41** | 0.62 |
| ethmac | 0.14 | 0.13 | 1.50 | 0 | 4.38 | 3.03 | 0.40 | 0.35 | 0.60 | 0.61 | **6.63** | 0.70 |
| mor1kx | 0.36 | 0.30 | 4.53 | 0 | 13.35 | 9.48 | 1.21 | 1.03 | 1.63 | 1.73 | **19.91** | 1.63 |
| jpegencode | 0.79 | 0.72 | 5.00 | 0 | 23.97 | 15.54 | 2.39 | 2.34 | 3.69 | 3.72 | **33.41** | 3.96 |
| ariane | 0.87 | 0.98 | 5.00 | 0 | 35.24 | 26.09 | 2.72 | 2.40 | 4.03 | 4.08 | **45.30** | 4.07 |
| bp | 1.24 | 1.04 | 5.00 | 7.87 | 58.85 | 47.15 | 3.31 | 3.19 | 5.20 | 8.38 | **81.14** | 7.92 |
| **合计** | 3.59 | 3.32 | 23.81 | 7.87 | 141.55 | 105.41 | 10.51 | 9.73 | 15.91 | 19.27 | **195.83** | 19.26 |

\* `saveBest+publish` 是 RT 减去 init/stage1/stage3/pattern 后的未计
时段；对 jpeg/ariane/bp 由 instrumented 运行确认包含
`saveBest`（0.7–1.6 s）+ 最终 `publish`（idle 推算 ~3.0/3.4/7.1 s）。
小案例的该列主要是 publish/saveBest。

`other` = Stage-3 内除 maze/valid/commit 之外的循环、网序扫描、attempt
准备等。

---

## 3. 总耗时占比（占该案例 RT）

| case | init | Stage-1 | Pattern | Stage-3 | 其中 maze | valid | commit | other | saveBest+publish |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| aes | 1.6% | 33.7% | — | 57.7% | 41.1% | 5.0% | 4.0% | 7.2% | 7.0% |
| tinyRocket | 1.6% | 27.5% | — | 62.5% | 44.8% | 5.2% | 4.7% | 7.8% | 8.5% |
| ethmac | 2.0% | 22.7% | — | 66.2% | 45.7% | 6.1% | 5.3% | 9.0% | 9.2% |
| mor1kx | 1.5% | 22.7% | — | 67.1% | 47.6% | 6.1% | 5.2% | 8.2% | 8.7% |
| jpegencode | 2.1% | 15.0% | — | 71.7% | 46.5% | 7.2% | 7.0% | 11.0% | 11.1% |
| ariane | 2.2% | 11.0% | — | **77.8%** | 57.6% | 6.0% | 5.3% | 8.9% | 9.0% |
| bp | 1.3% | 6.2% | 9.7% | **72.5%** | 58.1% | 4.1% | 3.9% | 6.4% | 10.3% |

**Stage-3 是绝对主体（58–78%）**；其中迷宫搜索占 RT 的 41–58%。

---

## 4. Stage-3 内部拆解

### 4.1 迷宫子阶段（idle，s）

| case | maze 总 | passes（引脚连接） | search | select（最近引脚扫描） | seed | validate | setup |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| jpegencode | 15.54 | 325,493 | 9.81 | 2.27 | 0.58 | 1.19 | 0.21 |
| ariane | 26.09 | 306,607 | 14.05 | **8.53** | 0.73 | 1.51 | 0.21 |
| bp | 47.15 | 142,454 | 34.48 | **10.04** | 1.17 | 1.99 | 0.15 |

- `select` 是每次"选最近未连引脚"的 R-tree/GPU 扫描；在 ariane 上占迷宫
  的 **32.7%**、bp 21.3%。它不是重复计算，但每连接一次就扫一次，是
  仅次于 search 的第二大迷宫开销。
- `passes` 是实际的引脚连接/A* 次数（不是网数）：bp 142k、ariane 307k、
  jpeg 325k；每次 pass 的 search 成本：bp 242 µs（巨网多）、ariane
  45.8 µs、jpeg 30.1 µs。
- jpeg/ariane 的 Stage-3 attempts ≈ 网数（205,594/205,921、156,734/
  157,126），0 reroute；bp 3,543 attempts/3,516 网，42 reroute。空闲
  run2 中 attempts 全部被接受，**没有失败/超时的无效搜索**。

### 4.2 按引脚数的 Stage-3 时间（idle，s）

| pins | bp（尝试/秒） | ariane（尝试/秒） | jpeg（尝试/秒） |
| --- | ---: | ---: | ---: |
| 0–15 | 2,931 / **15.20** | 154,433 / **13.43** | 202,775 / **12.23** |
| 16–31 | 126 / 0.42 | 626 / 1.16 | 1,285 / 1.38 |
| 32–63 | 74 / 0.49 | 679 / 3.11 | 900 / 4.43 |
| 64–127 | 75 / 0.72 | 732 / **6.74** | 358 / 3.72 |
| 128–255 | 84 / 2.65 | 119 / 3.51 | 46 / 1.07 |
| 256–511 | 52 / 5.73 | 41 / 5.26 | 0 |
| 512+ | 174 / **31.18** | 8 / 0.92 | 0 |

- **bp 的 512+ 巨网一项就占 bp RT 的 38%**（31.18/81.14）；每次 attempt
  平均 179 ms，根因是 545 脚的多源贪心生长（545 次 A* pass）。
- **小网（≤15 脚）是 ariane/jpeg 的最大桶**（13.43 s/29.6%、
  12.23 s/36.6%）：数量多、每网一次完整 maze + validation + commit。
- ariane 的 64–127 桶 6.74 s（732 次，每次 9.2 ms）、256–511 桶 5.26 s
  （41 次，每次 128 ms）；jpeg 的 32–63 桶 4.43 s（900 次）。

---

## 5. 重复构建 / 重复代价 / 无效搜索 / 数据拷贝 / 串行 检查

| 检查项 | 结果 | 证据 |
| --- | --- | --- |
| 重复构建资源图 | **无**。RoutingGraph 只构造一次 | `initialization` 0.05–1.04 s；无第二次构造 |
| 重复候选代价 | **无**。最终配置 `computeJoint` 调用 0；Stage-1 只有 130–393 次 `attempt`；H2/H5 探针关闭；Stage-2 关闭 | profile.calls；`attempt` 计数 |
| 无效路径搜索 | **无**。Stage-3 attempts 全部接受；ariane/jpeg 0 reroute；bp 42/3575 reroute；空闲 run2 无超时/失败 | attempts/accepted；pin buckets |
| 每 attempt 的 validate+prepare+commit | 一次/attempt，无重复；但每次都要做 | calls：jpeg 205,921、ariane 157,126、bp 3,704；valid+commit 合计 20.2 s（10.3%） |
| **最终 publish** | **重复提交**：release 全部网 + 重新 commit 全部网 | instrumented：jpeg 4.64 s、ariane 4.90 s、bp 12.02 s（负载下）；idle 推算 jpeg ~3.0、ariane ~3.4、bp ~7.1 |
| **saveBest** | **重复拷贝**：整份 `state` 拷贝 + `qualityOf` 扫描，3–4 次 | instrumented：0.73/0.73/1.58 s（jpeg/ariane/bp，负载下） |
| result_prep | `qualityOf` + 全部 Route 拷贝进 `routes` 向量 + overflow 统计；在 RT 之后 | instrumented：0.53/0.60/0.85 s；影响 process wall，不影响 RT |
| guide 输出 | `writeSolution`；8 线程，CPU 是 wall 的 4–5×；不计入 RT | output：wall 4.6–9.9 s、CPU 21–30 s（负载下） |
| 不必要的串行 | routing 单线程；并行 Stage-3 代码存在但实测更慢/PARTIAL_ROUTE | v4time 实验：bp t16 79.95 vs 81.14；ariane t8 PARTIAL |

**结论**：不存在资源图/候选代价/无效搜索的重复；真正可回收的重复工作
是 **publish（~19.3 s，9.8%）** 和 **saveBest（~0.7–1.6 s/大案例）**，
以及 RT 之外的 result_prep/guide 输出（~20 s 进程 wall）。

---

## 6. 为什么 Ours 是 H3D 的 2.23 倍

1. **算法层面（主因）**：我们的 Stage-3 严格容量三维迷宫合计 141.6 s，
   其中迷宫搜索 105.4 s；H3D 的全流程只有 86.4 s。H3D 在投影二维树上做
   接口计划后，按 HBT 切开、每个 die 独立跑 pattern/maze，没有统一的
   三维 HBT 感知搜索；我们的搜索要在 wire/via/HBT 统一账本上做严格容量
   的 3D A*，这是质量/HBT/合法性的代价。
2. **巨网**：bp 512+ 脚 174 个网 31.2 s（38% bp RT），每网 179 ms；
   545 脚的多源贪心生长（545 次 A* + 扫描）。
3. **小网海量**：ariane ≤15 脚 13.4 s、jpeg 12.2 s、bp 15.2 s；每网一次
   完整 maze + validation + commit。
4. **select 扫描**：ariane 8.5 s（18.9% RT）、bp 10.0 s（12.4%）、
   jpeg 2.3 s。
5. **validation+commit**：20.2 s（10.3%），逐 attempt 的严格事务。
6. **publish/saveBest**：19.3 s（9.8%）的重复 ledger 工作。
7. **Stage-1 seed**：23.8 s（12.2%），每大案例固定 5 s；v4time 已把它
   降到 0.5 s，实测总时间 195.8→175.4 s（−10.4%）。
8. **Pattern（bp 专用）**：7.9 s（9.7%）处理 261,867 个单 die 网。
9. **init/import**：约 4.5 s（2.3%）；**guide 输出不计入 RT**。

**不是**由重复建图、重复 DP 候选、失败搜索、Stage-2 或线程配置造成。

---

## 7. 后续优化候选（本次只分析，不实施）

按实测成本排序（供后续工作，不是本次改动）：

1. **去掉最终 publish / saveBest 的重复提交**（~19.3 s，9.8%）：严格
   Stage-3 零溢出时，`best` 与最终 state 相同，release/re-commit 全部
   网是冗余的；`saveBest` 的全量 state 拷贝也可避免。
2. **巨网构造**（bp 31.2 s）：多点批量/骨架边直连，替代逐脚 A*。
3. **select 扫描**（ariane 8.5 s、bp 10.0 s）：缓存/批量最近点，且不改变
   生长顺序（v4time 的 `pin_batch` 改变了顺序，WL +0.39~0.70%，否决）。
4. **validation/commit**（20.2 s）：复用 prepare 结果、只在重布时重算。
5. **Stage-1 seed**：v4time 已做（5→0.5 s，−10.4%）。
6. **并行 Stage-3**：需要 HBT 站点预留/分区和线程池，现有快照批处理
   不可用。

---

## 附录：数据位置与复现

- 空闲权威数据：`result-3/v4meeting/baseline/root_run2/<case>/output/
  routing_statistics.json`（B0 最终配置，195.83 s）。
- 剖析（有效大案例）：`profiling/rerun/{jpegencode,ariane,bp}/`；
  输入的 B0 manifest 与输出日志（含 `JDAG_PROFILE_IMPORT`）。
- 剖析（负载下被截断的小案例）：`profiling/{aes,tinyRocket,ethmac,
  mor1kx}/`，仅保留原始记录，**不作为结果**。
- 汇总表：`profiling/phase_table_idle.csv`、
  `profiling/phase_table_instrumented_cpu.csv`、
  `profiling/maze_sections_idle.csv`、`profiling/pin_buckets_idle.csv`。
- 代码：`src/native/JdagRouter.cpp` 的 `CpuAccumulator`/`profile` 字段
  （只读计时，默认随报告写出）；`src/main.cpp` 的 import 计时。
- H3D 基线：作者二进制 86.4 s（`h3d_zyx`）；`h3d-dp` 为流程复现。
