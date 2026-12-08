# v4meeting 阶段 1：Wire / Via / HBT 资源模型核查

分支：`v4meeting`（基于 `v4trysoon`，提交 `5aa4b0b`）。本阶段只做正确性核查，
不以线长/时间为目标。所有实验使用 CPU 构建 `build-paper4/route`（Release
`-O3`）与双 Die 小夹具；诊断开关 `resource_probe` / `resource_probe_nets`
默认关闭，只在测试中启用。

## 1. 资源 ID 与账本结构

`RoutingGraph` 把每个 Die 的 `(layer, x, y)` 网格点映射为连续资源 ID：

- Wire 资源：`pointId(p) ∈ [0, volume)`，代表从 `p` 沿该层优选方向到下一个
  格点的连边；`volume = Σ_die xSize×ySize×numLayers`。
- Via 资源：`pointId(p) + volume`，代表 `p` 处跨 `layer → layer+1` 的
  track 交点。
- HBT 资源：`2·volume + site.id`，一个物理 HBT 站点一个 ID。

`used`（哈希表）与 `usedDense`（稠密向量）双份维护 demand；每次提交/替换/
释放都同时更新两者，`usedMirrorMismatches()` 用于检测两者不一致（B0 运行
为 0）。`reverseOwners` 记录每个资源的线网所有者，供竞争与回滚检查使用。

账本不变量（本阶段新增验证）：

```
∀ resource r:  used(r) == Σ_{net with prepared route} demand(net, r)
```

测试在 `resource_probe` 下把该式对每个资源逐项比较，输出
`ledger_vs_net_sum.mismatches / max_abs_delta / sum_abs_delta`。

## 2. Wire 资源

**容量来源**：`GridGraph` 构造时按 Track 数初始化每条格点连边的容量
（`src/gr/GridGraph.cpp:61-79`）：对每层沿优选方向扫描 `rangeSearchTracks`，
排除落在较高 gridline 上的 track；随后对 metal2 及以上层扣除障碍物
（含 spacing margin，`GridGraph.cpp:84-...`）。`RoutingGraph::capacity(id)`
对 Wire 直接返回 `grid.getEdge(l,x,y).capacity`；静态缓存
`staticCapacity`（`enable_resource_cache` 默认 true）只在资源总量 ≤2.5M
时建立。

**需求**：一条 Wire 边需求 1；提交/替换/释放由 `commitPrepared` /
`replacePrepared` / `replaceGroup` 原子更新，失败时通过 `OwnerEdit` 析构
清理预分配键，不留下残影。

**实测**（夹具，`single_die`）：4 条 wire 资源 demand=1，容量 21；
wire 总需求 4，`ledger_vs_net_sum` 0 mismatch。真实 benchmark 的 wire 容量
随层/位置不同（bp 上 507,625 个被使用 wire 资源，其中 5.5% 利用率 ≥0.9，
最大 1.0），与既有 `resource_audit` 一致。

## 3. Via 资源

### 3.1 Via 自身的容量与需求

- 容量：`track_intersections` 模式下为**上下两层 track 数之积**
  （`countTracks(d,l,pos)` 按垂直方向格点区间数 track；`RoutingGraph.cpp:468`）；
  夹具中显式 `via_capacity: 2`。
- 需求：一条 Via 边需求 1。夹具 `two_nets` 中两条网共用同一物理 via 交点，
  账本 demand=2、capacity=2、owners=`0,1`，利用率 1.0；这是合法的 track
  交点容量语义。

### 3.2 Via 的平面 landing footprint（CUGR 2.0 公式）

`landingFootprint(p)` 对 Via 的两个端点 `p`（分别在 `layer` 与 `layer+1`）
各计算一次：

```
d_via(p) = via_multiplier × layerMinLength / (lowerEdgeLength + higherEdgeLength)
```

- `lowerEdgeLength / higherEdgeLength` 是端点 `p` 沿**该层优选方向**的前后
  两条相邻连边长度；层边界处可能只有一侧（`low/high` 布尔）。
- 需求分别加到对应的 wire 资源：`p` 指向的高侧资源与 `p` 指向的低侧资源。
- 因此一个 Via 最多影响 **4 条**相邻平面连边（上下两层 × 前后两侧），
  且方向由各层优选方向决定，不是统一的东南西北。
- `layerMinLength = max(minArea/width − width, 0)`，`minArea` 来自 LEF 的
  LAYER `AREA` 字段（`src/obj/Layers.cpp:26`）。

**关键发现（B0 的真实工艺数据）**：提供的
`benchmarks/NangateOpenCellLibraryWithMacro.lef` 金属层**没有 `AREA` 或
`MINLENGTH` 字段**，因此 `minArea = 0`、`layerMinLength = 0`，于是
**所有 Via 的 landing footprint 需求恒为 0**。`computeDemand` 和
`stepCost` 都会跳过 `demand<=0` 的 footprint；`via_multiplier` 因此在本
flow 中实际不起作用。夹具 `two_nets` 的 Via-only 路由 wire 需求为 0，
验证了这一点。

这不是代码 bug，而是工艺数据缺失导致的模型退化；CUGR 2.0 在同样的 LEF 下
也会得到 0。**不得为得到"更好看"的利用率而编造 min-area**。

**敏感度验证**：构造 `tests/v4meeting/fixtures/three-metal-minarea.lef`
（仅测试用，`AREA 0.01`，明确标注为合成敏感度模型，非真实工艺），同一
`two_nets` 路由得到：

| via | 端点层 | 4 条相邻 wire 资源 demand |
| --- | --- | --- |
| die0 metal2→metal3 | metal2 / metal3 | 0.0690 / 0.0690 |
| die1 metal2→metal3 | metal2 / metal3 | 0.0690 / 0.0921 |

两条网共享这些资源时账本累加为 0.1381 / 0.1841，容量分别为 21/16，
`ledger_vs_net_sum` 0 mismatch。该实验证明：**公式本身正确，缺的是 LEF
min-area 数据**；若未来换成带 AREA 的工艺文件，该占用会自动生效。

## 4. HBT 资源

### 4.1 站点容量、独占与间距

- 每个站点 `capacity=1`（全部七个 benchmark 的 bonding.sites 均为 1）。
- 独占：`availableSites` 拒绝已占用站点（`used` 或 `fixed_net` 所有者），
  HBT 边提交/替换时原子检查；失败即回滚（`hbt_exhaustion` 夹具：2 网争
  1 站，1 成功 1 unrouted，账本 0 残留）。
- 间距：`spacingNeighbors` 在 `min_spacing` 半径内查站点；但若
  `min_spacing ≤ min(pitch)`（图纸均为 6000=6000），构造函数把 `spacing`
  置 0——阵列坐标本身保证间距，不重复检查。夹具 `spacing`（pitch=1000、
  min_spacing=3000）验证了间距检查：两站相距 1000 时只能提交 1 个 HBT，
  另一个网保持 unrouted，账本不变量成立。
- 着陆层：JDAG 要求每个站点恰有 **1 个** landing layer pair，且两侧都落在
  **顶层金属**（`JdagRouter.cpp` 构造后校验）。benchmark 全部为 metal7。

### 4.2 HBT 对 Wire/Via 资源的占用

代码中存在耦合的 landing footprint 机制（`enable_hbt_footprint` +
`bonding.transition_footprints`，在 `RoutingGraph` 构造函数里按层对规则
预留 WIRE/VIA 资源），但：

1. **JDAG 流程显式拒绝该开关**：
   `throw std::invalid_argument("F2F-JDAG does not enable coupled landing footprints")`
   （`JdagRouter.cpp:535`）；
2. 七个 benchmark manifest 均没有 `bonding.transition_footprints` 表，
   即使打开也会因缺规则报错；
3. 因此 B0 中 **HBT 不预留着陆金属与 landing via 资源**；HBT 边到站点的
   最后一段平面线仍是普通 Wire 资源（与其它网共享）。

测试 `footprint_rejected` 验证了该拒绝路径（返回非 0 并给出上述错误）。

### 4.3 HBT 的搜索代价

JDAG 模式下 `stepCost()` 的 HBT 分支（`RoutingGraph.cpp:696-699`）：

```cpp
if (edge.type == GREdgeType::HBT) {
    if (!available(net, {edge}, view)) return infinity;
    return hbtWeight;            // 只有计数权重，无 footprint/接入/拥塞价
}
```

对比 Via 分支：Via 会计入 via 资源与 landing footprint 的边际拥塞价；
HBT 不计。可选接入模型 `enable_hbt_access_model` 的 `landingRisk()` 只出现在
`scoreCompact()`（联合 DP 候选评分）和 `seedLanding()` 中，**不进入
`stepCost()`**，而 DP 的边代价与 maze 都用 `stepCost()`。这是 B0 的已知
不一致点；本阶段只记录，不修改基线（修改必须作为 B1 独立 A/B）。

## 5. 统一资源需求表达与代价一致性

```
D(e) = D_wire(e) + D_via(e) + D_hbt(e)
```

- Wire：`1`（加 Via landing footprint，当前 LEF 下为 0）。
- Via：`1`（via 交点）+ 端点 landing footprint（当前为 0）。
- HBT：`1`（独占站点）+ footprint（JDAG 禁用，故为 0）。

`prepareRoute()` 的 `baseCost` 在 JDAG 模式下只累加
`wire_um×wireWeight + via×viaWeight + hbt×hbtWeight`，不含静态拥塞价；
搜索用的 `stepCost` 则包含边际二次拥塞价（`congestionWeight×(after²−before²)`）。
最终接受/替换以 `baseCost` + overflow 为准。也就是说：**拥塞价是搜索
梯度，不是最终目标函数**；这一点与 paper 的"严格容量 + 加权线长"表述一致，
但 HBT 的拥塞/接入项缺失，需要在 B1 中决定是否补齐。

动态失败价格 `dynamicPrice`（`priceBlockedRequests`）进入 DP 候选评分
（`scoreCompact` 的 `extraPrice`）和旧的非 JDAG stepCost，但不进入 JDAG
的 `stepCost`。B0 中该机制默认不启用（无失败驱动的价格更新），不影响
当前结果。

## 6. 正确性验证

### 6.1 既有场景（`tests/paper4/test_resources.py`）

16 个场景全部 PASSED：单 Die、跨 Die HBT、可移动 cut port、重合 XY 端点、
同 GCell 不同 HBT 站、HBT 竞争、站点耗尽回滚、高扇出 fallback、端点覆盖、
无重复物理边、HBT 端点连通。报告：
`result-3/paper4/correctness_tests/resource_fixtures/report.json`。

### 6.2 新增账本级测试（`tests/v4meeting/test_resource_ledger.py`）

20 项检查全部 PASSED，逐项输出实际容量/demand：

| 用例 | 验证点 | 关键数据 |
| --- | --- | --- |
| single_die | wire 提交/释放、无 via/HBT | wire demand 4，cap 21，invariant 0 |
| two_nets | 两站独占、via 交点共享 | HBT 2×demand 1；via 2×demand 2（owners 0,1） |
| spacing | min_spacing>pitch 时的站点互斥 | 1 HBT + 1 unrouted，invariant 0 |
| exhaustion | 站点耗尽后的完整回滚 | 1 HBT + 1 unrouted，账本无残留 |
| via_minarea | footprint 公式激活与共享 | 4 wire 资源 demand 0.069/0.092，invariant 0 |
| footprint_rejected | JDAG 拒绝耦合 HBT footprint | 非 0 返回 + 指定错误 |
| access_model | 接入模型不破坏合法性/账本 | SUCCESS，invariant 0 |

产物：`result-3/v4meeting/resource_model/ledger_cases/`、
`result-3/v4meeting/resource_model/ledger_tests.json`。

### 6.3 复现命令

```bash
cmake --build build-paper4 --target route -j 16
python3 tests/paper4/test_resources.py
python3 tests/v4meeting/test_resource_ledger.py
```

## 7. 结论与后续（B1 候选）

1. **Wire 模型正确**：Track 容量、障碍扣减、提交/释放账本均验证通过；
   wire 是真正紧的资源（最大利用率 1.0）。
2. **Via 模型在当前工艺数据下退化**：Via 只占 track 交点（capacity=积），
   平面 footprint 因 LEF 缺 min-area 恒为 0；公式本身用合成 LEF 验证正确。
   是否引入"标注假设的 min-area 敏感度模型"作为独立 B1 消融，需由论文
   决定，不得作为真实工艺模型。
3. **HBT 模型是"独占站点 + 计数权重"**：着陆金属/via 未预留（JDAG 显式
   拒绝），接入代价不在 `stepCost` 中，站点间距由阵列本身保证。
4. **B1 的候选修复**（必须独立开关 + A/B + detailed 验证）：
   - 统一 HBT 的接入/占用代价到 `stepCost`（若启用 access model）；
   - 评估在 JDAG 中放开 coupled footprint（需要合成/真实 transition 表）；
   - 评估 min-area 敏感度模型对 WL/via/overflow 的影响。
   以上均不得直接改动 B0 的正式结果。
