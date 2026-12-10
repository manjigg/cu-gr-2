# v4meeting 阶段 0：B0 基线冻结与计时口径

## 1. 分支与源码

- 当前分支：`v4meeting`，由 `v4trysoon` 创建，两者提交均为 `5aa4b0b`
  （`git merge-base --is-ancestor v4trysoon v4meeting` 成立）。
- `v4meeting` 相对 `5aa4b0b` 的唯一源码改动：`JdagRouter.cpp` 新增
  `resource_probe` / `resource_probe_nets` 诊断（默认关闭，不影响路由）。
- 构建：
  - `build-paper4/route`：CPU，Release `-O3 -DNDEBUG`，用于夹具与正确性测试；
  - `build-gpu/route`：`CUGR_GPU_SELECT=ON`，Release `-O3`，CUDA arch 80，
    用于 B0 性能运行。
- 硬件：128 逻辑核；4× NVIDIA A800 80GB；`nvidia-smi` 驱动 575.51.03。

## 2. B0 候选与结果（v4trysoon 加速质量模式）

B0 全局根：`result-3/paper4soon/gpu_final_half/<case>/{manifest.json,output/}`；
详细验证根：`result-3/paper4detail/gpu_final_half/`。

| case | routing_total (s) | stage1 (s) | stage3 (s) | maze (s) | guide (s) | detailed WL | detailed vias | HBT |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| aes | 3.04 | 1.02 | 1.76 | 1.26 | 0.34 | 151,498 | 122,152 | 408 |
| tinyRocket | 6.43 | 1.77 | 4.02 | 2.87 | 0.64 | 328,079 | 202,673 | 1,968 |
| ethmac | 6.73 | 1.51 | 4.44 | 3.08 | 0.72 | 393,365 | 210,263 | 3,824 |
| mor1kx | 21.40 | 4.52 | 14.46 | 9.96 | 1.73 | 1,331,407 | 521,716 | 4,707 |
| jpegencode | 37.69 | 5.00 | 27.53 | 17.38 | 4.14 | 2,486,070 | 1,386,471 | 17,445 |
| ariane | 46.64 | 5.00 | 36.21 | 26.50 | 4.28 | 3,080,073 | 1,330,883 | 15,835 |
| bp | 84.39 | 5.00 | 60.45 | 48.14 | 8.37 | 4,400,161 | 1,873,002 | 17,647 |
| **合计** | **206.33** | **23.82** | **148.87** | **109.18** | **20.23** | **12,170,653** | **5,647,160** | **61,834** |

（该表与 `docs/paper4/branch_summary.md` §6.4 的加速质量模式一致；detailed
一栏为 `result-3/paper4detail/gpu_final_half` 的逐案例实测值，合计
12,170,653 / 5,647,160 / 61,834，七案例 7/7 PASSED、DRC 0、joint
connectivity 通过、provenance 0 errors。）

相对 H3D：WL 0.9713、vias 0.9589、HBT 0.7900、RT 1.918、Q_norm 0.8806
（具体分母与逐案例比值见 `result-3/paper4soon/gpu_final_half/summary_h3d_files.json`）。

## 3. 计时字段口径（必须先确认再看任何时间）

`JdagRouter.cpp` 的实际定义：

- `wallStart`：`routeF2fJdag()` 入口（LEF/DEF import 之后）。
- `routingWallSeconds`：`wallStart` → 最终 commit 完成（**不含 guide 输出**），
  即 `routing_total_seconds` / `routing_wall_seconds`。
- `guide_output_seconds`：`writeSolution()`（top/bottom guide、components、
  hbt assignment、route_edges）的墙钟。
- `process_wall_seconds`：`wallStart` → guide 输出结束（含 guide）。
- `global_routing_seconds`：多线程时为 `routingWallSeconds`；单线程时为
  `module_worker_seconds`（各模块计时之和，不含局部 PatternRoute pass、
  pre-Stage-3 fallback、排序等，故可能小于 wall）。
- Runner 的 `wall_seconds` 还包含进程启动与 import，不能与
  `routing_total_seconds` 混用。

**论文/提示词中的 RT 206.32 s = 七案例 `routing_total_seconds` 之和**，
不是进程 wall，也不是线程累计时间。B0 运行的 `thread_count = 1`、
`batch_size = 1`、`parallel_stage3 = false`；`guide_output_threads = 8`；
GPU 最近引脚选择开启（`jdag_maze_gpu_select=true`，gate 512 引脚）。也就是
说 B0 的并行只在 guide 输出阶段，路由主循环是单线程。

## 4. 已核实的算法/资源状态（B0）

- 权重：wire 1.0、via 1.0、hbt 4.0、congestion 1.0、overflow 1.0；
  `hbt_pressure` 未设（回退到 congestion 1.0）。
- 容量策略：Stage 1/2 `JDAGIntermediate`（允许带二次拥塞价的临时 overflow），
  Stage 3 切换 `JDAGFinalStrict`（硬容量，超容量候选直接拒绝）。
- HBT：站点容量 1、独占；`min_spacing = pitch = 6000`，间距检查由阵列保证；
  着陆层为两侧顶层金属（metal7）；`enable_hbt_footprint` 被 JDAG 显式拒绝；
  `enable_hbt_access_model` 未启用。
- Via：`track_intersections` 容量（上下层 track 数之积）；landing footprint
  公式存在但因 Nangate LEF 无 min-area 而恒为 0（详见
  `docs/v4meeting/resource_model.md`）。
- 关键开关：`jdag_maze_lazy_seed=true`、`jdag_maze_gpu_select=true`、
  `guide_expand_gcells=1`、`jdag_stage2_rounds=0`（B0 的 gpu_final_half
  配置）；bp 的 manifest 另带 `jdag_local_pattern_seconds=30`、
  `jdag_batch=1`（B0 既有行为，后续实验若改动须作为独立配置并 A/B）。

## 5. 已有研究结论（避免重复）

- `docs/paper4/hbt_study.md`：HBT 数量与 WL 的 Pareto；单网局部 HBT
  重分配收益 ≤0.004%（mor1kx），网序试验总 WL −0.051%；全局 HBT 分配的
  固定候选空间上界很小。
- `docs/paper4/maze_runtime.md`：bp maze 段落计时；惰性播种、extendPath
  成员测试两个精确加速；pin-batch 以 WL 换时间（默认关闭）。
- `docs/paper4/gpu_maze_probe.md`：GPU 全网格/单源 A* 与启发式保持 A* 的
  探针结论（GPU 全图搜索慢于 CPU A*；真正的 GAMER 风格仅作为 T5 原型）。
- `docs/paper4/branch_summary.md`：各分支结果、失败实验与当前选型。

## 6. B0 空载重测（3 次，2026-12-08 20:06）

同一 B0 manifests（gpu_final_half）、同一 build-gpu、`-threads 1`、
detailed 批次已结束后的空载机器，3 次 × 七案例，全部 SUCCESS：

| 运行 | 七案例 routing_total 合计 (s) |
| --- | ---: |
| run1 | 198.15 |
| run2 | 195.83 |
| run3 | 196.69 |
| **中位数** | **196.69（范围 195.83–198.15，±1.2）** |

逐案例中位数：aes 3.11、tinyRocket 6.35、ethmac 6.58、mor1kx 21.09、
jpegencode 34.42、ariane 44.81、bp 80.83。

说明：

- 原记录的 206.33 s 是 2026-12-08 05:12 的**单次**运行（当时机器并非
  完全空载）；同配置空载中位数是 **196.69 s**，相对 H3D 的 RT 比值应为
  ~1.83（按 206.33 算的 1.918 偏高）。论文/对比应使用该中位数并注明
  测试条件。
- 论文 RT 口径是 `routing_total_seconds`（router entry → final commit，
  不含 guide 输出）。因此 guide 输出线程数/审计日志只影响包含 guide 的
  process wall，不影响该 RT 指标；此前把 guide 并行折算进 total 的说法
  需按此口径修正。
- detailed 12,170,653 仍来自 05:12 那次运行的 guide；本次重测的 guide 与
  它只在 wall-clock 等长路径的个别网上有噪声级差异（配置相同）。
- **195.83 s（run2）的同一版本 detailed 验证已完成**：详细根
  `result-3/v4meetingdetail/b0_idle_run2`，七案例
  WL **12,170,909**、vias **5,647,110**、HBT 61,835，DRC 0、
  joint passed、geometry passed、provenance 通过，7/7；与 05:12 运行的
  detailed（12,170,653 / 5,647,160）差 +256 µm（+0.002%）/ −50 vias
  （−0.001%），质量逐位等价。per-case 数据见
  `result-3/v4meeting/baseline/root_run2/summary_h3d_files.json`；
  RT/H3D 均值 1.846。**论文可直接采用这对自洽数：195.83 s +
  12,170,909 / 5,647,110 / 61,835。**
- 数据：`result-3/v4meeting/baseline/run{1,2,3}_<case>/` 与
  `result-3/v4meeting/baseline/root_run2/`。

正式对比一律以该重测 B0 为基线，不再跨历史分支拼接数字。

**2026-12-09 更新（候选，不替换本基线）：** `v4time`（`81cba1b`）把
`seed_seconds` 从 5 s 改为 0.5 s，已完成七案例详细验证：**175.394 s +
12,170,094 / 5,646,320 / 61,827（7/7，DRC 0）**，相对 B0 时间 −10.4%、
WL/vias/HBT 各低约 0.01%。在用户确认采用之前，B0 仍是冻结基线；候选
数据与逐案例表见 `docs/v4meeting/runtime_v4time.md` §4 与
`docs/paper4/branch_summary.md` §11。

**2026-12-11 更新（已验证，追加）：** `v4time-par` @ `dc6a564` 在
164.406 s 组之上消除提交路径冗余检查，空载 GR **159.860 s**；配套
详细验证 7/7、DRC 0，detailed **12,169,975 / 5,645,311 / 61,827**。
相对 164.406 组时间 −2.8%，WL/vias 在 0.02% 噪声内，HBT 相同；
相对 H3D 空载为 RT 1.850×、WL −3.33%、vias −4.25%、HBT −21.39%。
数据：`result-3/v4time/root_opt2/` + `detail_opt2/`。在用户确认前
不覆盖已发布的 164.406/195.83 数据。
