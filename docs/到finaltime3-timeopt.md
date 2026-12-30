# 时间优化总结：F2F-JDAG 如何从多倍耗时降到 62.657 s

## 0. 结论速览

当前 `finaltry-time3` 分支（源码提交 `8769770`，文档提交 `494fd12`）的最终时间优化结果。本文档只描述这一版代码；不包含后来 `finaltry-time4` 上的混合局部路由/严格迷宫精修实验代码。

- **B 阵列 W 组 10 轮总体布线**：
  - min / median / mean / max = **62.657 / 65.072 / 64.950 / 65.963 s**
  - 70/70 SUCCESS，0 overflow，0 unrouted，HBT 每轮均为 61,175
- **W_r6（62.657 s）完整详细布线**：
  - 7/7 PASSED，DRC 0，joint connectivity / geometry / provenance 全部通过
  - detailed WL 12,192,065 µm，vias 5,644,613，HBT 61,175
- **相对 finaltry-time2 B 阵列 B_r7（85.816 s）**：约 **−27%**
- **相对 finaltry-time3 早期 v2 的 80.755 s**：约 **−22.4%**

最重要的结论：

> **主算法没有改变。** 仍然是 paperV4 的 F2F-JDAG：统一 bonded 坐标、统一 wire/via/HBT 资源账本、portal 嵌入 DAG + BS-JDP、严格容量三维稀疏迷宫、事务提交/回滚与 legal-by-construction。时间下降来自：
>
> 1. 搜索预算和工作流的合理配置；
> 2. 保持路由判定等价的 Stage 3 迷宫/资源账本热路径优化；
> 3. 最近点选择、索引和容器的数据结构优化；
> 4. 快照、提交、校验和 guide 输出的冗余开销削减。

> 计时口径说明：当前 62.657 s 是 `routing_total_seconds`（路由入口到最终合法提交），不包含输入导入与 guide 文件写出。它是 **7 个 case 的 `routing_total_seconds` 之和**，每个 case 单线程（`-threads 1`），Stage 1/2/3 均在各自进程内单线程执行；7 个 case 是并行启动的独立进程，因此不是单进程串行 wall，也不是完整端到端 wall。W_r6 的 guide 输出阶段另行使用 `guide_output_threads=8`，约 20.0 s，但仍不计入 62.657 s；输入导入约 19.7 s；按历史端到端统计，route + import + result prep + guide output 约 104.1 s，7 case 并行 batch wall 约 41.4 s。历史 milestone 有的包含 guide 输出/wall，因此跨分支比较时要注意口径差异。最终 B 阵列可比口径主要为 B_r7 85.816 s → W_r6 62.657 s。

---

## 0.1 最有效的时间缩减方法（重点）

如果只问“**哪一项最有效**”，答案要分两个层次：

- **如果允许改预算/搜索工作量**：最有效的是 **压缩 Stage 1/2 预算并让 Stage 3 接管主要布线**。它带来的是数百秒级的下降（`paperV4` final 1,096 s → v2 373 s；Stage 1 seed 5 s → 0.5 s 单次又省约 20 s），但严格来说这是配置/流程收敛，不是纯代码优化。
- **如果限定在“保持路由判定等价的代码优化”**：最有效的单项是 **Stage 3 惰性播种（lazy source delivery）**。它在 `v4try` 阶段把七案例总时间从 313.44 s 降到 262.59 s（−50.85 s，−16.2%），bp 单案例 167.64 → 125.76 s，其中 bp 播种段从 35.87 s 降到 1.29 s、树点 push 从 3.41 亿降到 5.1M。

按“收益大小 + 作用机制”排序如下：

| 排名 | 优化类别 | 直接证据 | 为什么有效 | 性质/代价 |
|---:|---|---|---|---|
| 1 | **Stage 1/2/3 预算与工作流收敛** | `paperV4` final → v2：1,096 → 373 s；Stage 1 seed 5 → 0.5 s：195.8 → 175.4 s；Stage 2 关闭（约 0 s） | 早期大部分时间花在 Stage 1/2 和长预算搜索上；实际最终质量主要取决于 Stage 3。把 Stage 1 压成短 seed、关掉 Stage 2、让 Stage 3 接管剩余网，直接削掉最大的绝对时间块 | 最大绝对收益，但属于**预算/配置收紧**，不是严格等价代码优化；需质量/详细验证确认预算落点可接受 |
| 2 | **Stage 3 惰性播种（lazy seeding）** | `v4try`：总 313.44 → 262.59 s（−16.2%）；bp 167.64 → 125.76 s；bp 播种 35.87 → 1.29 s；push 341.2M → 5.1M | Stage 3 每连接一个引脚都要从整棵树找最近点；旧实现每 pass 把整棵树的全部顶点 push 进 A* 堆，对巨网是 O(pins × tree_vertices) 的重复工作。惰性播种按目标框外 L1 shell 投放源点，未投放顶点满足 f 下界，**弹出顺序完全不变** | **最大单项精确代码优化**；几乎不改变常数项，直接消除渐进冗余，风险低，收益大 |
| 3 | **最近引脚选择加速（历史 GPU 试验；最终精确 CPU 增量缓存）** | `v4trysoon` GPU 质量：总 262.59 → 233.43 s（−29.16 s，−11.1%）；bp router 125.76 → 93.20 s；bp select 45.21 → 10.82 s | Stage 3 每个新引脚都要对未连接引脚做最近树点扫描；树很大时这是最大的单段之一。历史 `v4trysoon` 用 GPU kernel 并行扫描高扇出网；**最终 `finaltry-time3` 不再调用 GPU kernel**，改由 CPU 精确增量维护每个 access point 到树的最小距离（树只增长，距离只减不增） | GPU kernel 仅用于历史阶段 A/B；最终 `finaltry-time3` 中 `GpuSelect` 只做初始化/门控，实际选择是 CPU 缓存保持平局最小索引；W_r6 的 62.657 s 不是 GPU 计算加速结果 |
| 4 | **A* 工作区/堆/内联（`finaltry-time2`）** | `finaltry-time2`：106.948 → 87.036 s（min，−18.62%）；10 次中位 111.621 → 89.957 s（−19.4%）；bp 仍占主体 | 惰性播种和选择扫清后，剩余时间集中在数百万次 A* 扩展的**每次扩展固定成本**：标签 40→16 字节降低缓存/内存带宽，4-ary 堆减少比较/堆高，消除每次扩展的 JSON 配置查找，内联 `stepCostStage3`/`wireUm`/`neighbors` 等，提交和路径校验去 map 分配 | 精确热路径优化；收益稳定但依赖 Stage 3 占比高（当前 80.94%）；继续压常数项的边际收益递减 |
| 5 | **资源账本/事务/快照/校验去重（`finaltry-time` + `finaltry-time3`）** | `finaltry-time`：126.85 → 106.948 s（min，−15.7%）；`finaltry-time3` W_r6：同分支早期 v2 U_r9 80.755 → 62.657 s（−22.4%）；其中 commit 9.17 → 3.52 s、validation 2.20 → 1.33 s、save_best 2.15 → 1.02 s | 每次提交/替换/快照/校验都会触及全部资源或全部网：dense mirror 取代 map 查询，增量 `saveBest` 只复制变化指针，`replacePrepared` 去掉重复全量 GridGraph demand 发布，Stage 3 延迟 GridGraph 同步，关闭生产 JDAG 的全局 reverse-owner index，`normalizeRoute` 扁平邻接，validate 跳过已验证的邻接构建 | 每项 1–2 s 级，但网数达几十万时累积显著；关键是保证账本/快照/输出语义完全一致 |
| 6 | **内存布局/索引/缓存（`finaltry`、`finaltry-time3`、`v4time` 等）** | `finaltry` quadratic R-tree + fast path：126.85 s（10 次 min），中位约 137.5 s；`finaltry-time3` W_r6 的 `maze_seconds` 49.625 → 41.762 s（−7.86 s）；`v4time-stage3` publish skip + dense line：175.4 → 164.4 s | A* 内层访问极频繁：`thread_local` 复用 buffer、generation stamp 避免每次 maze 清空 grid 数组、惰性构建 R-tree/小树线性扫描、过滤掉 off-line 邻接边、严格容量快速代价、预计算 cell center/wire length、`small_vector` 避免堆分配。共同作用是减少 cache miss、分配和内存访问 | 分散但稳定；多数属于常数因子优化，需要保持语义精确一致（有确定性哈希/测试保护） |
| 7 | **guide 输出并行** | guide 阶段 47.8 s → 20.5 s（同内容逐字节一致） | guide 按网独立，按块并行生成、按网序写回 | **只改端到端 wall，不属于 `routing_total_seconds`**；不能算进 62.657 s 的核心路由时间，但工程交付端到端时间有效 |

### 0.1.1 为什么 Stage 3 的这几项收益最大

当前 W_r6 的时间结构是关键：

- Stage 3 占 `routing_total` 的 **80.94%**
- Stage 3 内 `maze_seconds` 占核心时间的 **66.65%**
- Stage 1 只占 5.62%，Stage 2 为 0

因此，**对 Stage 3 迷宫做一次比例削减，收益会被整体放大；对 Stage 1/2 做同等比例的削减，对总时间影响有限**。

Stage 3 的主要重复工作按演进顺序是：

```text
每次连接一个引脚：
  1. 选最近未连接引脚      → 旧：R-tree 扫描全部未连接引脚；后（最终）：精确 CPU 增量缓存（历史 GPU 试验仅作背景）
  2. 把当前树的源点放入堆    → 旧：push 全部树顶点（3.41 亿次）；后：按 shell 惰性投放（5.1M 次）
  3. A* 弹出/扩展/查邻居     → 旧：配置查询、map/哈希、R-tree 索引、全量合法性；
                              后：4-ary heap、dense/generation stamp、过滤邻接、内联/快速容量
  4. 把新路径并入树并校验    → 旧：O(tree) set_difference + 重验证；后：tree.count + 增量 extendPath
  5. 提交/替换/快照         → 旧：全量 GridGraph 同步、map/节点分配、全量快照/校验；
                              后：延迟同步、dense mirror、指针增量快照、小容器、扁平邻接
```

这五类正好对应表中第 2–6 名的收益来源。换句话说，**最有效的不是某一个“神奇算法”，而是先找到占时间 80% 的 Stage 3 中重复次数最多、且不改变搜索结果的 2–3 个瓶颈，按渐进复杂度 → 数据布局 → 事务/IO 的顺序逐个消除。**

### 0.1.2 一次性效果最大的三项（按实际历史数据）

如果按“单项改动在实测中直接带来的下降”排序：

1. **预算/工作流收敛**：绝对量最大（`paperV4` 1,096 → 373 s），但属于配置收敛，不属于等价代码优化；
2. **惰性播种**：精确代码优化中最大，单项约 **−16.2%**（313.44 → 262.59 s），bp 播种段 35.87 → 1.29 s；
3. **最近点选择加速（历史 GPU 试验；最终精确 CPU 增量缓存）**：历史 `v4trysoon` GPU 质量模式约 **−11%**（262.59 → 233.43 s），bp select 45.21 → 10.82 s；最终 `finaltry-time3` 改为 CPU 精确增量缓存，**不调用 GPU kernel**；
4. 后续 `finaltry-time`、`finaltry-time2`、`finaltry-time3` 分别再带来约 −15.7%、−18.6%、−22.4%（10 次最小样本/同分支早期 v2 对比），属于“多项 1–10 s 级优化的累积”。

### 0.1.3 一句话总结

> **如果问整个项目最有效的时间缩减方法：第一是收敛预算/工作流，第二是 Stage 3 惰性播种，第三是最近点选择加速；如果问最后从 85 s 压到 62 s 靠什么，则是 A* 工作区压缩 + 4-ary heap + 消除每扩展配置查询 + dense/缓存/线程局部复用（单线程内的缓冲复用，不是多线程并行）+ 提交/快照/校验/旧账本同步去重的组合。它们共同的原则是：不改变任何路由判定，只消除重复搜索、重复同步和重复分配。**

---

## 0.2 时间优化能提炼出的论文创新点与定位

### 0.2.1 先给结论

**时间缩减本身不足以单独充当论文的主创新点，但可以提炼成一个有算法证明 + 系统不变量 + 完整消融的次级贡献。**

要避免两种不严谨写法：

1. **不要把“1,096 s → 62.657 s”全部归因于算法或代码优化。**  
   其中最大的一段是预算/流程收敛（长预算发布配置 → 短 seed、Stage 2 关闭、Stage 3 接管），不是严格等价优化。审稿人一旦追问“同预算/同质量/同阵列下的 A/B”，夸大的倍数会被质疑。
2. **不要把 PGO/LTO、GCC 参数、guide 输出并行、常规容器替换当作核心创新。**  
   这些要么无稳定收益，要么只改善端到端 wall（不计入 `routing_total_seconds`），要么属于标准工程优化。

正确做法是把时间优化中**真正有方法性、可证明、可迁移、且保持结果精确等价**的部分提炼出来，作为论文的 **scalability / exact implementation framework** 贡献，而不是取代原来的 F2F-JDAG 主贡献。

### 0.2.2 当前论文的主贡献与时间优化的关系

当前最稳的论文主线仍是：

1. **主贡献 1**：F2F 3D 统一 wire/via/HBT 严格容量资源模型 + legal-by-construction。
2. **主贡献 2**：BS-JDP 精确 Die-Layer-HBT 联合决策。
3. **主贡献 3**：严格容量三维稀疏迷宫 + 事务提交/回滚，并完成 7/7 detailed DRC 0 验证。
4. **主贡献 4（本时间优化可补充/强化）**：**精确等价的三维严格容量迷宫运行时框架**：让上述模型和搜索能实际处理约 26 万网、数千万次 A* 扩展而不改变任何路由判定。
5. **分析贡献**：二维 RSMT 下界、3D 实现溢价、跨 die/巨网结构分析、HBT 与搜索边界量化。

时间优化的字数不必最多，但能回答审稿人一个很实际的问题：

> “你们的严格容量三维搜索在十多万到二十多万网的工程上到底跑不跑得动？是不是靠调大预算才得到质量？”

回答就是：**不靠改变算法，而是靠可证明精确等价的状态压缩/惰性化/缓存/事务机制，把 Stage 3 的重复工作削掉。**

### 0.2.3 最有创新味道的三个点

#### 点 1：Stage 3 精确惰性播种（最像算法贡献）

**建议标题/命名词**：Exact lazy source delivery for incremental multi-source A* Steiner growth / 精确惰性源点投放。

**问题**：  
Stage 3 每连接一个引脚，都要从当前已生成树出发进行多源 A*。原始实现每 pass 把整棵已生成树的全部顶点作为 g=0 源点放进堆；对巨网，这相当于把大量永远不会被弹出的树点反复入堆，复杂度近似 O(pins × tree_vertices)。

**方法**：  
维护一个覆盖目标框的 L1 半径 `R`，只投放距离目标框 `≤ R` 的树顶点；未投放树顶点到目标框的 L1 距离都 `> R`，其 `f = g + h` 严格大于 `R * distancePrice`（启发式还包含非负层链下界）。因此只要堆顶 `f ≤ R * distancePrice`，任何未投放源点都不可能被优先弹出；当堆顶超过下界时再扩大 `R` 投放下一圈。

**可证明性质**：

> **引理（惰性播种的精确性）**：该算法产生的堆弹出序列、路径选择与 tie-breaking 和一次性投放全部树顶点的 A* 完全相同；只减少不会被弹出的源点入堆。

**实测收益**：

- bp 树点 push：341.2M → 5.1M（约 67×）；
- bp 播种时间：35.87 s → 1.29 s；
- bp maze：128.26 s → 84.35 s；
- `v4try` 总时间 313.44 → 262.59 s（−16.2%），且路由结果保持一致。

**为什么值得写**：它不只是“代码更快”，而是一个有下界证明、可迁移到其他增量多源 A* / Steiner growth 的精确搜索优化。

#### 点 2：单调树增长下的精确增量最近点缓存

**建议标题/命名词**：Monotone incremental nearest-terminal selection with exact tie preservation。

**问题**：  
Stage 3 每一步要从未连接引脚中选“离当前树最近”的目标引脚。树不断增长，原始实现每 pass 都要对所有未连接引脚做一次最近树点查询（R-tree/暴力扫描）；对高扇出网，这部分曾是 Stage 3 最大开销之一。

**方法**：  
树只会增加顶点，不会删除；因此每个 access point 到树的最小距离单调不增。维护每个 access point 的：

- 当前最近树顶点索引；
- 当前最小平方距离；
- 精确 tie 标志。

每次新增一条路径，只用新路径上的顶点更新所有 access point 的最近距离/最近树顶点记录；当距离相等时按最小树索引选择，保持与原 R-tree/暴力查询完全一致的 tie-breaking。

**可证明性质**：

> **引理（单调增量缓存的精确性）**：在增量树模型下，缓存值与完整重算的最近树顶点距离及最小索引 tie 完全一致；因此每个目标引脚的选择与原始扫描相同。

**实测收益**：

- 历史 `v4trysoon`：GPU kernel 选点的 bp select 段约 45.21 s → 10.82 s；GPU 质量阶段总时间 262.59 → 233.43 s（−11.1%，历史数组/预算口径）；
- 最终 `finaltry-time3`：不再调用 `GpuSelect::query()` / `queryIncremental()`；GPU 相关代码只保留 `GpuSelect` 构造/`ok()` 作为高扇出分支的 gate，实际选点由精确 CPU 增量缓存完成；
- 在最终代码中与惰性 R-tree、小树线性扫描、2-pin 跳过索引一起使用。

**为什么值得写**：利用“树只增不减”的单调性，把重复全局最近点查询变成精确增量维护，是明确的算法数据结构洞察。

#### 点 3：严格容量资源账本的事务性状态虚拟化

**建议标题/命名词**：Exact transactional ledger virtualization for strict-capacity 3D routing。

**问题**：  
严格容量 F2F 路由需要同时维护 wire/via/HBT 资源账本、owner、需求、合法性和快照。每根网提交/替换/校验/快照都可能触及全网格或全部资源；当网数到 26 万、资源交互数百万时，这些“非搜索”操作会成为主要常数成本。

**方法**：

- `usedDense` 精确稠密镜像，使 `pressured()`/容量/溢出查询从哈希/map 变成 O(1) 数组读取；
- 生产 JDAG 关闭全局 reverse-owner index，只为当前 over-capacity 资源维护局部 `pressureOwners`；
- Stage 3 延迟 GridGraph wire demand 同步，Stage 3 结束时 `synchronizeGridDemand()` 统一写入并清 `deferredWire` stale 值；local pattern 在 Stage 3 前仍保持正常同步，避免破坏 PatternRoute；
- `shared_ptr<Route>` 快照 + `saveBest()` 只复制 `prepared` 指针变化的网；
- 提交/替换路径合并循环、指针槽、`small_vector<OwnerList,2>`，减少 map/节点分配；
- `PreparedRoute` 复用、demand 向量稳定排序和 `extendPath` HBT 快速跳过；
- `normalizeRoute` 扁平排序邻接 + 小向量，保持与旧 leaf-pruning/union-find 相同的最小 Steiner 子树，异常才回退慢实现。

**可证明/可验证性质**：

- `usedDense` 与 `used` 镜像不变量（代码中有 `usedMirrorMismatches` 检查）；
- 事务提交/回滚/替换保持严格容量与所有权不变量；
- 延迟同步前后账本/GridGraph 一致；W_r6 的 7/7 detailed provenance 校验通过；
- 确定性对照中优化前后 route/guide 哈希一致。

**实测收益**：

- `finaltry-time`：126.85 → 106.948 s（10 次最小，约 −15.7%）；
- `finaltry-time3`：同分支 v2 `U_r9` 80.755 → `W_r6` 62.657 s（−22.4%）；
  - `commit_seconds`：9.166 → 3.519 s；
  - `validation_seconds`：2.200 → 1.330 s；
  - `save_best`：2.152 → 1.020 s；
  - `maze_seconds`：49.625 → 41.762 s。

**为什么值得写**：这是将严格资源账本的“正确性不变量”和“可扩展实现”结合的部分，能支撑论文主张：**strict-capacity 3D routing 不仅正确，而且在真实规模上可行，不靠放宽容量约束。**

### 0.2.4 其他优化的定位

| 优化 | 论文中的合适定位 |
|---|---|
| A* 工作区 40→16 B、4-ary heap、内联、消除每扩展 JSON 查询、dense capacity cache | **标准但重要的 exact hot-path engineering**；放在实现/消融小节，不要单独当新算法 |
| generation stamp、thread_local 复用、惰性 R-tree、small tree linear scan、过滤 off-line 邻接、`stepCostStage3Strict` | **cache-aware exact implementation**；与点 3 一起作为“可扩展严格迷宫引擎”的组成 |
| Stage 1 预算减半/0.5 s、Stage 2 关闭 | **budget/workflow convergence**；明确与算法优化分开，不能包装成新算法 |
| guide 输出并行、关闭审计日志 | **end-to-end wall / IO 优化**；不计入 `routing_total_seconds`，只能作为工程交付说明 |
| PGO/LTO/`-march=native`、直接跳过 `normalizeRoute`、pin-batch/multi-target、并行 Stage3 初版 | **负面结果/背景实验**，不进入创新点；跳过 normalizeRoute 还会改变 WL/vias，必须说明已回退 |

### 0.2.5 论文中建议的表述方式

建议不要写：

> “我们通过优化把时间从 1,096 s 降到 62.7 s，实现了 17× 加速。”

建议写成：

> “在不改变任何路由判定和严格容量合法性的前提下，我们提出了一个面向统一严格资源账本的三维稀疏搜索运行时优化框架：包括带下界证明的惰性源点投放、基于树单调性的精确增量最近点缓存、以及事务性资源账本状态虚拟化。该框架在 B 阵列上把核心路由时间从 85.816 s（finaltry-time2 B_r7）降至 62.657 s（−27%），同时保持 70/70 SUCCESS、0 overflow、0 unrouted 以及 7/7 detailed DRC 0。相较早期长预算配置的整体时间下降还包含预算/流程收敛，本文在实现加速部分只对同口径的精确等价优化作归因。”

更学术化的三条贡献表述：

1. **Exact lazy source delivery**：对增量多源 A* Steiner growth 给出可证明保持弹出顺序的源点惰性投放，显著消除巨网重复播种（bp push 341.2M→5.1M）。
2. **Exact monotone incremental nearest-terminal cache**：利用树增长单调性维护最近引脚距离与确定性 tie，消除重复全局查询。
3. **Transactional resource-ledger virtualization**：以精确 dense mirror、延迟 GridGraph 同步、局部 owner 维护和指针快照实现严格容量搜索的低开销状态管理，并保持账本/合法性不变量。

### 0.2.6 要说服审稿人还需要什么证据

时间优化作为次级贡献时，最有说服力的是 **同口径 A/B + 结果等价证明**，而不是只给里程碑表：

| 论点 | 已有证据 | 建议补充的干净实验 |
|---|---|---|
| 惰性播种精确等价且高效 | bp push 341M→5.1M，播种 35.87→1.29 s，总体 313→262 s | 同一 B 阵列、同一固定 Stage1 路由/预算下开/关 lazy seeding 对照；逐网 route/guide 哈希或 WL/via/HBT 完全相同 |
| 增量最近点缓存精确且高效 | 历史 GPU/CPU 选择对比、确定性 hash 对照、最终 W_r6 结果 | 关闭 cache 的 CPU 版本 vs 开启 cache，记录 select 段/总时间与输出哈希；另做一次 CPU-only 构建 vs CUDA 构建的 W_r6 对照，确认 gate 分支不引入差异 |
| 账本虚拟化保持不变量 | `usedMirrorMismatches`、W_r6 detailed provenance/DRC、70/70 SUCCESS | 分项开关：dense mirror、defer GridGraph sync、owner index off、incremental snapshot 的消融时间与结果等价 |
| 整体收益不是预算造成 | W_r6 具体阶段时间、finaltry-time2/3 同算法版本对比 | 明确区分 budget milestone 与 code milestone 的表格；不要用不同预算的长窗口数字夸大代码倍数 |

### 0.2.7 结论

- **可以提炼创新点，但要放在正确的位置**：作为“精确等价的可扩展严格容量三维布线实现框架”是成立的、有证明、有数据、有详细验证支撑的 **secondary contribution**。
- **不能把它包装成取代原算法的主创新**：主故事仍然是统一严格容量资源模型 + BS-JDP + 严格容量三维稀疏迷宫 + legal-by-construction + 7/7 detailed 验证 + 3D 实现溢价分析。
- **最值得写的三个技术点是**：精确惰性源点投放、单调增量最近点缓存、事务性资源账本状态虚拟化；A* 堆/内联/容器/缓存等作为辅助工程和消融即可。

---

## 0.3 单线程、GPU 与并行的准确口径

### 0.3.1 核心布线是 CPU 单线程

- W_r6 每个 case 的启动命令都是 `route -threads 1`；Stage 1/2/3、`SparseMaze` A*、提交/替换、校验均在**单线程**内执行。
- 62.657 s 是 7 个 case 各自的 `routing_total_seconds` 之和，不是单进程多线程结果。
- 7 个 case 之间是由实验 runner 作为 **7 个独立进程并行启动**；这属于进程级并发，不属于单个 case 内部多线程。
- 代码中虽保留多线程/Stage 3 并行批量的基础设施，但当前 B 阵列 manifest 与 `-threads 1` 配置没有启用；早期并行 Stage 3 试验出现慢或 `PARTIAL_ROUTE`，未进入最终配置。
- `thread_local` 缓冲（`lines`/`lineStamps`/`connectedFlags`/`MazeHeap` 等）是为了在**单线程内复用**内存、减少分配/清零，不代表在当前运行中使用多线程。

### 0.3.2 GPU 没有参与最近点/路径计算

- W_r6 记录二进制是带 CUDA 支持的 `build-gpu/route`（`/tmp/route_finaltry_time3_v9`，编译有 `CUGR_GPU_SELECT=ON` / `HAVE_CUDA_SELECT`），manifest 中 `jdag_maze_gpu_select=true`、`jdag_maze_gpu_select_min_pins=512`。
- 但最终 `finaltry-time3` 的 `SparseMaze.cpp` **没有调用** `GpuSelect::query()` 或 `GpuSelect::queryIncremental()`；没有启动 GPU kernel，没有 GPU 显存分配/拷贝或设备端距离计算。
- `GpuSelect` 对象构造时会调用 `cudaGetDeviceCount()` / `cudaSetDevice()` 做一次 CUDA 设备检查；`gpuSelect.ok()` 的结果只作为 `giantGpuPath` 的布尔 gate。`GpuSelect.cu` 被链接所以二进制里有 CUDA kernel 符号，但 W_r6 路由过程不会调用这些 kernel。
- 实际最近点选择全部在 CPU 上完成：
  - 多 pin 网：精确增量缓存 `accX/accY/accPoint/accState/accBestIndex/accBestDist/accTied`；
  - 需要时用 CPU `nearestVertex()`（R-tree）或小树线性扫描；
  - 平局按最小树索引；
  - `giantGpuPath` / `usedGpu` 是历史命名，分支内部仍是 CPU 计算。
- 注意：当 CUDA 构建且设备检查通过时，`giantGpuPath` 对 ≥512-pin 大网为 true，会走上述 CPU 缓存分支；纯 CPU 构建下该 gate 为 false，部分 tie 情况会走 `nearestVertex` fallback。因此如果要声称与 CPU-only 构建**逐位完全一致**，需要额外做 CPU-only A/B；但无论如何，W_r6 的 62.657 s **不是 GPU 算力加速结果**。
- 历史 `v4trysoon` 阶段确实调用过 CUDA kernel 做高扇出网最近点扫描（所以 262.59 → 233.43 s 的历史 GPU 质量数据属于另一套实现）；当前 `finaltry-time3` 已不再使用该 GPU kernel 选点路径。

### 0.3.3 其他线程使用位置（不属于 62.657 s 核心路由）

- **guide 输出**：W_r6 manifest `guide_output_threads=8`，按网并行生成 guide/components 后按网序写回；输出内容逐字节一致，guide 阶段约 20.0 s，**不计入 `routing_total_seconds`**。
- **后续 detailed 验证**：独立流程使用 `jobs=7`、`threads=8`（7 case × top/bottom），发生在 W_r6 路由结束之后，也不属于 62.657 s。

一句话总结：

> **62.657 s 的核心总体布线是 CPU 单线程结果；GPU 只做一次设备检查/门控，没有参与最近点或路径计算；多线程只出现在路由后的 guide 输出（8 线程）和后来独立运行的 detailed 验证中（jobs=7, threads=8）。**

### 0.3.4 GPU 实测结论（10 轮）

为了确认“如果真正把 GPU 近邻查询接回当前 `finaltry-time3` 是否还能更快”，做了一次临时 GPU 实测：

- 环境：4× NVIDIA A800 80GB；`build-gpu` 带 CUDA；临时补丁恢复了 `GpuSelect::query()` / `queryIncremental()` 的实际调用（补丁保存于 `result-3/finaltry_time3_v4/gpu_kernel_test.patch`；测试后源码已恢复，`build-gpu/route` 回到原始 `f9e1c6bb...` 二进制）。
- 正确性检查：aes 上开启 `jdag_maze_gpu_select_check=true`，GPU 增量查询与 GPU 全量扫描结果逐点一致。

**B 阵列 7-case 单轮对照**（其他 manifest/config 与 W_r6 相同）：

| 配置 | 7 case 总 RT (s) | 相对 W_r6 (62.657 s) | WL (µm) | vias | HBT | 状态 |
|---|---:|---:|---:|---:|---:|---|
| CPU 基线（W_r6） | **62.657** | — | 11,648,719.4 | 3,830,503 | 61,175 | 7/7 SUCCESS |
| GPU 全量查询 `GpuSelect::query` | **70.747** | **+12.9%** | 11,648,723.6 | 3,830,502 | 61,175 | 7/7 SUCCESS |
| GPU 增量查询 `queryIncremental` | **67.881** | **+8.3%** | 11,648,721.5 | 3,830,502 | 61,175 | 7/7 SUCCESS |

单轮逐 case（GPU 增量 vs CPU 基线）：aes 1.655 vs 1.310 s、tinyRocket 2.439 vs 2.380 s、ethmac 3.214 vs 2.460 s、mor1kx 5.895 vs 5.864 s、jpegencode 11.225 vs 12.129 s、ariane 15.010 vs 14.487 s、bp 28.442 vs 24.028 s。所有 case 均 SUCCESS、0 overflow、0 unrouted，WL/vias/HBT 与 CPU 基线基本一致（WL 差异在 2–4 µm 噪声级）。

**GPU 增量查询 10 轮 B 阵列结果**（`jdag_maze_gpu_select_kernel=true` + `jdag_maze_gpu_select_incremental=true`）：

| 轮次 | WL (µm) | vias | HBT | RT (s) |
|---|---:|---:|---:|---:|
| G_r1 | 11,648,708.90 | 3,830,502 | 61,175 | 69.311 |
| G_r2 | 11,648,708.90 | 3,830,502 | 61,175 | 67.184 |
| G_r3 | 11,648,652.20 | 3,830,526 | 61,176 | 71.088 |
| G_r4 | 11,648,721.50 | 3,830,502 | 61,175 | 66.994 |
| G_r5 | 11,648,721.50 | 3,830,502 | 61,175 | 66.324 |
| G_r6 | 11,648,721.50 | 3,830,502 | 61,175 | 66.868 |
| G_r7 | 11,648,721.50 | 3,830,502 | 61,175 | 67.328 |
| G_r8 | 11,648,719.40 | 3,830,503 | 61,175 | 67.650 |
| G_r9 | 11,648,717.30 | 3,830,503 | 61,175 | 67.467 |
| G_r10 | 11,648,721.50 | 3,830,502 | 61,175 | 68.286 |

- RT：min / median / mean / max = **66.324 / 67.397 / 67.850 / 71.088 s**；
- 70/70 SUCCESS、0 overflow、0 unrouted；HBT 9 轮 61,175，G_r3 为 61,176；
- 相对 CPU W 组 10 轮均值 64.950 s：**+4.47%**；相对 CPU W_r6 62.657 s：**+8.29%**。

**结论**：

> **当前 `finaltry-time3` 代码用真实 GPU kernel 做近邻查询反而更慢：GPU 增量 10 轮均值 67.850 s，GPU 全量单轮 70.747 s，而 CPU 基线 W_r6 为 62.657 s。**  
> 原因是 CPU 精确增量缓存只更新新增路径顶点，开销极小；GPU 需要按 pin pass 做 kernel launch/传输/同步，且只在 ≥512-pin 的巨网启用，抵消不了固定开销。因此 **62.657 s 的最优结果仍然是 CPU 单线程版本，不应归功于 GPU**。

数据目录：`result-3/finaltry_time4/gpu_inc_G_r1` ～ `gpu_inc_G_r10`、汇总 `gpu_inc_G_10run_summary.md`；GPU 探针输出 `gpu_kernel_inc_all`、`gpu_kernel_full_all`、`gpu_probe_bp_inc`、`gpu_probe_bp_full`、`gpu_probe_check_aes`。

---

## 1. 时间演进总表

下表按历史记录整理七案例总量（不同阶段的预算/阵列/计时口径略有差异，趋势以同阶段对比为准）。

| 阶段/分支 | 版本/提交 | 七案例 RT (s) | 主要来源 |
|---|---|---:|---|
| `paperV4` final | `6353f7d` | 1,096.43 | 长预算发布配置 |
| `paperV4` v2 | — | 373.65 | 预算收紧、dense maze |
| `paperV4try` cap10 | `c8bd029` | 313.44 | Stage-1 预算 cap + 基础优化 |
| `v4try` | `81e8534` + 工作区 | 262.59 | 惰性播种、路径校验查询等 |
| `v4trysoon` | `95ff5bd` + 工作区 | 206.33 | GPU 最近点、guide 输出并行、Stage 1 预算减半 |
| `v4meeting` B0 | `fa49fc1` | 195.83（空载重测） | 负载归一化重测 |
| `v4time` | `81cba1b` | 175.39 | seed 预算 5 → 0.5 s |
| `v4time-stage3` | 工作区 | 164.41 | publish skip + dense line membership |
| `v4time-par` | `dc6a564` | 159.86 | 消除串行提交冗余检查 |
| `v4hbt_cross` | `546dbe5` | 137.33（10 次最小） | 精确 select 下界剪枝 |
| `finaltry` | `f77c232` / 工作区 | 126.85（10 次最小） | quadratic R-tree、精确 fast path |
| `finaltry-time` | `47adc14` | 106.948（10 次最小） | dense mirror、增量快照、normalizeRoute 等 |
| `finaltry-time2` C 阵列 | `3d612fc` + `4cd2364` | 87.036（10 次最小） | A* 工作区压缩、4-ary heap、内联、提交合并 |
| `finaltry-time2` B 阵列 | `4cd2364`（B_r7） | 85.816（10 次最小） | 同上，公平 B 阵列 |
| **`finaltry-time3` B 阵列** | **`8769770`（W_r6）** | **62.657（10 次最小）** | **本轮热路径全面优化** |

早期 `paperV4` final → v2 的 1,096 → 373 s 主要来自预算/流程配置收紧；按同质量口径的代码级优化，`paperV4` v2 → `v4hbt_cross` 约 2.3–2.7×；`finaltry-time2` → `finaltry-time3` 在 B 阵列上又从 85.816 s 降到 62.657 s。

注：`v4trysoon` 行的 206.33 s 是历史加速质量模式（历史 GPU 最近点试验 + guide 输出并行 + Stage 1 预算减半的总 wall/历史配置）；§6.2 的 233.43 s 是历史仅 GPU 质量模式的对照表，两者不是同一实验口径，不能直接互相替代。最终 `finaltry-time3` 的 W_r6 不再调用 GPU kernel，见 §4.3。

---

## 2. 当前 62.657 s 的时间构成

W_r6 的阶段时间由 `routing_statistics.json` 统计：

| 项目 | 时间 (s) | 占 routing_total | 说明 |
|---|---:|---:|---|
| Stage 1 联合 DP seed | 3.521 | 5.62% | 每个 case 约 0.5 s deadline |
| Stage 2 portal DAG 重布 | ~0.00002 | ~0.00% | 当前 manifest `jdag_stage2_rounds=0` |
| Stage 3 严格容量三维迷宫 | 50.712 | 80.94% | 真正主体 |
| 其他 | 8.424 | 13.44% | 初始化、单 die local pattern、排序/快照等 |
| **routing_total** | **62.657** | **100%** | 不含 guide 输出/输入导入 |

其中 Stage 3 内部：

- **`maze_seconds = 41.762 s`**，占 `routing_total` 的 **66.65%**、占 Stage 3 wall 的 **82.35%**
- `commit_seconds = 3.519 s`（包含 Stage 1/local pattern/Stage 3 的提交）
- `validation_seconds = 1.330 s`
- `save_best = 1.020 s`

其他 8.424 s 组成：

- 初始化：3.012 s
- 单 die `local_pattern` 预处理：3.106 s（主要来自 bp）
- 预处理/网排序/快照等：2.306 s

所以当前主要瓶颈已经从“流程/提交/校验/输出常数项”收敛到 **Stage 3 A* 迷宫搜索本身**。

---

## 3. 第一阶段：预算与工作流收敛（千秒 → 百秒）

这一阶段不是换算法，而是把不必要的工作量削掉。

### 3.1 压缩 Stage 1 / Stage 2 预算

早期 `paperV4` 给 Stage 1/2/3 都留了很长预算。实际统计发现：

- Stage 1 的候选 DAG/联合 DP 对大量网来说很快能给出初解，但没有必要在每根大网上花完整时间；
- Stage 2 在当前 B 阵列配置中直接关闭（`jdag_stage2_rounds=0`），时间约等于 0；
- 流程最终变成：**Stage 1 只做 0.5 s 的短 seed，主要工作交给 Stage 3 严格容量迷宫**。

收益：

- `paperV4` final → v2：1,096 → 373 s（主要是预算/配置收紧）；
- `v4time` seed 预算 5 → 0.5 s：195.8 → 175.4 s；
- 最终 W_r6 Stage 1 总计只有 3.521 s，占 5.62%。

### 3.2 Stage 3 的预算/任务分配

当前 manifest 中 Stage 3 的时间预算按设计规模配置，Stage 1 只负责前置的小规模初解；绝大部分网由 Stage 3 的严格容量稀疏迷宫完成。这个调整没有改变最终路由质量（W 组 70/70、HBT 61,175 稳定）。

### 3.3 预算调整的代价

预算不能无限压：

- Stage 1 太短会让更多网落入 Stage 3，Stage 3 A* 更慢；
- 当前 0.5 s 是经过实测的平衡点；
- 质量在 W 组 10 轮内稳定，且 W_r6 已完成完整 detailed 验证。

---

## 4. 第二阶段：Stage 3 迷宫与热路径优化（百秒 → 百秒出头）

### 4.1 惰性播种（lazy source delivery，精确优化）

**问题**：原来每连接一个引脚，都会把已生成树的全部顶点一次性作为 A* 源点塞入堆。bp 巨网 early 版本累计约 **3.41 亿次**源点 push；大量树点距离目标框很远，根本不会被弹出。

**改法**：按目标框外扩 L1 半径 `R` 分壳投放树顶点：

- 任何未投放树点到目标框的 L1 距离都 `> R`，其 `f = g + h` 严格大于 `R * distancePrice`；
- 只要堆顶 `f` 不超过该下界，未投放源点不可能改变弹出顺序；
- 当堆顶超过下界时再扩大 `R` 投放下一圈。

**为什么合法**：该下界保证 A* 弹出序列和完全播种时一致，包括 tie-breaking；因此**不是近似**。

**收益**：

- bp 树点 push：3.41 亿 → 约 510 万；
- 播种时间：35.87 s → 1.29 s；
- bp maze：128.26 s → 84.35 s（早期 `v4try` 阶段）。

### 4.2 `extendPath` 路径成员检查（精确优化）

**问题**：每次把新路径加入树时，`extendPath` 用 `std::set_difference(path, tree)` 计算新增边；该算法会遍历整棵树，对巨网是 O(tree) 的。

**改法**：对路径上的每条边直接做 `tree.count(edge)`，得到与差集完全相同的结果，复杂度降到 O(path log tree)。

**收益**：

- bp 路径校验：10.48 s → 2.34 s；
- 路由决策与结果保持等价。

### 4.3 最近引脚选择：历史 GPU 试验 / 最终精确 CPU 增量缓存 / 惰性索引

**问题**：Stage 3 迷宫每连接一个引脚都要从当前树找最近未连接引脚，早期这是最大的单段开销（bp 46 s 量级）。

**改法演进**：

1. **历史 `v4trysoon`：GPU 最近点选择**  
   对高扇出网，曾用 CUDA kernel 扫描树顶点求欧氏最近点，CPU 负责精确 double cost 和 tie-breaking，并保留 CPU fallback。bp select 段一度从 45 s 降到约 6–10 s。该阶段验证了 GPU 选点的可行性，但 GPU tie/Stage 1 截止落点会带来约 0.03–0.06% 的 GR WL 变化，不是字节级等价。
2. **最终 `finaltry-time3`：精确增量 CPU 最近点缓存**  
   树只增不减，因此每个 access point 到树的最近距离只会减小；每新增一条路径，只用新路径顶点刷新 access point 的最近记录即可得到精确最近点。最终代码使用 SoA 数组保存 `accX/accY/accPoint/accState/accBestIndex/accBestDist/accTied`，平局按最小树索引，保持原选择结果。
3. **惰性 R-tree**：2-pin 网不需要空间索引，树顶点 R-tree 推迟到第一次真正查询时才构建；小树用线性扫描；2-pin 完成后不再维护索引。

**最终代码中的 GPU 实际角色（重要）**：

- 最终 `finaltry-time3` 的 W_r6 确实使用带 CUDA 编译的 `build-gpu/route` 二进制，manifest 也设置 `jdag_maze_gpu_select=true`、`jdag_maze_gpu_select_min_pins=512`；
- 但 `SparseMaze.cpp` 中没有调用 `GpuSelect::query()` 或 `queryIncremental()`；`GpuSelect` 对象构造时会做 `cudaGetDeviceCount` / `cudaSetDevice` 设备检查，`gpuSelect.ok()` 只作为 `giantGpuPath` 的 gate；
- 实际的最近点距离、最佳索引和 tie 由 CPU 精确增量缓存 `accX/accY/accBestIndex/...` 计算。CUDA kernel 符号存在于二进制中是因为 `GpuSelect.cu` 被链接，但 W_r6 路由过程没有启动 GPU kernel 选点；
- 因此 **W_r6 的 62.657 s 不能归因于 GPU 算力加速**，它本质上是 CPU 精确缓存 + CUDA 构建下的 gate 路径结果；若对比纯 CPU 构建，需额外确认 `giantGpuPath` tie 分支是否影响大网输出。

**收益与口径**：

- 高扇出/多 pin 网的最近点扫描和索引维护大幅下降；
- 精确 CPU 缓存的等价性以最终 W 组确定性对照/质量结果为准；历史 `v4trysoon` 的 GPU 质量模式有约 0.03–0.06% 的 WL 变化，不能当作逐位等价；
- W_r6 的运行确实包含 CUDA 设备初始化/门控检查，但**没有实际 GPU 选点计算**。

### 4.4 guide 输出并行（端到端 wall 优化）

guide 生成按网独立，改为按块并行、按网序写回；相同确定性配置下 `top.guide`、`bottom.guide`、`components.jsonl`、`hbt_assignment.tsv`、`route_edges.tsv` 逐字节一致。

- guide 阶段同条件约 47.8 s → 20.5 s；
- 注意：guide 写出不属于当前 `routing_total_seconds`，但显著改善端到端 wall 时间。

### 4.5 dense 查询、跳过冗余发布、精确剪枝

在 `v4time` / `v4hbt_cross` 等阶段陆续完成：

- **dense landing-line membership**：把 space 查询/集合查找改为稠密标志，A* 邻居过滤更便宜；
- **`publish` skip**：如果当前账本状态已经等于最佳快照，跳过整轮 release/re-commit；
- **消除串行提交冗余检查**：利用早先验证结果跳过重复的可用性/连通性检查；
- **精确 select 下界剪枝**：利用树包围盒/距离下界，提前跳过不可能成为最近点的候选。

收益：`v4trysoon` 206 s 一路降到 `v4time-par` 159.86 s、`v4hbt_cross` 137.33 s。

---

## 5. 第三阶段：finaltry / finaltry-time 的精确热路径

### 5.1 `finaltry`：quadratic R-tree + 精确 fast path

- 迷宫树顶点索引从 `boost::geometry::index::rstar<32>` 改为 `quadratic<16>`：
  - 迷宫树顶点是大量增量插入，`rstar` 的重插入/拆分开销更大；`quadratic` 更适合这种不断增长的索引。
- 精确热路径：
  - `capacityAllows` 用 `id < 2*volume` 判断资源类型，避免 `location()` 里的除法；
  - `stepCost` 的 `add` 去掉重复的 `capacity()` 查询；
  - 迷宫边在 `neighbors()` 已经检查过合法性时跳过重复 `allowed()`；
  - `excluded` 为空时不做 set 查询。

结果：`finaltry2_r10` 达到 126.85 s。

### 5.2 `finaltry-time`（提交 `47adc14`）

这一轮减少每根网/每次事务中的重复工作：

#### SparseMaze

- target/connected 标记改为 O(1) 置位，而非每次查询构造集合；
- 复用 `nodeId` / `center` 等结果；
- deadline 每 64 次扩展检查一次，降低时钟读取频率；
- 容器 `reserve` 和复用，减少每 pass 的分配。

#### 资源账本/事务

- `usedDense` 作为 `used` 的精确稠密镜像，`pressured()` 从哈希/map 查询改为 O(1) 数组读取；
- `saveBest()` 只对 `prepared` 指针发生变化的网做增量快照，而非每轮复制全部 route；
- `replacePrepared()` 去掉重复的全量 GridGraph demand 发布；
- `publishDemand()` 用 dense 查询；
- 处理异常回滚时保持账本与 dense 镜像一致（测试校验了 `usedMirrorMismatches`）。

#### normalizeRoute 与比较/查询

- `normalizeRoute()` 增加无环树快速路径：单次连通性检查 + 非 required 叶子剥离，输出与旧 union-find/剪枝算法相同的最小 Steiner 子树；异常图回退旧实现；
- `GRPoint`/`Edge` 比较改为直接字段比较，避免 tuple 构造/比较；
- reroute 旧路由 demand 用 O(1) 哈希查询；
- `validate` 在 `normalizeRoute` 已验证连通性时跳过重复邻接表构建；
- 预计算 cell center 与 wire 长度表。

结果：E_r6 达到 106.948 s（10 次最小）。

---

## 6. `finaltry-time2`：A* 内层与提交路径压缩（106.948 → 87.036 s）

### 6.1 `3d612fc`：A* 工作区和迷宫热路径

- **A* 工作区标签压缩**：约 40 字节 → 16 字节，显著降低大网格下 A* 标签的内存带宽/缓存压力；
- **64 位 point key + 4-ary 最小堆**：
  - 减少堆节点比较次数和堆高度；
  - 避免复杂 key 的哈希/对象开销；
- **dense HBT landing 表**：将 `landingSlot`/`landingLists` 改为按 point 的稠密索引；
- **Stage 3 线边容量按坐标读取**：绕过 `location(id)` 除法解码；
- **内联** `validPoint` / `checkView` / `neighbors` 合法性判断；
- **bp Stage 3 dense 容量缓存**：对 `2*volume` 超过构造缓存上限的大设计，在 Stage 3 前单独建立静态容量缓存；
- **Stage 3 压力标志增量维护**：不再每轮扫描所有网，只维护超容量资源上的压力集合。

### 6.2 `4cd2364`：配置查询、内联与提交路径

- **消除 A* 每次扩展的 JSON 配置查询**：
  - 以前每次扩展都读取 `jdag_maze_astar` 等配置；
  - 现在提前缓存 `distancePrice`、层数、边界、astar 开关。
- 内联 `stepCostStage3`、`wireUm`、`externalDemand`、`neighbors`、`center` 等高频函数；
- **OwnerEdit 单次提交**改用有序 `vector` 暂存，避免 `std::map` 节点分配；多变更路径才使用 map；
- **`commitPrepared` / `replacePrepared` 循环合并**；
- **`extendPath`**：用 vector 差集 + 稳定排序 demand 向量替代 `std::map` 累积；
- **复用 `PreparedRoute`** 做容量校验。

结果：H 组 C 阵列 min 87.036 s；B 阵列 B_r7 min 85.816 s。

---

## 7. `finaltry-time3`（`8769770`）：62.657 s 的最后一跳

这一轮的重点是“把 Stage 3 内层的常数项和旧组件同步全部去掉”，同时严格保持路由判定等价。

### 7.1 SparseMaze.cpp

#### 线程局部缓冲 + 代际标记

- `lines`、`lineStamps`、`connectedFlags`、`targetFlags`、`indexPoints`、`indexCenters`、`MazeHeap queue` 等改为 `thread_local` 复用；
- 网格级 membership 使用 generation stamp：
  - 每次 maze 只递增 generation，不再分配/清零四张 grid 大小的数组；
  - 语义与原来一致，但每个 maze attempt 的固定初始化成本大幅下降。

#### 精确最近点缓存与索引

- 多 pin 网使用精确增量最近点缓存：
  - 树只增长，每个 access point 到树的最小距离只下降；
  - 每次新增路径后只更新路径顶点上的缓存；
  - 保留精确 double 代价和最小索引 tie-breaking；
- 惰性 R-tree；
- 小树线性扫描；
- 2-pin 完成路径后不再维护索引。

#### Stage 3 专用 A* 快路径

- `neighborsStage3(GRPoint, net, out, allowWire, allowVia)`：
  - 若当前点不在稀疏线上，直接不生成对应方向的 wire/via 边；
  - 输出边顺序与原 `neighbors()` 一致；
- `stepCostStage3Strict`：
  - 在严格容量、无溢出条件下直接走快速返回；
  - 对 edge 的 wire/via 容量读取走坐标/静态缓存；
- hoist `onLine` 标志；
- `Profile` 无活动 profiler 时跳过事件计数；
- cached 模式下在迷宫增长结束时跳过重复 `graph.validate()`（增量 `extendPath` 已经逐条验证过容量和路径）。

### 7.2 RoutingGraph.cpp / RoutingGraph.h

- `center()` 内联并通过预计算 `bondedAxis` 查表；
- `resourceId()`、`pointId()` 内联并使用缓存的 `sizeX/sizeY/offsets`；
- `OwnerList` 改为 `boost::container::small_vector<int, 2>`：
  - 绝大多数资源只有一个或两个 owner，避免堆分配；
- **关闭生产 JDAG 的全局 reverse-owner index**：
  - 全局 owner index 只给诊断/resource_probe 使用；
  - Stage 3 只需要对当前超容量资源维护局部 `pressureOwners`；
  - owner 更新集中在 `refreshPressure` 中，减少大量无用的反转索引维护；
- **Stage 3 延迟 GridGraph wire demand 同步**：
  - 搜索阶段只看统一资源账本，不再每提交/替换一条边就同步旧 `GridGraph`；
  - 通过 `setDeferGridDemand(true)` 记录 deferred wire 资源；
  - Stage 3 结束时 `setDeferGridDemand(false)` + `synchronizeGridDemand()`，并在写 solution 前再同步一次；
  - `deferredWire` 负责将旧 GridGraph 残留的未使用 wire demand 清零，避免 guide/PatternRoute 看到 stale demand；
  - 注意 local pattern 在 Stage 3 之前执行，仍保持正常 GridGraph 更新，不影响 PatternRoute 的 `getWireCost`；
- `commitPrepared` / `replacePrepared` 使用指针槽和合并循环，减少 map/临时容器；
- `prepareRoute` 对 JDAG 路线使用排序 vector 的 `computeDemandVector`，替代 `std::map` 的逐资源节点分配；
- `extendPath` 若本次新增边不含 HBT，跳过 HBT 复制/排序/检查；
- `GridGraph::setWireDemand` 由 `.at(layer).at(x).at(y)` 改为直接 `operator[]`。

### 7.3 JdagRouter.cpp

- `NetState.route` 由值类型 `Route` 改为 `std::shared_ptr<Route>`：
  - 保存最佳快照时只复制指针，不深拷贝整条路线；
- `normalizeRoute` 重写：
  - 扁平排序邻接 + `small_vector<Edge,3>`；
  - 保持原叶子剥离、required 端子处理、最小 Steiner 子树结果；
  - 异常输入回退 `normalizeRouteSlow`；
  - 曾尝试过跳过 `normalizeRoute`，因会改变 WL/vias/guides 已回退，不能作为等价优化；
- Stage 3 每轮默认工作顺序从 `stable_sort` 改为线性两遍分区，语义等价，减少排序开销；
- 压力标记只维护 `overCapacity` 资源和局部 `pressureOwners`，`refreshPressure` 增量更新。

### 7.4 W_r6 的收益分解（相对 finaltry-time3 v2 的 80.755 s 样本）

嵌套阶段/计时并非全部可相加，但可以看到减少来源：

| 项目 | U_r9（80.755 s） | W_r6（62.657 s） | 变化 |
|---|---:|---:|---:|
| `routing_total_seconds` | 80.755 | 62.657 | **−18.098 s** |
| Stage 3 wall | 67.851 | 50.712 | −17.139 s |
| `maze_seconds`（Stage 3 内） | 49.625 | 41.762 | −7.863 s |
| `commit_seconds`（全部提交） | 9.166 | 3.519 | −5.647 s |
| `validation_seconds`（全部校验） | 2.200 | 1.330 | −0.870 s |
| `save_best` wall | 2.152 | 1.020 | −1.132 s |
| `local_pattern_seconds` | 4.204 | 3.106 | −1.098 s |
| `stage1_seconds` | 3.526 | 3.521 | 基本不变 |

注：`commit`/`validation`/`save_best` 等包含在 Stage 1/Stage 3 等阶段内部，表中用于展示量级，不应简单相加。

### 7.5 10 轮稳定性与详细验证

W 组 10 轮 7-case 合计：

| 轮次 | RT (s) |
|---|---:|
| W_r1 | 65.254 |
| W_r2 | 64.639 |
| W_r3 | 65.504 |
| W_r4 | 64.890 |
| W_r5 | 65.861 |
| W_r6 | **62.657** |
| W_r7 | 64.619 |
| W_r8 | 64.532 |
| W_r9 | 65.585 |
| W_r10 | 65.963 |

全部 70/70 SUCCESS、0 overflow、0 unrouted，HBT 每轮 61,175。W_r6 的完整详细验证为 7/7 PASSED、DRC 0；detailed 批处理实际 wall 约 4 小时 33 分钟（jobs=7、threads=8，2026-12-24 01:11:38 → 05:45:12）。

---

## 8. 为什么这些改法能保持“精确等价”

大部分优化的共同原则是：**不改搜索语义，只消除重复计算/重复存储/不必要的同步和分配**。

- 惰性播种：用 L1 下界保证未投放树点不会比堆顶更优，所以弹出顺序不变；
- `tree.count` 替代 `set_difference`：都是求 `path \ tree`；
- 增量最近点缓存：树单调增长，距离只减不增，更新新增路径顶点即可得到精确最近值；平局保留原来最小索引规则；
- generation stamp：只替换“清空数组”这个操作，成员判断逻辑不变；
- dense mirror：`usedDense` 是 `used` 的精确映射，测试中有 `usedMirrorMismatches` 校验；
- `normalizeRoute` 扁平邻接：保存相同的叶子剥离/最小 Steiner 子树结果，异常才回退慢路径；
- 延迟 GridGraph 同步：Stage 3 搜索只依赖统一账本，最终提交后一次性同步，输出前再同步并清 stale 值；
- `shared_ptr<Route>` / 增量 `saveBest`：只共享不可变路线对象，提交的路线内容不变；
- Stage 3 压力局部 `pressureOwners`：只跟踪当前 over-capacity 资源，严格阶段不会再产生新的 over-capacity，逻辑与原全量检查一致。

验证证据：

- W 组 70/70 SUCCESS，0 overflow，0 unrouted，HBT 61,175；
- Stage-1 关闭的 ariane/bp 确定性对照中，优化前后的 route/guide 哈希一致；
- W_r6 完整 detailed：7/7 PASSED、DRC 0、joint/geometry/provenance PASSED。

---

## 9. 没有采用的尝试（避免走回头路）

| 尝试 | 结果 | 处理 |
|---|---|---|
| PGO (`-fprofile-generate/use`) | ariane 14.001 s vs 13.73 s，无稳定收益 | 回退 |
| LTO | ariane 16.07 s vs 14.732 s，变慢 | 回退 |
| `-march=native` | ariane 15.319 s vs 14.732 s，变慢 | 回退 |
| 跳过 `normalizeRoute` | 改变 WL/vias/guides（ariane WL +25、via +1231） | 回退；改用等价扁平重写 |
| Stage 3 并行批量（早期实现） | 6/7 `PARTIAL_ROUTE` 或更慢 | 不进入最终配置 |
| `pin_batch` / `multi-target` | 拿 WL 换选择时间（+0.19%～+0.93% WL） | 默认关闭 |
| HBT/via 权重调整 | WL 与 via/HBT 是交换关系，无免费收益 | 保留默认权重 |
| Stage 2 重布 / 协商拥塞 | 收益接近 0，增加时间 | 当前配置 Stage 2 关闭 |

---

## 10. 当前瓶颈与后续方向

W_r6 的 62.657 s 中：

- **Stage 3 占 80.94%**
- **Stage 3 内 `maze_seconds` 占 66.65%**
- Stage 1 只占 5.62%
- Stage 2 为 0
- 初始化/local pattern/其他占 13.44%

因此本轮优化主要已经清掉了：

- 容器/哈希/配置查询的常数项；
- 重复的提交/校验/快照/GridGraph 同步；
- R-tree/最近点扫描的冗余维护；
- 大量小对象分配和网格数组清零。

剩余大头是 **Stage 3 的 A* 迷宫搜索（41.76 s）**：

- 继续微优化能带来的收益越来越小；
- 若要显著再降时间，需要从 Stage 3 搜索结构/并行/多端树构造算法入手（或推进更激进的近似/并行方案，但需重新做质量与合法性验证）；
- 当前最终配置已经是 **64.95 s 10 轮均值、62.657 s 最小值**，并且保持严格容量、零溢出和完整 detailed 通过。

---

## 11. 复现与数据位置

- 代码分支/提交：`finaltry-time3` @ `8769770`
  - 性能提交信息：`perf: 优化 JDAG 全局布线热路径并保持解等价`
- W 组 10 轮结果：`result-3/finaltry_time3_v4/W_r1` ～ `W_r10`
- W 组汇总：`result-3/finaltry_time3_v4/W_10run_summary.md`
- W_r6 detailed 验证：`result-3/finaltry_time3_v4/detail_W_r6/`
- W_r6 detailed 汇总：`result-3/finaltry_time3_v4/detail_W_r6_summary.md`
- W_r6 记录二进制：`/tmp/route_finaltry_time3_v9`，md5 `f9e1c6bb96bdde40aed829096f3a6be6`（与 `build-gpu/route` 在该次运行时的哈希一致；该二进制带 CUDA 支持，但 W_r6 路由未调用 GPU kernel，见 §4.3）
- 分支时间统计汇总：`docs/paper4/branch_summary.md` §24
- 历史优化记录：`docs/paper4/branch_summary.md` §5–§24、`docs/paper4/maze_runtime.md`
