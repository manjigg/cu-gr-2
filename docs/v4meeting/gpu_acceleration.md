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
