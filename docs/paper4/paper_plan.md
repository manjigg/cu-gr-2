# 论文方案：F2F-JDAG 的定位、实验与写作（2026-12-09）

> 结论先行：**能写，而且不需要再降 WL 才能写。** 目前缺的不是指标，而是
> （1）基线的统一与公平性实验，（2）消融表，（3）把"资源模型 + 合法性 +
> HBT 收益 + 实现研究"讲成一个完整故事。下面把数据、贡献、实验、叙事、
> 审稿问答和待办全部列清楚。

---

## 0. 一页纸总结

**一句话卖点（英文）**

> F2F-JDAG is a resource-aware, legal-by-construction joint 3D global router
> for face-to-face bonded 3D ICs: one unified wire/via/HBT ledger, one joint
> Die-Layer-HBT optimization, and a strict-capacity 3D maze that scales to
> 265k-net designs. Against the released H3D implementation (reproduced on the
> same benchmarks), it reduces detailed wirelength by 3.3%, vias by 4.2%, and
> HBT usage by 21.4%, removes the global-routing overflow H3D leaves on the
> largest cases, and passes detailed routing with DRC 0 and joint connectivity
> on all seven designs, at 2.2x the runtime.

**论文定位**：资源感知 + 合法构造（legal-by-construction）的 F2F 3D 全局
布线器，附一份"3D 实现溢价"的实证研究。**不是**"线长大幅突破"的论文。

**主结果（推荐口径，见 §2）**

| 指标 | 我们的最终 run2 | H3D 作者二进制（zyx 复现） | 变化 |
| --- | ---: | ---: | ---: |
| detailed WL (µm) | **12,170,909** | 12,590,358 | **−3.33%** |
| detailed vias | **5,647,110** | 5,895,784 | **−4.22%** |
| HBT | **61,835** | 78,649 | **−21.4%** |
| GR wire overflow | **0（7/7）** | ariane 9 / bp 268 | 消除 |
| detailed 验证 | **7/7，DRC 0，joint passed** | 7/7，DRC 0 | 对等 |
| RT (s，单线程口径) | 195.83 | 86.4（论文 per-case 和 87.8） | ~2.2–2.3× |

**不要使用的说法**（会翻车）：
- "WL 提升 5%+"——当前是 3.1–3.5%（均值/总量口径）。
- "RT 1.92×"——那是拿 results_3D 的 114 s（ariae 详细失败的那次）当分母；
  用 zyx/论文的 86–88 s 分母是 ~2.2–2.3×。
- "H3D 的 ariane 详细布线失败"——只有 results_3D 那批失败；zyx 复现 7/7
  全过、DRC 0。不要拿旧批次的失败当卖点。

---

## 1. 两条流程与分支映射（先说清楚谁是谁）

| 名字 | 内容 | 位置/分支 |
| --- | --- | --- |
| **paperV4** | 算法最重的一版：F2F-JDAG 形式化（统一资源账本、portal-embedded DAG、joint Die-Layer-HBT DP、strict Stage 3） | 分支 `paperV4`；文档 `docs/paper4/algorithm.md`、`correctness.md`、`reproduce.md` |
| **v4trysoon / v4meeting** | 最终加速实现（B0 配置：Stage-1 预算 0.1 s，Stage-3 严格容量迷宫承担主要布线） | 分支 `v4trysoon`、`v4meeting`、`v4big` |
| **H3D 作者交付** | 作者编译的二进制 + benchmarks + configs + OpenROAD 详细布线脚本 | `/home/wanghh/h3d/h3d_zyx/install`（`bin/route`） |
| **H3D 详细布线（全通过）** | 用作者二进制跑出的 guide + OpenROAD 详细布线，7/7 DRC 0 | `/home/wanghh/h3d/h3d_zyx/detailed_routing` |
| **results_3D** | 较早一批 H3D 作者二进制的输出（GR+详细；**ariane 详细失败**） | `/home/wanghh/h3d/cu-gr-2/results_3D` |
| **h3d-dp** | 你对 H3D 论文流程的代码复现；源码解析文档 `h3d-dp.md`（2838 行，基于 commit `bad01af`）、`dp-第二版.md`、`2d-baseline.md`；含 paper / enhanced 两套配置 | 分支 `h3d-dp`；作用：Background 的准确来源 + 可选的复现交叉验证；**不是主基线** |

说明：论文主基线用**作者二进制 + zyx 详细布线**（与论文 Ours 偏差：
WL ≤0.30%、HBT 7/7 完全一致、RT 量级一致）。`h3d-dp` 是你的 H3D 代码
复现，作用是：(1) 给 Background/Related Work 提供源码级的准确描述；
(2) 做可选的复现保真度交叉验证（h3d-dp 输出 vs 作者二进制）；(3) 它
记录的 H3D 流程细节（三份 DP、paper/enhanced 配置、候选裁剪）是论文
对照论证的依据。**不要把 h3d-dp 的数字和作者二进制混进同一张主表。**

### 1.1 H3D 流程的准确描述（来自 `h3d-dp` 源码分析，写 Background 用）

> 以下事实来自 `h3d-dp.md`（对 h3d-dp 分支源码逐函数的分析，源码版本
> `bad01af`）。写论文时以这些为准，不要凭二手描述。

**输入与建模**
- 两块已放置的裸片 DEF；引脚已带裸片身份；按别名/同名合并两侧原始网。
- 两块裸片各有自己的设计数据库、资源图和单裸片布线器；**没有统一的
  3D 资源图**，中间只共享一个 HBT 站点集合。
- HBT 站点是真实固定端口焊盘（每侧一个 0.8×0.8 µm 量级的 landing），
  与普通层间通孔不同；站点有占用/禁用/间距约束。

**流程（按 nets 的 HPWL 升序逐网处理）**
1. 两侧引脚投影到共同 2D 平面；FLUTE 构造初始 Steiner 树（拓扑固定）。
2. **端子数量 DP（DieAssignment）**：给拓扑的每条边选裸片；节点同时
   接两侧时记一个 HBT 端子。状态是（节点，父边接入 die 的区间），区间
   只有 {下、跨、上} 三种；逆前序计算，时间/空间随树大小线性。目标
   是**固定拓扑上的最少端子数**，精确；不是跨所有拓扑/站点/布线的全局
   最优。同分用偏好/随机种子改变回溯结果。
3. **端子位置 DP（论文流程）**：把固定引脚之间的可动节点拆成森林；
   每个节点的连续最优区域 = 各子节点区域端点的**中位区间**（横纵各
   一次）；候选 = 区域内全部合法站点 + 区域外八个方向各方向最近的
   全部站点；再在这组候选上做 DP，最小化**纯曼哈顿线长**。文档 §7.8
   明确说明：候选裁剪导致它**不等于全部合法站点上的全局最优**。这一
   阶段**不查询导线/通孔拥塞，也不算普通通孔费用**。
4. **按端子切开**：沿端子边界把网拆成同裸片连通分量（子网）——一张
   原始网不保证只拆成上下各一个子网；每侧加真实固定焊盘端口。
5. 每个子网**立即**做单裸片初始模式布线（pattern route）；全部原始网
   完成后，同步两侧容量，分别做下/上裸片的拥塞修复（主干绕行），仍
   溢出再对该侧子网做迷宫重布。
6. 验证原引脚、端子所有权、两侧配对、整网连通；输出两侧 DEF + guide。

**paper 与 enhanced 两套配置**（不能混为一个算法）：paper = 子网重新
构树 + 实际矩形候选 + 中位区域内点/八方向最近点；enhanced = 继承拆分
拓扑 + 固定投影点 + 全部合法域 + 后续跨 die 网预留站点 + 单站点合并
后备。作者二进制对应的是 paper 流程。

**对论文有用的三个结构性事实**
- 接口计划（端子数 + 位置）在**进入单裸片布线之前**就固定，规划阶段
  看不到 wire/via 拥塞与容量；单裸片路由之后才做容量同步与拥塞修复。
- HBT 数是**字典序优先**的（先最少端子，再最短纯曼哈顿线长），不是
  与 wire/via 同权的加权目标。
- 位置 DP 的候选被裁剪（区域 + 八方向最近），文档作者自己指出其
  候选解 ≠ 全站点最优；这解释了为什么 H3D 的 guide 会留下 overflow
  （作者二进制在 ariane/bp 上 9/268 个 overflow 单位）。

### 1.2 H3D 与 F2F-JDAG 的对照（写 Related Work 用）

| 维度 | H3D（论文/作者二进制） | F2F-JDAG（本文） |
| --- | --- | --- |
| 资源图 | 两个独立单裸片资源图 + 共享 HBT 站点集合 | **一个统一 wire/via/HBT 资源账本** |
| 接口计划 | 投影树上先最少 HBT 数，再纯曼哈顿线长（候选裁剪） | **joint Die-Layer-HBT DP，HBT 与 wire/via 同权计价** |
| 资源感知 | 规划阶段不看拥塞/容量；之后修复 | 搜索价格内计入拥塞；Stage 3 **严格容量、禁止溢出** |
| HBT 目标 | 字典序：数量优先 | 加权 cost（`weights.hbt`），数量是结果 |
| 切分 | 按端子切成单裸片子网，各 die 独立 pattern/maze | portal-embedded DAG + strict-capacity 3D maze（HBT 边） |
| 溢出 | 可能（作者二进制 ariane 9 / bp 268） | **0（7/7）** |
| HBT 用量 | 78,649 | **61,835（−21.4%）** |
| detailed WL / vias | 12,590,358 / 5,895,784 | **12,170,909 / 5,647,110（−3.33% / −4.22%）** |
| detailed 验证 | 7/7，DRC 0（zyx） | 7/7，DRC 0，joint passed |
| RT（单线程） | 86.4 s（论文和 87.8 s） | 195.83 s（2.2–2.3×） |

---

## 2. 基线选择：两套 H3D 数据必须二选一（推荐 zyx）

| | results_3D（旧） | h3d_zyx（新，推荐） | 论文 Ours |
| --- | ---: | ---: | ---: |
| detailed WL 合计 | 12,580,562 | **12,590,358** | 12,615,808 |
| detailed vias | 5,904,282 | **5,895,784** | 5,912,167 |
| HBT | 78,152 | **78,649** | 78,649 |
| ariane 详细 | **失败** | **通过，DRC 0** | 通过 |
| GR overflow | bp 93 | ariane 9 / bp 268 | — |
| GR RT 合计 | 114.03 s | **86.39 s** | 87.78 s |

**推荐**：主表用 zyx（全通过、与论文一致、同机同 benchmarks）；论文的
per-case Ours 数字放脚注或附录（两者 WL 差 ≤0.3%）。
**理由**：results_3D 的 ariane 详细失败、RT 偏高 30%，用它当分母会得到
"1.92×"这种经不起复查的数字。**一套论文只能有一个基线口径。**

RT 分母用 **86.4 s（zyx）/ 87.8 s（论文 per-case 和）**；我们的 195.83 s
→ 2.27× / 2.23×。per-case 均值 ≈2.36×。如实写"quality-first，2.2–2.4×
runtime"。

### 2.0 对比协议（作者基线有错误/不一致时）

先核对输入：作者包 `h3d_zyx/install/benchmarks` 与我们的 `benchmarks`
逐文件 SHA256 一致（LEF 两个变体逐字节相同；aes/bp 的 top/btm DEF 也
相同；7 个 case 的 LEF 选择一致）。所以问题是**基线数据/行为**，不是
输入不同。协议如下：

1. **L1 可复现基线（主表）**：作者二进制在我们的同一输入上运行，用
   `h3d_zyx` 那批（与论文 HBT 完全一致、WL 偏差 ≤0.3%、7/7 详细通过、
   RT ~2% 偏差）。主表的 WL/via/HBT 用 L1 的 detailed 结果，RT 用 L1 的
   GR 计时。
2. **L2 论文发表值（交叉参考）**：`paper_ours_reference.csv`。若 L1 与
   L2 偏差 >0.5% 或 HBT 不一致，附录列出偏差；目前 L1 与 L2 HBT 完全
   一致、WL ≤0.3%，可用。
3. **L3 复现实现（仅 sanity/消融）**：`h3d-dp` 的 paper 配置，不进主表。
4. **旧批次 `results_3D` 弃用**：与论文不一致（HBT 78,152 vs 78,649、
   ariane 详细失败、ethmac WL 低 1.1%、RT 114 s vs 86–88 s）。只在
   附录说明"为什么弃用"，不参与主表。
5. **基线自身的行为（overflow）如实报告**：作者二进制在 ariane/bp 上
   留下 9/268 个 wire overflow 单位，这是被比较系统的真实行为，**不要
   给它打补丁、也不要因此否定 detailed 对比**。论文分两层写：
   - GR 合法性：我们 0 vs 作者 9/268（单独列，不折进线长）；
   - detailed 质量：双方 guide 原样进详细布线，7/7、DRC 0（详细布线
     吸收了 overflow），按 detailed 口径比较。
   这个口径对基线有利：overflow 只可能让基线在 GR 阶段更自由。
   **反证**：overflow 不是我们优势的来源——有 overflow 的 ariane/bp
   差距是 1.8%/6.2%，差距最大的 ethmac（10.2%）没有 overflow。
6. **某案例作者数据不可用**（如 ariane 旧批 detailed 失败）：用 L1 中
   通过的那次；若 L1/L2 都不可用，标 NA 并加脚注，**绝不猜数**。

**详细布线公平性（P0 必做）**：zyx 的 H3D 详细用 OpenROAD 4813d7；我们的
详细用 `detailroute-3dchange`。两个 build 的 TritonRoute 差异可能带来
~0.1–0.5% 的 WL 噪声。论文必须二选一：
1. 用同一个 DR build 重跑两套 guide（至少 ethmac + bp 做交叉验证），或
2. 明确写出"guide 由各自流程产生，详细布线使用各自验证过的 OpenROAD
   build；双方复现论文的偏差 ≤0.3%"，并把同 DR 交叉验证放附录。
建议做 1，哪怕只做两个 case。

---

## 3. 主结果表（论文 Table 1 模板）

数据：我们 = `result-3/v4meeting/baseline/root_run2`（GR）+
`result-3/v4meetingdetail/b0_idle_run2`（detailed）；H3D = zyx 复现。
每个 case 行：detailed WL、vias、HBT、overflow、RT；最后一列 WL 比值。

| case | 我们 WL | H3D WL | WL 比 | 我们 vias | H3D vias | 我们 HBT | H3D HBT | 我们 RT | H3D RT |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| aes | 151,498 | 151,773 | 0.998 | 122,152 | 125,038 | 408 | 526 | 3.04 | 1.20 |
| tinyRocket | 328,120 | 336,263 | 0.976 | 202,632 | 205,993 | 1,968 | 2,179 | 6.41 | 2.51 |
| ethmac | 393,239 | 438,011 | 0.898 | 210,320 | 222,720 | 3,824 | 4,954 | 6.63 | 2.93 |
| mor1kx | 1,331,375 | 1,328,399 | 1.002 | 521,470 | 559,977 | 4,707 | 7,664 | 19.91 | 7.60 |
| jpegencode | 2,486,110 | 2,510,073 | 0.990 | 1,387,259 | 1,412,466 | 17,445 | 19,507 | 33.41 | 17.93 |
| ariane | 3,080,297 | 3,136,717 | 0.982 | 1,330,945 | 1,391,066 | 15,835 | 19,504 | 45.30 | 18.90 |
| bp | 4,400,270 | 4,689,122 | 0.938 | 1,872,332 | 1,978,524 | 17,648 | 24,315 | 81.14 | 35.31 |
| **总** | **12,170,909** | **12,590,358** | **0.9667** | **5,647,110** | **5,895,784** | **61,835** | **78,649** | **195.83** | **86.39** |

均值口径：WL 0.9693（−3.07%）、vias 0.9602（−3.98%）、HBT 0.7853
（−21.5%）、RT 2.36×；总量口径：WL −3.33%、vias −4.22%、HBT −21.4%、
RT 2.27×。**两个口径都报**，避免"挑对自己有利的"。

补充图：
- Fig.1：per-case WL/via/HBT 节省柱状图（双 y 轴或分组）。
- Fig.2：runtime–WL Pareto（final 1096.4 s / v2 373.7 / cap10 313.4 /
  CPU 262.6 / mt8 297.1 / GPU 233.4 / accelerated 206.3 / run2 195.83 /
  H3D 86.4）。
- Fig.3：Stage 1/3 时间与 net 数分解（说明 maze 是 workhorse）。
- Fig.4：RSMT 下界 vs 实现线长（realization premium，见 §6）。

---

## 4. 贡献点（直接可用的英文 bullet）

1. **A strict-capacity joint resource model for F2F 3D routing.** 一个统一的
   wire/via/HBT 资源账本：真实 track/obstacle 容量、via 的 landing 足迹、
   HBT 站点独占且容量 1；HBT 排他性是硬约束，Stage 3 禁止任何 wire/via
   溢出。相比 H3D 的"先投影定 HBT、再各 die 独立布线"，接口计划第一次
   看到真实资源与拥塞。
2. **A joint Die-Layer-HBT formulation.** Portal-embedded DAG + 统一层状态
   + Interval/BS-JDP/Adaptive DP；HBT 代价是权重而不是字典序"先数量后
   线长"，跨 die 与层分配在同一个 DP 里决定。
3. **A scalable strict-capacity 3D maze.** 带 HBT 边的 3D 稀疏迷宫、独占
   站点事务、逐网严格校验；在 7 个 benchmark（最大 265k nets）上 0
   overflow，而 H3D 作者二进制在 ariane/bp 分别留下 9/268 个 overflow 单位。
4. **A validated, reproducible study of the 3D realization premium.** 证明
   2D RSMT 是任何 3D 实现的线长下界，量化实现溢价（GR 总体 +4.4–5.1%，
   跨 die +8.7–10.3%，512+ 巨网 +11–20%），揭示"同一 die 的引脚簇通过
   另一 die 互连"的组件级 3D 互补，并给出完整的正/负结果设计空间研究
   （HBT/ via 权重、站点重分配、FLUTE 顺序、GPU 迷宫、net 序、DP 可扩展性）。

**给审稿人的一句话**："Our contribution is not a new lower bound; it is the
first legal-by-construction joint F2F router, its HBT savings, and a rigorous
empirical account of where the remaining 3D wirelength gap lives."

---

## 5. 摘要草稿（英文，可直接改）

> Face-to-face (F2F) bonding stacks two dies metal-to-metal and connects
> cross-die nets through a sparse array of bond posts whose landing resources
> are shared and exclusive. Existing 3D global routers plan the interface on a
> projected 2D Steiner tree and then route each die independently, so the
> interface plan is blind to wire and via congestion and the resulting guides
> can exceed capacity. We present F2F-JDAG, a resource-aware joint 3D global
> router. It builds one unified wire/via/HBT resource ledger with strict
> capacity and exclusive HBT sites, embeds the interface into a routing DAG,
> and solves the die, layer and HBT assignment with a joint dynamic program; a
> strict-capacity 3D maze then scales the flow to 265k-net designs. On seven
> F2F benchmarks, against the released H3D implementation reproduced on the
> same machine, F2F-JDAG reduces detailed wirelength by 3.3%, vias by 4.2%,
> and HBT usage by 21.4%, removes the global-routing overflow that H3D leaves
> on the largest cases, and passes detailed routing with zero DRC and full
> joint connectivity on all seven designs, at 2.2x the runtime. We further
> show that the 2D RSMT is a lower bound for any 3D realization, quantify the
> remaining realization premium, and report a design-space study of which
> resource interactions do and do not reduce wirelength.

**Intro 逻辑（四段）**：
1. F2F 3D 的价值与难点：跨 die 连接必须经过 HBT 站点；站点是独占的 scarce
   resource；wire/via/HBT 在同一个 3D 资源账本里耦合。
2. 现有 H3D 的分阶段：投影 RSMT → 逆 DFS DP 定 HBT 数/位置区间 → 按 HBT
   切开跑 2D。优点是可扩展；缺点是接口计划在投影树上做、看不到拥塞与
   容量，HBT 数是字典序目标，GR 会留下 overflow。
3. 我们：统一账本 + portal DAG + joint DP + 严格容量迷宫；legal-by-
   construction；HBT 省 21%。
4. 结果与贡献 bullet；最后一段说明论文还量化了 2D RSMT 下界与实现溢价。

---

## 6. 研究性实验（论文的"analysis"章，差异化所在）

### 6.1 2D RSMT 下界与实现溢价（已做，`docs/v4meeting/steiner_realization.md`）

- 审计：逐网 FLUTE 骨架 vs 实际 GR 线长（`jdag_flute_audit`，默认关）。
- 结果：ethmac +5.13%、mor +1.40%、bp +4.40%；跨 die +8.7~10.3%；
  512+ 巨网 +11%（最坏 +19~20%）。
- 结论：任何 3D 实现都不可能低于投影 RSMT；剩余空间是实现溢价，不是树
  构造误差。**这是论文 "why is the gain 3% and not 10%" 的正面回答。**

### 6.2 组件级 3D 互补（已做，`docs/v4meeting/die_components.md`）

- bp net 813：die0 引脚 RSMT 5,078，实际 die0 走线 3,864；die1 7,522 →
  6,630；net 813 拆成 50 个 top + 46 个 bottom 组件。
- 结论：同一 die 的引脚簇通过另一 die 互连——3D 互补在组件级发生；
  "die 归属"不是硬下界。这是 H3D 分阶段分解合理性的机制解释。

### 6.3 设计空间/负结果（已做，`docs/v4meeting/*.md`、`docs/paper4/*.md`）

- HBT 权重 0–16：WL −0.39%~+1.5%，HBT +14%~−28%，无免费线长。
- via 权重 0.5–2：WL −0.36%~+1.3%，vias +2.3%~−2.8%。
- HBT 站点自由选择上界：bp 0.0037%。
- 整网 HBT 增删移：1,093 次 0 接受。
- 单 die 跨 die 互补（die-detour）：≤0.04%，至多 4 根网。
- FLUTE 引导顺序：+1.2~1.4%（2D 骨架 die-blind）。
- GPU 迷宫（GAMER sweep）：真实任务无净收益。
- joint DP 可扩展性：65 脚 DAG >2M 节点、545 脚 >6.5M，无法作用于巨网。
- 这些是论文的 "what does not work" 一节，展示研究深度，不是弱点。

### 6.4 详细布线的 GR→DR 差距（已做，`docs/v4meeting/detailed_aware.md`）

- 单 die 网 DR 比 GR 短 0.6–3.3%；跨 die 网 DR 长 4.9–7.2%；DR vias
  +25–36%；着陆点 access 中位 0.59 µm。
- 结论：剩余 detailed 差距在 TritonRoute 的引脚访问/多脚分支，不在
  guide 的形状；landing patch 只回收 0.066%。
- 这是 "why we stop at 3%" 的第二个证据。

---

## 7. 消融实验清单（必须有；已做/待做）

> 论文的 ablation 不是"再跑几个点"，而是回答"哪个设计选择带来了收益"。
> 绝大多数已经在本仓库里有数据；下表列出状态和数据位置。

| # | 消融 | 变体 | 状态 | 数据 |
| --- | --- | --- | --- | --- |
| A1 | 严格容量（核心） | strict Stage 3 vs H3D 的 overflow 结果 | 已有对照（H3D 9/268 vs 0） | `results_3D`、`h3d_zyx` |
| A2 | HBT 排他/容量 | 站点独占（硬） vs 软容量 | 部分（资源测试覆盖）；如需数值消融需加 config | `tests/paper4`、`tests/v4meeting` |
| A3 | 联合 vs 分阶段 | 我们的 JDAG vs H3D 作者二进制 | **主对照** | §3 |
| A4 | Stage-1 预算 | 0.1 / 1 / 3 / 10 s（maze 覆盖 vs DP 覆盖） | 已有（accelerated/cap10/mt8/CPU） | `docs/paper4/branch_summary.md` §2–§4 |
| A5 | HBT 权重 | 0/0.5/1/2/4/8/16 | 已有 | `result-3/v4meeting/hbt_weight/` |
| A6 | via 权重 | 0.5/1/1.5/2 | 已有 | 同上 |
| A7 | local PatternRoute | bp on/off（q 候选） | 已有（去掉 bp 的 pass → DR +0.216%） | `docs/paper4/v4trynext.md` |
| A8 | guide expansion | 0/1（flow 级） | 已有（mor −0.84%、jpeg −0.73%） | `docs/paper4/branch_summary.md` §2.3 |
| A9 | guide 输出线程 | 1/8（只影响 process wall，不影响 RT 口径） | 已有 | `docs/v4meeting/baseline.md` |
| A10 | GPU select | on/off（精确但无提速） | 已有 | `docs/paper4/gpu_maze_probe.md` |
| A11 | 落地 patch | on/off（同路线 dual） | 已有（−0.066% WL / −0.097% vias） | `docs/v4meeting/detailed_aware.md` |
| A12 | 负结果合集 | die-detour / FLUTE 顺序 / net 序 / stride / DP 审计 | 已有 | `docs/v4meeting/true3d.md`、`steiner_realization.md`、`die_components.md` |
| A13 | 同 DR 公平性 | 两套 guide 同一 OpenROAD build | **待做（P0）** | — |
| A14 | detailed 7/7 | DRC/joint/geometry/provenance | 已有 | `result-3/v4meetingdetail/b0_idle_run2` |

**优先补的三个数值消融**（如果时间允许）：
1. **A13 同 DR 交叉验证**（ethmac + bp）——公平性，最重要。
2. **A4 的预算扫描**：把 Stage-1 预算 0.1/10 s 的 per-case 表整理成
   "DP 覆盖的网数 vs 最终 WL"，说明 maze 是 workhorse，避免审稿人认为
   我们隐藏了 DP 的作用。
3. **A2 的软容量消融**：把 strict 关掉（允许 overflow）跑一遍，展示
   overflow vs WL 的 tradeoff；如果 config 不支持，可只做小 case。

---

## 8. 审稿人 Q&A（提前写好答案）

**Q1: 相对 H3D 的新意是什么？**
A: 三件事：(1) 统一严格资源账本 + HBT 独占（H3D 的接口计划资源盲）；
(2) joint Die-Layer-HBT 形式化（H3D 是 HBT 数→位置→2D 的字典序分解）；
(3) 0 overflow + HBT −21% + 完整 detailed 验证。WL −3.3% 是结果，不是
唯一卖点。

**Q2: 只有 3% WL，值得一篇论文吗？**
A: 同时有 vias −4.2%、HBT −21.4%、overflow 0 vs 9/268、7/7 detailed
DRC 0；HBT 是 F2F 最稀缺的 3D 资源；另外论文给出了 2D RSMT 下界与
realization premium 的量化，解释了 3% 是"接近结构上限"而不是"没做好"。

**Q3: Runtime 2.2×，怎么解释？**
A: quality-first：严格容量迷宫 + 全 3D 搜索；给出 Pareto（v2 373 s →
accelerated 195.83 s），并说明并行化/增量搜索是 future work。不要
声称 runtime 更优。

**Q4: joint DP 只跑了很少的网，maze 才是主力？**
A: 如实写：Stage-1 预算下 DP 处理小/中网，maze 处理其余；DP 是形式化
核心，资源模型/严格事务由 maze 继承。A4 的预算扫描证明 maze 的质量
与 DP 一致（accelerated 与 cap10 的 detailed 差 0.011%）。**不要假装
DP 布了巨网。**

**Q5: 详细布线公平吗？**
A: 同 benchmarks、同 HBT 阵列；作者二进制复现与论文偏差 ≤0.3%；
A13 的同 DR 交叉验证放附录；如未做，明确写 limitation。

**Q6: 可复现吗？**
A: SHA256 manifest、7/7 provenance、DP 等价性测试（5000 Interval/BS +
400 Naive）、16 资源场景测试、20 账本一致性检查；开源/附代码。

---

## 9. 论文结构（建议 9 节，双栏 10–12 页）

1. **Introduction**（1.25 页）：F2F 资源耦合 → H3D 分阶段的接口损失 →
   我们的联合/合法构造 → 贡献与结果。
2. **Related Work**（0.75 页）：3D IC 布线、H3D、CUGR、F2F 详细布线；
   明确与 H3D 的差异（接口资源盲、字典序 HBT、overflow）。
3. **Resource Model and Problem**（1 页）：统一账本（wire/via/HBT）+
   严格容量 + 独占站点 + 合法构造定义；输入/输出。
4. **Joint Formulation**（1.5 页）：portal-embedded DAG、统一层状态、
   Interval/BS-JDP/Adaptive；正确性（等价性测试）。
5. **Scalable Implementation**（1.5 页）：strict-capacity 3D maze + HBT
   事务 + 阶段预算 + 加速（GPU select 精确、guide 多线程）；265k nets。
6. **Experimental Setup**（0.75 页）：7 benchmarks、作者二进制基线、
   detailed 验证流程、provenance、计时口径。
7. **Results**（2 页）：Table 1 主表；A1–A14 消融；Pareto；stage 分解；
   overflow/合法性；7/7 detailed。
8. **Analysis: The 3D Realization Premium**（1.5 页）：RSMT 下界、溢价
   分解（跨 die/巨网）、组件级互补、负结果研究（什么没用）。
9. **Conclusion & Future Work**（0.5 页）：联合优化的可扩展性（层次化
   DAG）与 detailed 协同是未来方向。

图表清单：Table 1 主表；Table 2 消融；Fig.1 节省柱状图；Fig.2 Pareto；
Fig.3 stage 时间；Fig.4 premium；Fig.5 组件级互补示意（net 813）。

---

## 10. 红线与风险

1. **一套基线**：主表只用 zyx（或只用论文 Ours）；不要把 results_3D 和
   zyx 混在同一张表。RT 分母用 86–88 s，不用 114 s。
2. **不夸大**：WL 3.1–3.5%、vias 4.0–4.5%、HBT 21.4%；RT 2.2–2.4×；
   不写 5%、不写 1.92×。
3. **DP 覆盖如实写**：Stage-1 预算 + maze 主力；A4 的表必须放进论文。
4. **Detailed 公平性**：A13 或 limitation；不能默默用两个 DR build 比较。
5. **统一版本**：最终数必须是 run2（195.83 s）这一套 GR+detailed；不要
   把 206.33 s 的时间配 run2 的 detailed。
6. **负结果不是丢人**：A12 的研究章节是差异化；审稿人喜欢"知道边界"的
   论文。
7. **不伪造/不隐藏**：所有数字可追溯到 `result-3/`、`results_3D/`、
   `h3d_zyx/`；缺失就写 NA。

---

## 11. 下一步清单（按优先级）

**P0（论文必需）**
1. 冻结最终对：run2 GR + b0_idle_run2 detailed；把 manifest/config/SHA256
   写进 artifact 附录。
2. 基线统一：主表改 zyx；论文 per-case 数字进附录；删除/降级 results_3D
   的旧表。
3. **A13 同 DR 交叉验证**：至少 ethmac + bp，两套 guide 同一 OpenROAD
   build；把结果放附录。
4. 整理 A4（Stage-1 预算）与 A5/A6（权重）的 per-case 表，作为消融。
5. 画 Fig.1/Fig.2/Fig.3；写 Table 1/2。
6. 用 `h3d-dp.md` 写 Background/Related Work（附录 B 草稿）；如需，跑
   aes/tiny 的 h3d-dp paper 配置做复现保真度交叉验证（附录 C）。

**P1（增强）**
7. A2 软容量消融（若 config 可做）；overflow 分析。
8. 把 §6 的研究性实验压缩成 2–3 页的 analysis 章。
9. 审稿 Q&A 的完整答案 + limitation 段。

**P2（可选/后续）**
10. 层次化 joint 优化（粗粒度交叉计划 + 局部布线 + 迭代）作为 future work，
   或下一篇论文。
11. 并行化/增量搜索降低 2.2× 的 runtime。

---

## 附录：数据位置与口径

- 我方最终 GR：`result-3/v4meeting/baseline/root_run2/<case>/output/`
  （`routing_statistics.json`、`route_edges.tsv`、`hbt_assignment.tsv`）。
- 我方最终 detailed：`result-3/v4meetingdetail/b0_idle_run2/<case>/`
  （`report.json`、`top|bottom/routed.def`、`detail.json`）。
- H3D 作者二进制：`/home/wanghh/h3d/h3d_zyx/install/bin/route`；
  GR 汇总 `install/results/global_routing_summary.csv`；
  detailed 汇总 `detailed_routing/benchmark_summary.csv`；
  与论文对照 `detailed_routing/paper_comparison.{csv,md}`。
- 旧 H3D 批次：`results_3D/results-3/global_routing_summary.csv`、
  `results_3D/detail-routing-3/detail-routing_before_identifier_recheck.csv`
  （ariane 详细失败，勿作主表）。
- 算法文档：`docs/paper4/algorithm.md`、`correctness.md`、`reproduce.md`。
- 研究性分析：`docs/v4meeting/steiner_realization.md`、
  `die_components.md`、`true3d.md`、`detailed_aware.md`。
- 消融/负结果：`docs/paper4/branch_summary.md`、`v4trynext.md`、
  `gpu_maze_probe.md`、`docs/v4meeting/hbt_*.md`。

**计时口径**：我们的 `routing_total_seconds`（router entry → final
commit，不含 guide 输出）；H3D 的 `router_reported_seconds`。两边都是
单线程 GR 时间，可直接比。

---

## 附录 B：H3D 流程与 Related Work 英文草稿（可直接改写）

> 用途：论文 §2 Background / Related Work。事实依据 `h3d-dp.md`（对
> h3d-dp 分支源码的分析）与作者二进制的行为；引用用 H3D 原文，不要把
> 内部文档写进参考文献。

**Background: the H3D flow.**

> H3D is the closest prior work. It decomposes F2F 3D global routing into a
> projected-tree interface plan followed by independent per-die routing. The
> two dies are imported as separate design databases with their own
> single-die resource graphs; the only shared structure is the set of legal
> HBT sites. For each net, the pins of both dies are projected onto a common
> 2D plane and a FLUTE Steiner tree is built on the projection. A linear-time
> DP then assigns every tree edge to a die while minimizing the number of HBT
> terminals (a node is charged one terminal when its incident edges use both
> dies); the DP is exact for the terminal count on the fixed projected
> topology. A second DP places the terminals: for every movable node it
> derives a continuous optimal region (the median interval of the children's
> region endpoints), generates discrete candidates (all legal sites inside
> the region plus the nearest sites in each of the eight directions), and
> minimizes pure Manhattan wirelength over these candidates. The net is then
> cut at the terminals into same-die sub-nets, a fixed landing pad is created
> for each terminal, and each sub-net is immediately pattern-routed on its
> die. After all nets, capacities are synchronized with the landing pads and
> each die runs congestion repair and, if needed, maze rerouting. The paper
> flow and an enhanced variant differ in the candidate domains, the split and
> topology inheritance, and site reservation; the released binary implements
> the paper flow.

**Why the decomposition matters.**

> Two properties motivate our work. First, the interface plan is fixed before
> any single-die routing and never queries wire or via congestion or
> capacity: the terminal count is minimized lexicographically on the projected
> tree, and the terminal positions minimize pure Manhattan wirelength over a
> pruned candidate set, which is not guaranteed to contain the full-domain
> optimum. Second, the two dies remain separate resource graphs joined only
> at the terminal sites, so wire and via capacity are absent from the
> interface decision. On the released implementation we observe 9 and 268
> units of residual wire overflow on ariane and bp, respectively, which the
> subsequent detailed router has to absorb.

**Contrast with F2F-JDAG.**

> In contrast, F2F-JDAG treats the two dies and the interface as one resource
> system. Wire tracks, vias with their landing footprints, and HBT sites live
> in a single ledger; HBT sites are exclusive and capacity-one; and the die,
> layer, and HBT assignment is solved jointly with congestion prices instead
> of a terminal-count-first decomposition. Its final stage enforces capacity
> strictly, so the produced guides are legal by construction. On seven F2F
> benchmarks, against the released H3D implementation, F2F-JDAG uses 21.4%
> fewer HBTs and achieves 3.3% lower detailed wirelength and 4.2% fewer vias
> with zero wire/via overflow, at 2.2x the runtime. We then quantify the
> remaining gap: the projected 2D RSMT is a lower bound for any 3D
> realization, and the residual realization premium (about 4-5% aggregate,
> 8.7-10.3% on cross-die nets, and 11-20% on the largest nets) lives in the
> detailed realization, not in the Steiner topology.

**写作注意**：
- "9/268 overflow" 用作者二进制（zyx）的 `global_routing_summary.csv`；
  不要用 results_3D 的旧值（bp 93）混写。
- "pruned candidate set, not guaranteed full-domain optimum" 是源码分析
  的结论（h3d-dp.md §7.8）；论文里表述为 "the released flow's terminal
  placement uses a pruned candidate set" 即可，不必引用内部文档。
- 不要写 "H3D fails detailed routing"；zyx 复现 7/7 DRC 0。只写它的 GR
  留有 overflow。

---

## 附录 C：h3d-dp 复现的用途（可选）

`h3d-dp` 分支是你的 H3D 代码复现，源码解析见 `h3d-dp.md`。它在论文里的
合理用途只有两个：

1. **Background 的准确性**：三份 DP、paper/enhanced 配置、候选裁剪、
   两 die 独立资源图——这些细节用于 §2 的准确描述和 "interface plan is
   resource-blind" 的论证。
2. **可选的复现保真度交叉验证**：在 1–2 个 case（aes/tinyRocket）上跑
   h3d-dp 的 paper 配置，与作者二进制比较 WL/HBT。如果接近，可在附录
   写 "our reimplementation reproduces the released flow within X%"；
   如果不接近，不要写，改用作者二进制。

**不要**：把 h3d-dp 的数字放进主表；不要用它替代作者二进制基线；不要
在论文里引用内部解析文档。主基线永远是作者二进制 + zyx 详细布线。
