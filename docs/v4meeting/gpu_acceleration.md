# v4meeting：GPU 与运行时加速（T1/T2 首轮）

## 1. T1：增量 GPU 最近引脚选择

### 实现

- `GpuSelect` 新增按**稳定 access-point id** 维护的每 AP 最近缓存
  `(距离², 树索引)`；`queryIncremental` 只扫描自上次增量查询以来新增的树
  节点，与缓存合并。树单调增长且新节点索引更大，等距时保留旧（更小）
  索引，因此结果与全树扫描**逐位相同**。
- `SparseMaze` 为每个 AP 分配稳定 id（跨 pass 不变），每 pass 上传当前
  活动 AP 子集并调用增量查询；开关
  `jdag_maze_gpu_select_incremental`（默认关闭）。
- 新增 `jdag_maze_gpu_select_check`（默认关闭）：每轮增量查询后立即做一次
  全树扫描并逐项比较，不一致即抛异常。

### 验证

1. 独立确定性测试 `experiments/gpu_maze_probe/gpu_incremental_test.cu`：
   96 引脚、240 轮、树增长到 8,844 点，并逐步收缩活动引脚集；每轮
   **增量 == 全扫描 == CPU 暴力**（平局规则相同）→ PASS。
2. 真实 bp 全流程（`jdag_maze_gpu_select_incremental=true` +
   `check=true`）：SUCCESS，**逐轮 0 mismatch**；WL 4,240,466.7 / vias
   1,215,249 / HBT 17,647，与 B0 的 4,240,460.4 / 1,215,257 / 17,647
   在 run-to-run 噪声内。

### 效果（bp，同负载背靠背 A/B，均关 check）

| arm | select (s) | search (s) | total (s) | WL |
| --- | ---: | ---: | ---: | ---: |
| 全树扫描（B0 路径） | 12.15 | 43.08 | 102.35 | 4,240,466.7 |
| 增量查询 | 12.35 | 41.08 | 97.04 | 4,240,466.7 |

**增量不省时**（select 差值在噪声内，total 差来自 search 波动）。原因：
select 阶段的主要成本不是全树扫描，而是每 pass 的固定开销（活动 AP 集
上传、kernel launch、最近数组回传）与 CPU 侧对每个活动 AP 的精确打分；
巨网每 pass 重扫全部未连接引脚，整体是 O(pins²) 的打分工作。

### 结论

按"稳定收益才集成"的规则：**增量查询保留为默认关闭的实验选项**，生产
路径继续用全树扫描。T1 的负结果说明：select 的进一步优化必须减少
**打分次数/每次打分成本**，而不是树扫描。

## 2. T2：树顶点 center 重复计算（精确，小收益）

`indexVertex` 已经计算并存储了每个树顶点的 bonded center（R-tree 与
GPU 树都用它），但选择循环每 pass 又对返回的树索引重新调用
`graph.center(q)`。新增 `indexCenters` 缓存，GPU/CPU 两条选择路径直接
读缓存，语义逐位不变。

bp 同负载 A/B：select 12.15 → 11.59 s（约 −4.6%，处于 ±5% 噪声内，非
显著）；增量臂 12.35 → 12.12 s。保留该缓存（只减重复计算、无风险），
但不计入已验证的时间收益。

## 3. 后续

- select 的真实大头是 O(pins²) 贪婪打分。可选项：pin-batch（已实测以
  WL 换时间，默认关闭）、增量活动集维护（减少每 pass 重建），或把
  "每 AP 精确打分"改成"GPU 近似排序 + 少量 CPU 精评"（需保证选择等价）。
- 运行时主项仍是 maze search（bp 35–42 s）。下一步结合 H1/Stage 4 的
  net 选择与局部重构，避免对全部网重复搜索。

## 4. GAMER 风格 sweep 与真实巨网任务对比（2026-12-08 晚）

### 4.1 sweep 原型

见 `experiments/gpu_maze_probe/gpu_sweep.cu` 与
`docs/paper4/gpu_maze_probe.md` 的新增章节：交替 via/X/Y prefix-min
扫描在 484×484×7 合成网格上，均匀权重 39 轮精确、0.0154 s（CPU A*
0.0179 s）；随机权重 128 轮 0.0563 s（CPU A* 0.4033 s）。**之前的
label-correcting / block-per-search GPU A\* 是用错了算法**，GAMER 的
sweep 才是对的。

### 4.2 真实任务导出

新增默认关闭的导出（`jdag_maze_export_dir/max/min_pins/skip/min_l1`）：
在 `SparseMaze::grow` 的搜索点把目标 die 的真实代价面（每条 wire/via
边的 `stepCost`）、源树顶点、目标引脚、掩码与启发式参数写成二进制任务。
bp net 587 的后期巨网 pass（源树 707–750 顶点）导出 10 个，
每个 ~17.6 MB。

### 4.3 CPU A* vs GPU sweep（同一任务/代价）

| 任务 | 源树 | CPU A* 扩展 | CPU A* 时间* | GPU sweep | 代价 |
| --- | ---: | ---: | ---: | ---: | --- |
| 10 个 pass | 707–750 | **4–49** | 0.012–0.014 s | 0.0008–0.0012 s（2–3 轮） | **10/10 相同** |

\\* 独立对比程序的朴素 A*（每次分配 1.6M 的 g 数组）；生产 SparseMaze
用复用 workspace，实际每 pass 搜索约 0.25 ms（bp search 35.1 s / 142k
passes）。

### 4.4 结论：GPU 迷宫搜索在本 flow 没有净收益

- 生产的巨网搜索本身**很小**：A* 只扩展 4–49 个节点（强启发式 + 最近
  引脚选择让每次目标就在树附近）；
- GPU sweep 虽精确，但每任务开销（~0.8 ms，含 17 MB 代价面传输）≥ 生产
  CPU 每 pass 搜索（~0.25 ms）；代价面按 attempt 缓存后约 0.2–0.4 ms/pass，
  仍是 wash；
- 合成网格上 sweep 的 1.16×/7× 优势**不传导**，因为生产查询太小；
- 因此 **GPU 迷宫搜索方向关闭**（保留原型与数据，不再投入集成）。

### 4.5 真正的 GPU 机会：最近引脚选择的“全打分”

bp 的 select 10.2 s（七案例约 25 s），T1 已证明瓶颈不是全树扫描，而是
CPU 侧对每个 active AP 的 O(pins²) 打分（L1 + layerDistance）。当前 GPU
只返回最近树索引；下一步把 per-AP 打分与 per-pin 归约也放到 GPU（层距离
14×14 常量表、树中心缓存、稳定 AP id），预计 select 10.2→~2 s
（七案例 ~25→~6 s，总时间 ~196.7→~178 s）。**该估计尚未验证**，是下一
个实验；若也无效，GPU 在本 flow 只剩已集成的选点加速。
