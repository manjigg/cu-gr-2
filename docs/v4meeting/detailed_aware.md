# v4meeting 阶段 6（H7）：逐网 GR→DR 线长差距分析

数据：B0 全局根 `result-3/paper4soon/gpu_final_half` + 详细根
`result-3/paper4detail/gpu_final_half`。脚本
`scripts/v4meeting/gr_dr_gap.py`；产物
`result-3/v4meeting/detailed_gap/{<case>_gr_dr.csv,summary.md}`。

方法：逐网解析两 die 的 `routed.def`（每段 Manhattan 长度，单位 2000
DBU/µm；解析器与 `detail.json` 的 per-die 总和核对：ethmac WL 227,357.6
vs 227,357.0、vias 114,423 精确），与 GR `route_edges.tsv` 的 wire_um、
via/HBT 计数和 `components.jsonl` 的扇出按逻辑网 id 连接。

## 1. 结果（B0）

| case | 网数 | GR WL | DR WL | 总 gap | HBT=0 gap | HBT=1 gap | HBT≥2 gap |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| ethmac | 17,430 | 373,181.6 | 387,471.5 | **+3.83%** | −0.62% | **+7.16%** | +4.1~5.1% |
| mor1kx | 38,928 | 1,269,272.9 | 1,313,834.7 | **+3.51%** | — | — | — |
| bp | 191,703 | 4,240,460.4 | 4,323,871.1 | **+1.97%** | **−3.26%** | +4.92% | +4.7~10.6% |

（mor1kx 的逐 HBT 分组在 summary.md；HBT=0 的网同样接近 0 或负。）

按扇出（ethmac）：2–3 脚 **−1.83%**；4–8 脚 +5.75%；9–16 脚 +8.41%；
17–32 +6.55%；33–64 +6.17%；65–128 +4.13%。

## 2. 解释

1. **DR 不是 uniformly 更差**：大量 2–3 脚单 Die 网被 TritonRoute 优化得
   比 GR 更短（bp 单 Die 网合计 −3.26%）。GR→DR 的总差距是两类网抵消后的
   净值。
2. **真正的 detailed 开销集中在跨 Die/HBT 网**：HBT=1 的网 DR 比 GR 长
   5–7%；多 HBT 巨网 5–10.6%。bp 的 HBT≥1 网 GR 合计约 2.58M µm，按 5–8%
   估算 detailed 额外 ~13–20 万 µm，扣除单 Die 网的 −5.4 万后还剩 +8.3 万
   （即观测到的 +83,410）。
3. **多脚网同样显著**（4 脚以上 +4~8%），说明除了 HBT 着陆接口，分支/
   引脚访问的 guide 形状也是来源。
4. 因此全局 guide expansion（B0 已开 1 gcell）不是最优杠杆；应针对
   **HBT 着陆单元 + 多脚分支的局部 guide** 做定向 patch。

## 3. 下一步实验（H7 候选）

1. 在 `GuideOutput` 增加默认关闭的 `guide_hbt_landing_patch_gcells`
   （0=关）：对每个网的 HBT 着陆点，在着陆层（metal7）与下一层（metal6）
   给着陆 cell 加 1–2 gcell 的 guide box；可选仅对跨 Die 网生效。该 patch
   只改 guide 形状，不改 GR 路线/资源。
2. A/B：ethmac/mor1kx 先做（跨 Die 开销占比高），详细布线验证
   detailed WL/vias/DRC；若 WL 下降且 DRC 0，再扩到七案例。
3. 若 landing patch 无效，则转向多脚分支的局部 guide（按分支节点 patch），
   或检查 landing_half_width/pin access 的 detailed 行为。
4. 所有 detailed-aware 代价/guide 改动必须独立开关 + 详细验证；不得把
   GR−DR 的全部差距当作可优化空间。

## 4. 注意事项

- DR 的逐网 WL 包含引脚访问和 detailed 自身的优化；本分析只建立对应关系
  和定位开销来源，不声称 gap 全部可回收。
- 分解到 HBT=0/1/≥2 与扇出桶是**相关性**证据；landing patch 的因果性由
  独立 A/B 验证。

## 5. Landing patch A/B：ethmac 首个 detailed 正结果

实现（默认关闭 `guide_hbt_landing_patch_gcells`，实验取 1）：对每个 HBT
着陆点，在着陆层（metal7）与下一层（metal6）给着陆 cell 加
(2k+1)×(2k+1) 的 guide box；GR 路线和 components 逐位不变（guide 每侧
+7,648 行 = 3,824 个 HBT × 2 层）。

| case | B0 WL | patch WL | ΔWL | B0 vias | patch vias | Δvias | DRC/joint |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| ethmac | 393,365 | **393,132** | **−233（−0.059%）** | 210,263 | **210,029** | **−234（−0.111%）** | 0 / passed |
| mor1kx | 1,331,407 | **1,330,782** | **−625（−0.047%）** | 521,716 | **521,148** | **−568（−0.109%）** | 0 / passed |

解读：方向正确但幅度小，约收回 ethmac 跨 Die 开销（+11,088 µm）的 2%。
GR 路线未变，差异只来自 guide 形状；同一 B0 manifest、同一工具链。
**方法学修正**：后续 dual 测试发现，即使 GR 的 WL/vias/HBT 与 B0 相同，
top.guide 仍可能因 wall-clock 预算的等长路径选择而与 B0 不同（bottom 与
components 相同）。因此上述跨运行 A/B（patch 臂 vs 历史 B0）只是
**指示性**的；权威对照必须用"同一 GR 路线双 guide 输出"：新增
`guide_hbt_landing_dual`（默认关闭）把 patch 与 nopatch 两套 guide 从
同一条路线写入 output/ 与 output/nopatch。

### 干净 dual A/B（ethmac，同一 GR 路线）

| ethmac | nopatch | patch 1 | 变化 |
| --- | ---: | ---: | ---: |
| detailed WL (µm) | 393,475 | **393,215** | **−260（−0.066%）** |
| detailed vias | 210,381 | **210,177** | **−204（−0.097%）** |
| DRC | 0 / 0 | 0 / 0 | — |
| joint | passed* | passed | — |

\* nopatch 的 detail 流程首次报 joint failed，原因是 dual 子目录缺少
`routing_statistics.json`（联合检查读全局统计）；补上该文件后用
`native_joint.verify_routes` 复核为 passed（0 disconnected / 0 mixed）。
这是实验工件问题，不是连通性失败。

结论：landing patch 在同一路线下把 ethmac detailed WL 降 0.066%、vias
降 0.097%，DRC 0、joint passed；幅度小但干净、方向确定。bp 的同路线
A/B 排在 q detailed 批次结束后（同一 dual 方法）。
bp（多 HBT 巨网，GR→DR 开销 5–10%）的 A/B 需要**同一条路线**的对照：
首次尝试的 bp patch 臂 GR 路线与 B0 相差 HBT 17,689 vs 17,647，
已停止以避免混入路线差异；将用“同一 GR 路线双 guide 输出（patch/无
patch）”在 q detailed 批次结束后重跑。若 bp 也只有 ~0.1% 量级，则
landing patch 作为小收益 F1 候选，不单独作为主创新。
