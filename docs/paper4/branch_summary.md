# F2F-JDAG 分支汇总与逐案例结果（截至 2026-12-26）

本文按分支记录"思路 → 关键结果数据 → 结论"。所有数字来自各候选目录下的
`summary.csv`、`routing_statistics.json`、`report.json` 和官方 H3D 结果
文件；H3D 比值统一用 `scripts/paper4/compare_h3d_files.py` 计算（7 案例
均值）。未通过/未验证的数据不写成 0。

## 0. 一页速览

| 分支 | HEAD | 定位 | 最终结果 | 详细验证 |
| --- | --- | --- | --- | --- |
| `paperV4` | 6353f7d | 完成整套 F2F-JDAG 并产出发布版 | 发布 final（v1）7/7；后优化 v2 单线程 **373.7 s**，Q 0.8838 | final 7/7；v2 7/7 |
| `paperV4try` | c8bd029 | 单线程时间下探 + WL 边界 | cap10 **313.4 s**，Q **0.8807**，RT 2.536；mt8 8 线程 Q 0.8806、RT 2.177 | cap10 7/7；mt8 7/7 |
| `paperV4tryTwo` | 14399d4 | 多拓扑 joint DP 探针 | 负结果：MST 拓扑平均差 5–11% | 无新候选 |
| `paperV4Teatry` | 29b6b9a | HBT 研究、GPU、multiportal | 快速 multiportal **221.2 s**、Q **0.8479**、RT 2.147 | 7/7 |
| `v4try` | 81e8534 + 工作区 | Stage-3 运行时精确优化 | 新质量模式 **262.6 s**（−16.2%），Q 0.8807、RT 2.365；detailed WL +0.0018% | 7/7 |
| `v4trysoon` | 95ff5bd + 工作区 | GPU 选点、guide 输出并行、Stage 1 减半 | **加速质量模式 206.3 s**（原始单次；同配置空载 3 次中位 **196.7 s**），detailed WL 12,170,653、vias 5,647,160、HBT 61,834、Q 0.8806 | 7/7 |
| `v4trynext` | 5aa4b0b + 未提交实验 | 逐项尝试 + bp 逐案例配置审计 + q 质量候选 | q 的 GR WL −0.508%/vias −1.83%，但 detailed **+0.076% WL / +0.251% vias**（bp +0.216%/+0.746%）→ **否决**；206.3 s 基线不变 | q 7/7 PASSED（但 WL/vias 变差） |
| `v4meeting` | fa49fc1 | 资源模型核查、HBT 研究、H7 detailed-aware、landing patch | 资源模型审计 16+20 测试通过；H2 0/1093、H5 上界≈0、T1/T2 无收益；**landing patch** ethmac 同路线 detailed WL −0.066%、vias −0.097%、DRC 0 | ethmac 干净 dual A/B；mor 指示性 |

分支关系：

```
paperV4 (6353f7d  发布 final + v2 单线程)
  └─ paperV4try (c8bd029  10 s cap 单线程 + mt8 8 线程)
       ├─ paperV4tryTwo (14399d4  MST 拓扑探针，负结果)
       └─ paperV4Teatry (29b6b9a  multiportal 快速模式)
             └─ v4try (81e8534 + 95ff5bd  运行时精确优化)
                  └─ v4trysoon (95ff5bd  GPU 选点 + guide 并行 + 加速质量模式)
                       ├─ v4trynext (5aa4b0b + 未提交实验  q 质量候选，detailed 否决)
                       └─ v4meeting (fa49fc1  资源模型/HBT 研究/H7/landing patch)
```

---

## 0.1 最新补录速览（2026-12-26）

本速览补录 §24 之后新增的 `finaltry-time4`、`finaltry-ctssta`、`finaltry-coopt`、
`finaltry_experiment`，并把 `finaltry` ~ `finaltry-time3` 的最新总体/详细结果放在一起；
详细记录见 §§25–29，全 40 个本地分支的归类见 §29。其余 18 个历史分支的
GR/详细结果已在 §29.2 按实际产物补齐（含 `change3dResultsOne`、`new3D`、`final3D`、
`finalopt`、`native3d`、`timeopt`、`update3D`、Pareto 及 H3D 参考结果）；
没有全 7 case 详细报告的明确标为 NA。

| 分支 | 代码点/关系 | 总体布线（GR-only） | 详细布线 | 详细验证 | 数据/备注 |
| --- | --- | --- | --- | --- | --- |
| `finaltry` | `5ee1838` | 126.850 s；WL 11,608,771.3 / vias 3,834,346 / HBT 61,770；7/7 SUCCESS | 12,172,763 / 5,647,308 / 61,770；DRC 0 | 7/7 PASSED | `result-3/v4time/finaltry2_r10` + `detail_finaltry2_r10`；§20.4 |
| `finaltry-time` | `7f74a5a` | E_r6 106.948 s；7/7 SUCCESS | 12,172,426 / 5,645,828 / 61,770；DRC 0 | 7/7 PASSED | `result-3/finaltry_time/E_r6` + `detail_E_r6`；§21.5 |
| `finaltry-time2` | `f55c6d6` | H_r6 87.036 s（C 阵列）；B_r7 85.816 s（B 阵列）；均 7/7 SUCCESS | H_r6：12,172,420 / 5,645,857 / 61,770；B_r7：12,192,607 / 5,645,092 / 61,175；DRC 0 | 7/7 PASSED | `finaltry_time2/H_r6` + `detail_H_r6`；`B_r7` + `detail_B_r7`；§§22–23 |
| `finaltry-time3` | `edee172` | W_r6 62.657 s（10 轮 min）；7/7 SUCCESS | 12,192,065 / 5,644,613 / 61,175；DRC 0 | 7/7 PASSED | `finaltry_time3_v4/W_r6` + `detail_W_r6`；§24 |
| `finaltry-time4` | `e325b1d` | H 组 10 轮均值：RT 75.065 s，WL 11,564,001.8，vias 3,766,720.6，HBT 61,225；G 组 GPU 增量均值 67.850 s；70/70 SUCCESS | **未运行（NA）** | — | `result-3/finaltry_time4/H_10run_summary.md`、`gpu_inc_G_10run_summary.md`；§25 |
| `finaltry-ctssta` | `38ef67e`（基于 time3 代码） | 无新 GR；复用 W_r6 62.657 s | 无新 detailed；复用 W_r6 12,192,065 / 5,644,613 / 61,175 | 复用 W_r6 7/7 PASSED；时序为 Open3DBench/AES proxy，其余 6 case UNVERIFIED/NA | `result-3/ctssta_probe`、`result-3/hbtTimingStudy`；§26 |
| `finaltry-coopt` | `40eef3b`（基于 time3） | r1：140.433 s，WL 11,559,155.9（-0.769%），vias 3,760,753，HBT 61,220；r2：67.251 s，WL 11,530,873.7（-1.012%），vias 3,918,811，HBT 63,001；均 7/7 SUCCESS | r1：**未运行（NA）**；r2：12,143,202 / 5,678,379 / 63,001；DRC 0 | r2 7/7 PASSED（provenance PASSED）；相对 W_r6 detailed WL -0.401%，但 HBT +2.985%、vias +0.598%、GR 时间 +7.3% | `result-3/finaltry_coopt/r1`、`r2`、`detail_r2`；`docs/paper4/coopt_r2_record.md`；§27 |
| `finaltry_experiment` | `d9f7670`（基于 finaltry） | B 组 GR 3 次：135.221 / 126.942 / 132.587 s（中位 132.587 s）；C 组同窗中位 130.317 s；B/C 均 7/7 SUCCESS | B 组 detailed：12,193,372 / 5,645,188 / 61,175，DRC 0；C 组引用 `finaltry2_r10`：12,172,763 / 5,647,308 / 61,770 | B 组 7/7 PASSED；`08_sensitivity/detail_G0` 仅 2/7（ethmac/mor1kx），不构成完整验证 | `result-3/finaltry_experiment/09_final_report/final_report.md`、`02_fairness/detail_B_r3`；§28 |

---

## 1. `paperV4`：完整实现与发布版

**思路.** 按最初算法完成真实的 F2F-JDAG：统一 bonded 坐标系、portal 嵌入
式 DAG、Die-Layer-HBT 联合 DP（Naive/Interval/BS-JDP/Adaptive）、严格线/
孔/HBT 容量、七案例真实 TritonRoute 详细验证、SHA256 输入清单。先产出发布
版（`result-3/paper4/final`），再在同一分支做后优化。

### 1.1 发布 final（v1）逐案例

| Benchmark | router wall (s) | GR WL (um) | HBT | detailed WL (um) | detailed vias | HBT | DRC | status | ΔWL vs H3D | ΔHBT vs H3D |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- | ---: | ---: |
| aes | 9.03 | 132,793.5 | 408 | 151,806 | 125,207 | 408 | 0 | PASSED | +0.10% | −22.43% |
| tinyRocket | 16.64 | 305,636.6 | 1,971 | 328,884 | 207,489 | 1,971 | 0 | PASSED | −2.36% | −9.55% |
| ethmac | 15.46 | 372,694.4 | 3,835 | 395,738 | 217,541 | 3,835 | 0 | PASSED | −9.92% | −22.59% |
| mor1kx | 53.29 | 1,269,111.2 | 4,714 | 1,343,689 | 560,316 | 4,714 | 0 | PASSED | +0.96% | −38.49% |
| jpegencode | 131.44 | 2,370,217.4 | 17,476 | 2,499,790 | 1,427,779 | 17,476 | 0 | PASSED | −0.57% | −10.41% |
| ariane | 153.42 | 2,910,135.9 | 15,850 | 3,098,466 | 1,400,661 | 15,850 | 0 | PASSED | −1.39% | −18.73% |
| bp | 717.16 | 4,259,719.5 | 17,709 | 4,447,120 | 2,000,467 | 17,709 | 0 | PASSED | −5.40% | −27.17% |
| **总计** | **1,096.43** | **11,620,308.5** | **61,963** | **12,265,493** | **5,939,460** | **61,963** | **0** | **7/7** | **−2.65%** | **−21.34%** |

聚合：Q_norm 0.88003、平均 RT 比值 8.698（相对 H3D 的
`router_reported_seconds`）、平均 WL 变化 −2.65%、平均 HBT 变化 −21.34%。
来源：`result-3/paper4/final/summary.csv`、`final_detailed.json`。

### 1.2 v2 单线程候选（分支最后一次 7/7 验证）

配置：dense maze workspace（`jdag_maze_dense_nodes=4000000`）、缩减 Stage-1
预算（2 / 3.5 / 3 / 9 / 30 / 22 / 45 s）、`jdag_order=pin_hpwl`（bp 用 hpwl）。

| Benchmark | router wall (s) | GR WL (um) | HBT | Stage 3 (s) | detailed WL (um) | detailed vias | DRC | WL/H3D | via/H3D | HBT/H3D | RT/H3D |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| aes | 3.87 | 132,892.2 | 406 | 1.62 | 151,915 | 125,297 | 0 | 1.0004 | 0.9972 | 0.7748 | 2.229 |
| tinyRocket | 7.61 | 306,139.7 | 1,968 | 3.60 | 329,814 | 208,587 | 0 | 0.9849 | 1.0119 | 0.9082 | 2.472 |
| ethmac | 7.86 | 373,127.0 | 3,824 | 4.13 | 396,022 | 217,526 | 0 | 0.9115 | 0.9777 | 0.7801 | 2.445 |
| mor1kx | 26.37 | 1,269,260.3 | 4,707 | 15.42 | 1,343,647 | 559,982 | 0 | 1.0118 | 0.9987 | 0.6150 | 2.819 |
| jpegencode | 58.61 | 2,372,724.8 | 17,446 | 24.45 | 2,502,927 | 1,428,594 | 0 | 0.9993 | 1.0105 | 0.9005 | 2.346 |
| ariane | 67.50 | 2,912,603.4 | 15,842 | 40.54 | 3,102,131 | 1,405,348 | 0 | 0.9921 | 1.0103 | 0.8162 | 2.755 |
| bp | 201.83 | 4,239,425.1 | 17,717 | 140.97 | 4,436,137 | 1,980,309 | 0 | 0.9439 | 0.9979 | 0.7345 | 4.280 |
| **总计/均值** | **373.65** | **11,606,172.5** | **61,910** | | **12,262,593** | **5,925,643** | **0** | **0.9777** | **1.0006** | **0.7899** | **2.764** |

聚合：Q_norm **0.8838**。7/7 详细验证 PASSED（`result-3/paper4detail/singlefast_v2`）。
注意：vias/H3D 均值略高于 1（1.0006），即 v2 的详细孔数与 H3D 持平。

### 1.3 其他已验证候选

同分支还有 8 线程 uniform 候选与 fastfinal（详细 7/7），属于后优化尝试；
单线程主线以 v2 为准。

---

## 2. `paperV4try`：单线程时间下探与 WL 边界

**思路.** 在 v2 上回答两个问题：(a) 单线程还能压到多快；(b) 固定权重/拓扑
下 WL 还有多少余量。做法：Stage-1 预算扫描（10 s cap）、guide expansion
（普通 / spare-aware）、DRT 旋钮、协商拥塞 Stage 3、权重/顺序/stride 扫描，
以及 dense landing-line membership 的实现加速。

### 2.1 cap10 单线程候选（10 s Stage-1 cap）

| Benchmark | router wall (s) | GR WL (um) | HBT | Stage 1 (s) | Stage 3 (s) | detailed WL (um) | detailed vias | DRC | WL/H3D | via/H3D | HBT/H3D | RT/H3D |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| aes | 3.93 | 132,892.2 | 406 | 2.01 | 1.68 | 151,829 | 122,375 | 0 | 0.9998 | 0.9739 | 0.7748 | 2.264 |
| tinyRocket | 7.68 | 306,139.7 | 1,968 | 3.52 | 3.66 | 327,956 | 202,376 | 0 | 0.9794 | 0.9817 | 0.9082 | 2.493 |
| ethmac | 8.32 | 373,127.0 | 3,824 | 3.01 | 4.46 | 393,201 | 210,286 | 0 | 0.9050 | 0.9452 | 0.7801 | 2.590 |
| mor1kx | 26.42 | 1,269,260.3 | 4,707 | 9.02 | 15.40 | 1,331,476 | 521,481 | 0 | 1.0026 | 0.9300 | 0.6150 | 2.824 |
| jpegencode | 40.98 | 2,372,783.6 | 17,444 | 10.00 | 26.73 | 2,485,887 | 1,386,426 | 0 | 0.9925 | 0.9806 | 0.9004 | 1.640 |
| ariane | 58.46 | 2,912,632.8 | 15,842 | 10.01 | 43.71 | 3,080,517 | 1,330,717 | 0 | 0.9852 | 0.9567 | 0.8162 | 2.386 |
| bp | 167.64 | 4,239,108.0 | 17,717 | 10.00 | 139.33 | 4,398,455 | 1,873,580 | 0 | 0.9359 | 0.9441 | 0.7345 | 3.555 |
| **总计/均值** | **313.44** | **11,605,943.6** | **61,908** | | | **12,169,321** | **5,647,241** | **0** | **0.9715** | **0.9589** | **0.7899** | **2.536** |

聚合：Q_norm **0.8807**。7/7 详细验证 PASSED、DRC 0、几何通过、联合互连
通过、provenance 0 errors。来源：`result-3/paper4/singlefast_cap10/summary.csv`、
`result-3/paper4detail/singlefast_cap10`、`summary_h3d_files.json`。

### 2.2 mt8 8 线程候选

| Benchmark | detailed WL (um) | detailed vias | HBT | WL/H3D | via/H3D | HBT/H3D | RT/H3D |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| aes | 151,632 | 122,074 | 406 | 0.9985 | 0.9715 | 0.7748 | 1.660 |
| tinyRocket | 327,956 | 202,376 | 1,968 | 0.9794 | 0.9817 | 0.9082 | 1.918 |
| ethmac | 393,182 | 209,933 | 3,825 | 0.9050 | 0.9436 | 0.7803 | 1.965 |
| mor1kx | 1,331,331 | 521,618 | 4,707 | 1.0025 | 0.9303 | 0.6150 | 2.317 |
| jpegencode | 2,486,042 | 1,386,615 | 17,448 | 0.9925 | 0.9808 | 0.9006 | 1.608 |
| ariane | 3,080,480 | 1,330,871 | 15,836 | 0.9851 | 0.9568 | 0.8159 | 2.302 |
| bp | 4,398,622 | 1,873,669 | 17,717 | 0.9359 | 0.9442 | 0.7345 | 3.473 |
| **总计/均值** | **12,169,245** | **5,647,156** | **61,907** | **0.9713** | **0.9584** | **0.7899** | **2.177** |

聚合：Q_norm **0.8806**。8 线程，RT 比值优于单线程 cap10（2.177 vs
2.536）；与单线程质量点相比 WL/HBT 基本一致。详细 7/7 PASSED。

### 2.3 主要负结果（WL 边界探针）

| 实验 | 结果 | 结论 |
| --- | --- | --- |
| spare-aware guide 扩 1 gcell（detailed） | mor1kx −0.906%、jpegencode −0.670%、aes −0.057%；DRT 时间 2–5× | 有收益但属于 flow 级；H3D 参考用 stock guide，需单独说明公平性 |
| 普通 guide 扩 1 gcell | mor −0.84%、jpeg −0.73%、aes +0.11% | 不一致且贵 |
| guide 扩 2 gcell | mor 与基线完全相同 | 饱和 |
| WL polish 重路由 | aes 13,158 / ethmac 23,900 / mor 57,521 次，0 接受 | 迷宫是确定性不动点 |
| 线重 2/3/5/10 | mor WL −0.56%/−0.75%/−0.87%/−0.81%，HBT +21%/+33%/+44%/+61% | 拿 HBT 换 WL，Q 变差 |
| HBT 重 1/2/8 | WL +0.02%/−0.20%/+0.40% | 无免费 WL |
| via 重 0/0.5 | WL −0.02%/−0.36%，vias 最多 +27% | 不划算 |
| 拥塞/溢出重 0/0.5 | WL 不变 | 无影响 |
| portal width 64/128 | WL 差 ≤0.01% | 饱和 |
| Stage 2 rip-up 10 s | ethmac 89 网接受、WL 不变；mor 0 接受、+10 s | 无收益 |
| sparse stride 2 | aes/ethmac/mor 差 ≤0.02% | 无影响 |

结论：v2 在固定权重/拓扑下已到 WL Pareto 前沿；再降 WL 需要换形式。

---

## 3. `paperV4tryTwo`：多拓扑 joint DP 探针（负结果）

**思路.** 判断 joint DP 对拓扑候选是否敏感：可配置探针把"投影 gcell 上的
直角 MST + 对角边 L 形 Steiner 点"（T1）与 FLUTE 投影拓扑（T0）在同一冻结
资源视图下逐网比较，不提交路由。

| case | 比较网数 | T1 赢 | T0 赢 | 平 | 平均 proxy 比 T1/T0 |
| --- | ---: | ---: | ---: | ---: | ---: |
| aes | 1,749 | 178 (10%) | 1,047 (60%) | 524 | 1.048 |
| ethmac | 1 | 0 | 1 | 0 | 1.074 |
| mor1kx | 20 | 0 | 20 | 0 | 1.111 |
| bp | 0 | - | - | - | - |

MST 拓扑平均差 5–11%，只在约 10% 的网上赢；双拓扑各跑一次 DP 换这点收益
不划算，放弃。该分支没有新候选，cap10 基线不变。

---

## 4. `paperV4Teatry`：HBT 研究、GPU 探针、multiportal 快速模式

**思路.** 导师任务三条线：(1) HBT 资源使用与性能影响、全局 HBT 分配；
(2) 详细布局式 HBT 局部调整；(3) GPU 加速迷宫。随后集中攻击 bp Stage-3
瓶颈：巨大多扇出跨 die 网的 multiportal 分解（混合 cell 选 portal、两 die
PatternRoute、Kruskal 树后提交）。

### 4.1 快速 multiportal：全局/详细逐案例

GR（基线 = cap10 单线程）：

| Benchmark | 基线 wall (s) | fast wall (s) | fast Stage 3 (s) | 基线 GR WL (um) | fast GR WL (um) | ΔGR WL | 基线 HBT | fast HBT | ΔHBT |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| aes | 3.93 | 3.53 | 1.25 | 132,892.2 | 133,039.2 | +0.111% | 406 | 381 | −6.16% |
| tinyRocket | 7.68 | 7.43 | 3.33 | 306,139.7 | 306,461.0 | +0.105% | 1,968 | 1,961 | −0.36% |
| ethmac | 8.32 | 7.82 | 4.09 | 373,127.0 | 373,187.9 | +0.016% | 3,824 | 3,822 | −0.05% |
| mor1kx | 26.42 | 26.26 | 15.22 | 1,269,260.3 | 1,269,409.4 | +0.012% | 4,707 | 4,701 | −0.13% |
| jpegencode | 40.98 | 38.84 | 24.11 | 2,372,783.6 | 2,378,756.0 | +0.252% | 17,444 | 17,189 | −1.46% |
| ariane | 58.46 | 44.61 | 26.78 | 2,912,632.8 | 2,954,758.8 | +1.446% | 15,842 | 14,449 | −8.79% |
| bp | 167.64 | 92.71 | 50.32 | 4,239,108.0 | 4,481,459.1 | +5.717% | 17,717 | 8,209 | −53.67% |
| **总计** | **313.44** | **221.20** | | **11,605,943.6** | **11,897,071.4** | **+2.51%** | **61,908** | **50,712** | **−18.08%** |

Detailed（全部 7/7 PASSED、DRC 0、联合互连通过、几何通过、provenance 0
errors）：

| Benchmark | 基线 detailed WL (um) | fast detailed WL (um) | Δ detailed WL | fast detailed vias | fast HBT | WL/H3D | via/H3D | HBT/H3D | RT/H3D |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| aes | 151,829 | 151,899 | +0.046% | 122,370 | 381 | 1.0003 | 0.9739 | 0.7271 | 2.031 |
| tinyRocket | 327,956 | 328,333 | +0.115% | 202,324 | 1,961 | 0.9805 | 0.9815 | 0.9049 | 2.412 |
| ethmac | 393,201 | 393,206 | +0.001% | 209,958 | 3,822 | 0.9050 | 0.9437 | 0.7797 | 2.434 |
| mor1kx | 1,331,476 | 1,331,619 | +0.011% | 521,735 | 4,701 | 1.0027 | 0.9305 | 0.6142 | 2.807 |
| jpegencode | 2,485,887 | 2,492,470 | +0.265% | 1,386,109 | 17,189 | 0.9951 | 0.9804 | 0.8872 | 1.555 |
| ariane | 3,080,517 | 3,124,742 | +1.436% | 1,324,408 | 14,449 | 0.9993 | 0.9521 | 0.7444 | 1.821 |
| bp | 4,398,455 | 4,650,027 | +5.720% | 1,816,062 | 8,209 | 0.9894 | 0.9151 | 0.3403 | 1.966 |
| **总计/均值** | **12,169,321** | **12,472,296** | **+2.49%** | **5,582,966** | **50,712** | **0.9818** | **0.9539** | **0.7140** | **2.147** |

聚合：Q_norm **0.8479**（六案例剔除 H3D ariane 详细失败：WL 0.979、vias
0.954、HBT 0.709、RT 2.201、Q 0.844）。来源：
`result-3/paper4/multiportal/fast_final`、`result-3/paper4detail/multiportal_fast`、
`summary_h3d_files.json`。

### 4.2 HBT 使用统计（cap10 候选）

| Benchmark | used HBT | legal sites | utilization | nets with HBT | mean HBT/net | max HBT/net | conflicts |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| aes | 406 | 2,601 | 15.6% | 381 | 1.07 | 8 | 0 |
| tinyRocket | 1,968 | 7,056 | 27.9% | 1,940 | 1.01 | 6 | 0 |
| ethmac | 3,824 | 10,201 | 37.5% | 3,487 | 1.10 | 9 | 0 |
| mor1kx | 4,707 | 25,921 | 18.2% | 2,927 | 1.61 | 9 | 0 |
| jpegencode | 17,444 | 50,625 | 34.5% | 16,001 | 1.09 | 28 | 0 |
| ariane | 15,842 | 78,961 | 20.1% | 12,718 | 1.25 | 44 | 0 |
| bp | 17,717 | 114,921 | 15.4% | 3,615 | 4.90 | 101 | 0 |

### 4.3 HBT 权重扫描（只改 `weights.hbt`）

| Benchmark | HBT weight | GR WL (um) | ΔWL | HBT | ΔHBT | vias |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| mor1kx | 1 | 1,265,898.2 | −0.265% | 5,105 | +8.46% | 354,920 |
| mor1kx | 2 | 1,266,717.2 | −0.200% | 4,986 | +5.93% | 354,072 |
| mor1kx | 4 (candidate) | 1,269,260.3 | 0 | 4,707 | 0 | 351,931 |
| mor1kx | 8 | 1,274,132.3 | +0.384% | 4,315 | −8.33% | 348,892 |
| mor1kx | 16 | 1,282,181.6 | +1.018% | 3,901 | −17.12% | 345,673 |
| ethmac | 1 | 373,190.0 | +0.017% | 3,893 | +1.80% | 153,893 |
| ethmac | 2 | 373,051.4 | −0.020% | 3,870 | +1.20% | 153,707 |
| ethmac | 4 (candidate) | 373,127.0 | 0 | 3,824 | 0 | 153,221 |
| ethmac | 8 | 373,322.3 | +0.052% | 3,744 | −2.09% | 152,467 |
| bp | 2 | 4,240,613.7 | +0.036% | 18,785 | +6.03% | 1,224,243 |
| bp | 4 (candidate) | 4,239,108.0 | 0 | 17,717 | 0 | 1,215,920 |
| bp | 8 | 4,255,903.8 | +0.396% | 15,605 | −11.92% | 1,198,220 |

交换率约 0.03–0.06% WL / 1% HBT，两个方向都不划算；权重 4 位于拐点。

### 4.4 HBT detailed Pareto（bond-budget 变体）

| Benchmark | weight | HBT | ΔHBT | detailed WL (um) | ΔWL | detailed vias | Δvias | DRC |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| mor1kx | 4 | 4,707 | 0 | 1,331,476 | 0 | 521,481 | 0 | 0 |
| mor1kx | 8 | 4,315 | −8.33% | 1,336,111 | +0.348% | 519,031 | −0.47% | 0 |
| mor1kx | 16 | 3,901 | −17.12% | 1,343,220 | +0.882% | 516,906 | −0.88% | 0 |
| ethmac | 4 | 3,824 | 0 | 393,201 | 0 | 210,286 | 0 | 0 |
| ethmac | 8 | 3,744 | −2.09% | 393,459 | +0.066% | 209,643 | −0.31% | 0 |
| bp | 4 | 17,717 | 0 | 4,398,455 | 0 | 1,873,580 | 0 | 0 |
| bp | 8 | 15,605 | −11.92% | 4,415,890 | +0.396% | 1,860,747 | −0.69% | 0 |

### 4.5 HBT 局部重分配与网序敏感性

| 实验 | 规模 | 接受 | WL 变化 | 时间 |
| --- | ---: | ---: | ---: | ---: |
| ethmac 局部重分配 | 200 网 / 1,796 DP 尝试 | 0 | 0 | +8.4 s |
| mor1kx 局部重分配 | 200 网 / 1,797 DP 尝试 | 6 | −0.004% | +27.7 s |

网序 `hpwl` vs `pin_hpwl`（七案例）：总 GR WL **−0.051%**、HBT +50；ethmac
random 6 seeds +1.25–1.43%，hard_first +2.495%。全局 HBT 分配的上界因此只有
0.05–0.1% 量级。

### 4.6 GPU 探针

| 方法（484×484×7，均匀权重） | 时间 | 工作量 |
| --- | ---: | ---: |
| CPU A* | **0.0148 s** | 54,895 扩展 |
| GPU 全网格搜索，单源 | 0.0207 s | 1,639,792 节点 |
| CPU Dijkstra，单源 | 0.193 s | 1,639,792 节点 |
| GPU 全网格，batch 16 | 0.286 s | 16 源 |

保启发式 GPU A*：batch 16 为 CPU 的 0.53–0.58×；batch ≥32 时约 1.5×，但需要
无 HBT 冲突的批量，而 CPU 批量 Stage 3 因 HBT 冲突已慢 1.5–1.9×。结论：
不作为主线加速器（详见 `docs/paper4/gpu_maze_probe.md`）。

### 4.7 multiportal 的负结果

| 尝试 | 结果 |
| --- | --- |
| 投影 Steiner 交叉点做 portal（FLUTE 坐标缩放后） | 4,480,344 um（+5.69%）、7,149 HBT、138.6 s |
| portal 上跑联合 DP | 137/310 接受、WL +5.10%、总时间升到 242 s |
| portal backbone | WL +6.11%、约 100 s |
| all-cell 构造 | WL +5.20%、125 s、85 拒绝 |
| restricted die-local maze | bp 213.3 s、WL 4,454,056（+5.07%）、HBT 9,739 |
| 按 L1 总距离选站 | WL +0.12%、+6 s |

---

## 5. `v4try`：Stage-3 运行时精确优化（当前分支）

**思路.** 继续算法优化：先试受限 die-local maze（负），然后不再改路由决策，
专攻迷宫的三块重复开销（最近引脚扫描、整树播种、路径校验）。

### 5.1 受限 die-local maze（81e8534，负）

| 指标 | 基线 | 受限 die-local maze |
| --- | ---: | ---: |
| bp router wall | 167.6 s | 213.3 s |
| bp GR WL | 4,239,108 um | 4,454,056 um（+5.07%） |
| bp HBT | 17,717 | 9,739 |

比基线慢、比快速模式（88–93 s）更慢；配置门控、默认关闭。

### 5.2 bp 迷宫分段计时（优化前/后）

| Section | 优化前 (s) | 优化后 (s) | 说明 |
| --- | ---: | ---: | --- |
| 最近引脚扫描 | 46.23 | 45.21 | 仍是大头 |
| A* 搜索（含路径校验） | 43.17 | 36.33 | |
| 其中路径校验 | 10.48 | 2.34 | 成员查询修复 |
| 每 pass 整树播种 | 35.87 | 1.29 | 惰性播种，341.2M → 5.1M 次 push |
| per-pass setup | 0.19 | 0.15 | |
| maze 总计 | 128.26 | 84.35 | |
| Stage 3 | 141.09 | 96.80 | |
| router 总时间 | 169.30 | 125.76 | |

### 5.3 新质量模式：逐案例运行与详细数据

运行（七案例并行启动；小案例 ±4–7% 为固定开销/噪声，大案例为主要收益）：

| Benchmark | 旧 router (s) | 新 router (s) | Δ | 旧 GR WL (um) | 新 GR WL (um) | ΔWL | HBT |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| aes | 3.93 | 4.09 | +3.9% | 132,892.2 | 132,894.3 | +0.0016% | 406 |
| tinyRocket | 7.68 | 8.25 | +7.4% | 306,139.7 | 306,139.7 | 0 | 1,968 |
| ethmac | 8.32 | 8.01 | −3.8% | 373,127.0 | 373,127.0 | 0 | 3,824 |
| mor1kx | 26.42 | 24.83 | −6.0% | 1,269,260.3 | 1,269,260.3 | 0 | 4,707 |
| jpegencode | 40.98 | 39.66 | −3.2% | 2,372,783.6 | 2,372,796.2 | +0.0005% | 17,444 |
| ariane | 58.46 | 52.00 | −11.1% | 2,912,632.8 | 2,912,632.8 | 0 | 15,842 |
| bp | 167.64 | 125.76 | **−25.0%** | 4,239,108.0 | 4,239,105.9 | −0.0000% | 17,717 |
| **总计** | **313.44** | **262.59** | **−16.2%** | **11,605,943.6** | **11,605,956.2** | **+0.0001%** | **61,908** |

详细（7/7 PASSED、DRC 0、联合互连通过、几何通过、provenance PASSED）：

| Benchmark | 旧 detailed WL (um) | 新 detailed WL (um) | Δ | 新 detailed vias | HBT | WL/H3D | via/H3D | HBT/H3D | RT/H3D |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| aes | 151,829 | 151,829 | 0 | 122,375 | 406 | 0.9998 | 0.9739 | 0.7748 | 2.351 |
| tinyRocket | 327,956 | 327,956 | 0 | 202,377 | 1,968 | 0.9794 | 0.9817 | 0.9082 | 2.678 |
| ethmac | 393,201 | 393,248 | +0.0120% | 210,237 | 3,824 | 0.9051 | 0.9450 | 0.7801 | 2.491 |
| mor1kx | 1,331,476 | 1,331,361 | −0.0086% | 521,458 | 4,707 | 1.0025 | 0.9300 | 0.6150 | 2.654 |
| jpegencode | 2,485,887 | 2,486,131 | +0.0098% | 1,387,136 | 17,444 | 0.9926 | 0.9811 | 0.9004 | 1.588 |
| ariane | 3,080,517 | 3,080,381 | −0.0044% | 1,331,088 | 15,842 | 0.9851 | 0.9569 | 0.8162 | 2.122 |
| bp | 4,398,455 | 4,398,637 | +0.0041% | 1,873,476 | 17,717 | 0.9359 | 0.9441 | 0.7345 | 2.667 |
| **总计/均值** | **12,169,321** | **12,169,543** | **+0.0018%** | **5,648,147** | **61,908** | **0.9715** | **0.9590** | **0.7899** | **2.365** |

聚合：Q_norm **0.8807**（与旧质量候选相同，但 RT 比值从 2.536 降到 2.365）。

### 5.4 引脚批量选择（实验，默认关闭，仅 GR）

| mode | bp router (s) | bp select (s) | bp GR WL (um) | ΔWL | HBT |
| --- | ---: | ---: | ---: | ---: | ---: |
| 贪心 K=1（采用） | 125.76 | 45.21 | 4,239,105.9 | 0 | 17,717 |
| K=2，连接后刷新 | 102.44 | 23.06 | 4,247,216.1 | +0.191% | 17,646 |
| K=4，扫描时分数 | 94.67 | 12.56 | 4,260,687.6 | +0.508% | 17,653 |
| K=8，扫描时分数 | 87.25 | 6.24 | 4,278,537.6 | +0.930% | 17,592 |
| K=8，连接后刷新 | 84.63 | 6.15 | 4,271,823.9 | +0.772% | 17,490 |
| K=8，仅 ≥512 pin 网 | 92.05 | 10.81 | 4,274,079.3 | +0.825% | 17,613 |

没有做详细布线验证，且拿 WL 换时间，不进入主表；保留为可选激进点。

---

## 6. `v4trysoon`：GPU 选点、guide 输出并行与加速质量模式（2026-12-08）

`v4trysoon` 从 `v4try`（95ff5bd）创建。核心算法仍是 paperV4 的 F2F-JDAG
（统一 bonded 坐标系、portal 嵌入式 DAG、Die-Layer-HBT 联合 DP、Stage
1/2/3、严格容量），没有换算法；新增的是加速与实现优化：

1. **GPU 最近引脚选点**：替代每 pass 最贵的 R-tree 最近点扫描；
2. **guide 输出并行**（可配置线程数，输出逐字节不变）；
3. **Stage 1 预算统一减半**（大案例的证据见下）。

### 6.1 GPU 最近引脚选点

CUDA 可选编译（`cmake -DCUGR_GPU_SELECT=ON`，默认关闭，CPU 构建不变；
运行期 `jdag_maze_gpu_select` 门控，失败自动回退 CPU）。一个 CUDA block
对应一个引脚，256 线程扫描全部树点求欧氏最近点（平局取最小索引），CPU
仍用原来的 double 代价公式。独立基准（A800，与 CPU 暴力参考 0 不一致）：

| 规模 n 引脚 × m 树点 | GPU 每 pass | CPU 现状 |
| --- | ---: | ---: |
| 450 × 2,400（bp 平均） | 31.1 µs | 318 µs |
| 900 × 6,000（巨网后期） | 72.6 µs | — |
| 100 × 20,000（树大引脚少） | 130.4 µs | — |

bp 同二进制 A/B（只切 `jdag_maze_gpu_select`）：

| bp | CPU 质量（惰性） | GPU ≥128 pin | GPU ≥512 pin |
| --- | ---: | ---: | ---: |
| router | 125.76 s | 91.17 s | 92.91 s |
| select 段 | 45.21 s | 6.71 s | 10.82 s |
| GR WL (um) | 4,239,105.9 | 4,241,581.8 (+0.058%) | 4,240,475.1 (+0.032%) |
| HBT | 17,717 | 17,634 | 17,648 |

WL 差值来自最近点平局取点与 Stage 1 截止点；迷宫搜索/合法性不变（SUCCESS、
0 unrouted、0 overflow）。质量模式采用 gate 512（WL 更接近 CPU）。

### 6.2 GPU 质量模式七案例（已验证，233.4 s）

| Benchmark | CPU 质量 (s) | GPU 质量 (s) | GR WL (um) | ΔWL vs CPU | HBT | detailed WL (um) | detailed vias | DRC |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| aes | 4.09 | 4.21 | 132,881.7 | −0.0095% | 408 | 151,585 | 122,313 | 0 |
| tinyRocket | 8.25 | 8.07 | 306,139.7 | 0 | 1,968 | 327,956 | 202,377 | 0 |
| ethmac | 8.01 | 8.23 | 373,127.0 | 0 | 3,824 | 393,201 | 210,286 | 0 |
| mor1kx | 24.83 | 26.07 | 1,269,266.6 | +0.0005% | 4,707 | 1,331,460 | 521,325 | 0 |
| jpegencode | 39.66 | 40.74 | 2,372,796.2 | 0 | 17,444 | 2,486,348 | 1,387,222 | 0 |
| ariane | 52.00 | 52.92 | 2,912,748.3 | +0.0040% | 15,835 | 3,080,748 | 1,331,221 | 0 |
| bp | 125.76 | 93.20 | 4,240,475.1 | +0.0323% | 17,648 | 4,399,840 | 1,871,382 | 0 |
| **总** | **262.59** | **233.43** | **11,607,434.6** | **+0.0127%** | **61,834** | **12,171,138** | **5,646,126** | **0** |

`verify_final_provenance.py`：PASSED、0 errors；7/7 detail passed、joint
passed、geometry passed。相对 H3D：WL 0.9713、vias 0.9588、HBT 0.7900、
RT **2.308**、Q_norm **0.8806**。

### 6.3 guide 输出并行与 Stage 1 预算减半

* **guide 输出并行**：guide 生成按网独立，改成按块并行、按网序写回
  （`guide_output_threads`，默认 1 = 原行为）。确定性配置下 t1 与 t8 的
  top.guide、bottom.guide、components.jsonl、hbt_assignment.tsv、
  route_edges.tsv **五个文件逐字节一致**；guide 阶段同条件 47.82 → 20.51 s
  （2.33×）。端到端两次批次因共享机器负载漂移（±10–30 s）被抵消，收益按
  阶段时间认定。
* **Stage 1 预算 10 s → 5 s**（同条件 A/B，GPU + guide 8 线程）：

| case | 10 s 总时间 | 5 s 总时间 | Δ | 10 s GR WL | 5 s GR WL | ΔWL |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| bp | 86.52 | 78.60 | −7.92 s | 4,240,475.12 | 4,240,449.92 | −0.0006% |
| ariane | 51.48 | 47.60 | −3.88 s | 2,912,735.70 | 2,912,834.40 | +0.0034% |
| jpegencode | 41.87 | 45.54 | +3.67 s | 2,372,796.15 | 2,372,800.35 | +0.0002% |

  三个大案例统一砍到 5 s，净节省约 8 s，WL 变化 ≤0.004%；jpeg 反而变慢
  3.7 s（Stage 3 补网），说明预算与设计相关。最终加速配置对全部七案例
  统一减半。

### 6.4 加速质量模式七案例完整表（当前最优，206.3 s）

配置：GPU 选点（gate 512）+ 惰性播种 + guide 输出 8 线程 + Stage 1 预算
统一减半。GR 时间与 detailed 数据来自同一套 manifest/guide：

| Benchmark | GR 时间 (s) | detailed WL (um) | detailed vias | HBT | DRC | WL/H3D | vias/H3D | HBT/H3D | RT/H3D | joint |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| aes | 3.04 | 151,498 | 122,152 | 408 | 0 | 0.9976 | 0.9721 | 0.7786 | 1.7510 | passed |
| tinyRocket | 6.43 | 328,079 | 202,673 | 1,968 | 0 | 0.9797 | 0.9832 | 0.9082 | 2.0887 | passed |
| ethmac | 6.73 | 393,365 | 210,263 | 3,824 | 0 | 0.9054 | 0.9451 | 0.7801 | 2.0939 | passed |
| mor1kx | 21.40 | 1,331,407 | 521,716 | 4,707 | 0 | 1.0026 | 0.9304 | 0.6150 | 2.2879 | passed |
| jpegencode | 37.69 | 2,486,070 | 1,386,471 | 17,445 | 0 | 0.9925 | 0.9807 | 0.9004 | 1.5088 | passed |
| ariane | 46.64 | 3,080,073 | 1,330,883 | 15,835 | 0 | 0.9850 | 0.9568 | 0.8159 | 1.9035 | passed |
| bp | 84.39 | 4,400,161 | 1,873,002 | 17,647 | 0 | 0.9363 | 0.9438 | 0.7316 | 1.7896 | passed |
| **总/均值** | **206.33** | **12,170,653** | **5,647,160** | **61,834** | **0** | **0.9713** | **0.9589** | **0.7900** | **1.9176** | **7/7** |

7/7 PASSED、DRC 0、geometry passed、joint passed、provenance PASSED、0
errors。Q_norm **0.8806**；RT 比值首次低于 2。detailed WL 比 CPU 质量
候选（12,169,321）差 +0.011%，比 H3D 短 2.9%。关闭 route_edges 审计日志的
同配置实测 209.06 s（那批路由阶段受负载影响），同负载预计约 202 s；
**<200 s 尚未被干净实测**。

### 6.5 快速模式 + 惰性、mp512 与 via Pareto

* 快速 multiportal + 惰性：bp 92.71 → **83.64 s（−9.8%）**，GR WL
  4,481,459.08、HBT 8,209 与已验证快速模式完全一致；六小案例无收益，
  七案例合计 219.88 s（GR；top.guide 与已验证快速配置不同，detailed 未
  重新验证）。GPU 叠加到快速模式无收益（bp 84.01 s）。
* multiportal 仅 ≥512 pin：bp 87.88 s，GR WL 4,468,155.6（**−0.30%** vs
  快速），HBT 8,723（+6.3%），WL 优先的快速变体。
* via 权重 Pareto（只改全局 `weights.via`）：bp w1.5 WL +0.578% / GR vias
  −1.89% / HBT −11.15%；w2.0 WL +1.238% / GR vias −2.79% / HBT −20.76%。
  GR 孔数降幅 ~2% 饱和，HBT 降幅大；detailed 孔数未验证，未引入候选。

## 7. `v4trynext`：逐项尝试、配置审计与 q 质量候选（2026-12-08）

详细记录：`docs/paper4/v4trynext.md`（未跟踪，位于工作区）。该分支由
`v4trysoon` 分出，没有独立提交（分支指针 5aa4b0b），实验产物在
`result-3/paper4next/`；资源审计/空间并行等 WIP 在 `stash@{0}`。

### 7.1 搜索/配置尝试（全部负或零收益）

| 尝试 | 结果 |
| --- | --- |
| 弯折代价 bend 0.2 / 0.5 | 与基线树逐位相同（0.2 与 0.5 也相同），仅时间开销；已回退 |
| Stage-3 rounds 8 | 与 4 轮相同（不动点） |
| Stage-1 seed 10 s / 2.5 s | 质量饱和（±4 µm、±21 vias） |
| guide 输出 8→16 线程 + 关审计日志 | 七案例 guide 阶段 20.23→11.56 s；total 206.33→201.54 s（一次运行）；输出与已验证运行不保证逐字节相同（wall-clock 等长路径），**要发布需以其自身 guide 重做 detailed** |
| 统一权重 wire 2.0 | 七案例 WL **+0.035%**（bp 反噬 +0.489%）、HBT +9.74% |
| 统一权重 hbt 2.0 | WL −0.049%，HBT +3.30%（Q 变差） |

### 7.2 q 质量候选（详细验证：否决）

配置：published uniform 算法键 + lazy/GPU/guide 并行/expand 1 + **去掉
bp 的单 Die 本地 PatternRoute 预路由**（其余六案例本来没有）+ 顺序
pin_hpwl + 统一 guide 16 线程/关日志。GR 七案例：

| 七案例 GR | B0（206.3s 候选） | q | 变化 |
| --- | ---: | ---: | ---: |
| GR WL (µm) | 11,607,540 | 11,548,569 | **−0.508%** |
| GR vias | 3,835,740 | 3,765,620 | **−1.83%** |
| GR HBT | 61,834 | 61,795 | −39 |
| total (s) | 206.33 | 227.7（一次运行） | +10.4% |

Detailed（`result-3/paper4next/detail_q`，7/7 PASSED、DRC 0、joint
passed）却变差：

| 七案例 detailed | B0 | q | 变化 |
| --- | ---: | ---: | ---: |
| detailed WL (µm) | 12,170,653 | 12,179,906 | **+0.076%** |
| detailed vias | 5,647,160 | 5,661,343 | **+0.251%** |

bp 单案例：detailed WL +9,519（+0.216%）、vias +13,980（+0.746%），主导
了负结果；其余案例在噪声内（ariane −155、ethmac −126、mor −32、
tiny +41、jpeg +6、aes 0）。**结论：q 被否决**；GR WL 不能作为 guide/
路由形态类改动的 detailed 代理。

### 7.3 数据路径

| 内容 | 路径 |
| --- | --- |
| q GR 运行 | `result-3/paper4next/q/<case>` |
| q manifests | `result-3/paper4next/manifests_q/<case>.json` |
| q detailed | `result-3/paper4next/detail_q/<case>` |
| 对比基线 detailed | `result-3/paper4detail/gpu_final_half` |
| guide 线程/预算扫描 | `result-3/paper4next/sweep/`（t16nolog、u25、wire2、hbt2） |
| bend/rounds/seed 探针 | `result-3/paper4next/out_bp_*` |

## 8. `v4meeting`：资源模型、HBT 研究与 detailed-aware（2026-12-08）

当前分支（`fa49fc1` 及之前共 8 个本地提交，未推送）。详细记录：
`docs/v4meeting/`。

### 8.1 阶段 0/1：基线冻结与资源模型（70b76f3）

- B0 = v4trysoon 加速质量模式：206.33 s、detailed 12,170,653 /
  5,647,160 / 61,834，7/7；计时口径核实（routing_total 不含 guide 输出；
  路由单线程 + guide 8 线程 + GPU 选点）。
- 资源模型：Wire 验证正确；**Via 平面 footprint 公式正确但当前 LEF
  无 AREA/MINLENGTH → minLength=0 → footprint 恒为 0**（合成 min-area
  LEF 验证公式会激活）；**HBT 只占独占站点，JDAG 显式拒绝 coupled
  footprint**，着陆金属/Via 不预留，HBT 代价只有 hbtWeight。
- 测试：既有 16 项 + 新增 20 项账本/回滚/footprint 测试全部 PASSED。

### 8.2 阶段 2/5：HBT 统计与权重（c10cd61、28f3669）

- 全局 HBT 利用率 15–38%，局部 tile max 1.0、P95 0.66–1.0；
  **多 HBT（≥2）线网占 bp 线长 51.7%、mor1kx 45.9%**。
- H1 权重扫描（30 轮）：无统一权重在 WL 上支配 B0(4,1)；各案例 WL 最优
  权重不同（mor 0 / ethmac 0.5 / bp 2），不可按案例调参；hbt=8/16 只是
  Q/HBT 轴 Pareto（WL +0.4~1.5% 换 HBT −8~28%）。
- 数据：`result-3/v4meeting/hbt_statistics/`、
  `result-3/v4meeting/hbt_weight/`。

### 8.3 阶段 3/5：HBT 数量与跨网匹配（负结果）

- H2 多 HBT Add/Remove/Move：mor1kx 1,093 次候选、**0 accepted**（整网
  联合 DP 候选空间是不动点）。
- H5 跨网上界（忽略站点占用）：ethmac/mor1kx 前 50 大网 **0 改进**；
  bp 仅 0.0037% → 跨网 Swap/匹配方向关闭。
- 文档：`docs/v4meeting/hbt_adaptive.md`、`hbt_matching.md`。

### 8.4 阶段 6/10：GR→DR 差距与 landing patch（28f3669 起）

- 逐网解析 routed.def：DR 开销集中在跨 Die/HBT 网（+5~10%），单 Die 网
  反而更短（ethmac −0.62%、bp −3.26%）；多脚网 +4~8%。
- **HBT landing guide patch**（默认关闭）：着陆层 metal7 + metal6 加
  1 gcell；GR 路线不变。ethmac **同路线 dual A/B**：patch vs nopatch
  detailed WL **393,215 vs 393,475（−0.066%）**、vias **210,177 vs
  210,381（−0.097%）**、DRC 0、joint passed；mor1kx 指示性同量级
  （−0.047%/−0.109%）。bp 的同路线 A/B 待跑。
- T1/T2（`ce489f4`）：增量 GPU 最近点精确（三方对照 + bp 逐轮 0
  mismatch）但**不省时**（select 12.15→12.35 s）；center 缓存在噪声内。
- 数据：`result-3/v4meeting/detailed_gap/`、
  `result-3/v4meetingdetail/landing_dual_ethmac_{patch,nopatch}`；
  文档 `docs/v4meeting/detailed_aware.md`、`gpu_acceleration.md`。

### 8.5 当前结论

- B0（206.33 s / 12,170,653 / 5,647,160 / 61,834）仍是唯一已验证的加速
  候选；q 与所有 HBT 重分配方向均被否决。
- v4meeting 的唯一新 detailed 正收益是 landing patch（~0.05–0.1% WL、
  ~0.1% vias），可作为 F1 小收益项；是否纳入最终配置需七案例 detailed
  验证（bp 同路线 A/B 先做）。
- B0 空载 3 次重测（当前版本、默认关闭新诊断）：七案例 routing_total
  合计 **198.15 / 195.83 / 196.69 s，中位 196.69 s（±1.2）**，全部
  SUCCESS；数据存 `result-3/v4meeting/baseline/`。论文 RT 口径为
  `routing_total`（不含 guide 输出），guide 并行只影响 process wall。

## 9. 现在应该用哪个结果（总的选型）

| 候选（分支） | 七案例时间 | detailed WL | vias | HBT | RT/H3D | Q_norm | 详细验证 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| 发布 final（paperV4） | 1,096.4 s | 12,265,493 | 5,939,460 | 61,963 | 8.698 | 0.8800 | 7/7 |
| v2 单线程（paperV4） | 373.7 s | 12,262,593 | 5,925,643 | 61,910 | 2.764 | 0.8838 | 7/7 |
| cap10 质量（paperV4try） | 313.4 s | 12,169,321 | 5,647,241 | 61,908 | 2.536 | 0.8807 | 7/7 |
| CPU 质量（v4try） | 262.6 s | 12,169,543 | 5,648,147 | 61,908 | 2.365 | 0.8807 | 7/7 |
| mt8 8 线程（paperV4try） | 297.1 s（8 线程） | 12,169,245 | 5,647,156 | 61,907 | 2.177 | 0.8806 | 7/7 |
| GPU 质量（v4trysoon） | 233.4 s | 12,171,138 | 5,646,126 | 61,834 | 2.308 | 0.8806 | 7/7 |
| **加速质量（v4trysoon）** | **206.3 s** | **12,170,653** | **5,647,160** | **61,834** | **1.918** | **0.8806** | **7/7** |
| q 质量候选（v4trynext） | 227.7 s | 12,179,906（+0.076%） | 5,661,343（+0.251%） | 61,795 | ~2.1 | — | 7/7，但**否决** |
| landing patch 候选（v4meeting） | 206.3 s（patch 不增时） | ethmac −0.066%、mor 指示性 −0.047% | ethmac −0.097% | 不变 | — | — | ethmac 干净 A/B；bp/七案例待验 |
| 快速 multiportal（paperV4Teatry） | 221.2 s | 12,472,296 | **5,582,966** | **50,712** | 2.147 | **0.8479** | 7/7 |
| *H3D 官方参考* | *114.0 s* | *12,580,562* | *5,904,282* | *78,152* | *1.0* | *—* | *ariane 失败* |

**综合最优（时间 + 线长，主推）：加速质量模式（v4trysoon）。** 206.3 s 最快，
detailed WL 12,170,653 与最优只差 0.009%，vias/HBT 与 CPU 质量持平，7/7
详细验证 + provenance 通过；相对 H3D 的 RT 比值 1.918（唯一低于 2）、WL
0.971、Q 0.8806。注意它是 GPU + 多线程输出 + 预算减半的加速实现，论文中
需与 CPU 单线程基线分开标注。

**Q/HBT 最优：快速 multiportal。** Q_norm 0.8479 最低、HBT 只有 H3D 的
71.4%、vias 最少（5,582,966），221.2 s；代价是 detailed WL +2.49%（bp
+5.72%）。它是 HBT 预算/Q 视角的最优点。

**公平单线程 CPU：CPU 质量模式。** 262.6 s、detailed WL 12,169,543、
RT 2.365、Q 0.8807，7/7；不用 GPU/多线程输出，适合作为与 H3D 的公平对比。

**HBT 预算变体：** mor1kx/ethmac/bp 的 w8/w16 detailed Pareto，可在 HBT
受限时使用。

**不建议进主表：** 引脚批量选择（未详细验证、以 WL 换时间）；
`paperV4tryTwo`（无候选）；旧的 cap10/313.4 s 质量候选已被 CPU 质量模式
支配（同 detailed 结果、慢 16.2%）；快速+惰性的 detailed 未重验（guide
与已验证快速配置不同）。

**2026-12-09 更新：** 本表截至 2026-12-08。之后 v4meeting 的 B0 空载
重测为 195.83 s / 12,170,909 / 5,647,110 / 61,835（7/7），v4time 的
seed=0.5 候选进一步降到 **175.394 s / 12,170,094 / 5,646,320 / 61,827
（7/7，DRC 0）**，支配本表所有 CPU 单线程候选；详见 §11。

## 10. 产物与数据来源

| 内容 | 全局根 | 详细根 / 对比 |
| --- | --- | --- |
| 发布 final | `result-3/paper4/final` | `final_detailed.json` |
| v2 单线程 | `result-3/paper4/singlefast_v2` | `result-3/paper4detail/singlefast_v2` |
| cap10 质量 | `result-3/paper4/singlefast_cap10` | `result-3/paper4detail/singlefast_cap10` |
| mt8 8 线程 | `result-3/paper4/mt8_best` | `result-3/paper4detail/mt8_best` |
| 快速 multiportal | `result-3/paper4/multiportal/fast_final` | `result-3/paper4detail/multiportal_fast` |
| CPU 质量（v4try） | `result-3/paper4/lazy_quality` | `result-3/paper4detail/lazy_quality` |
| GPU 质量（v4trysoon） | `result-3/paper4soon/gpu_quality512` | `result-3/paper4detail/gpu_quality512` |
| **加速质量（v4trysoon）** | `result-3/paper4soon/gpu_final_half` | `result-3/paper4detail/gpu_final_half` |
| 快速 + 惰性（GR） | `result-3/paper4soon/fast_lazy`、`bp_fast_lazy` | 未重验 |
| via 权重扫描 | `result-3/paper4soon/*_via15`、`*_via2` | 未详细验证 |

H3D 比值由 `scripts/paper4/compare_h3d_files.py <global_root> <detail_root>`
统一计算，参考文件为 `results_3D/results-3/global_routing_summary.csv` 与
`results_3D/detail-routing-3/detail-routing-identifying-before_identifier_recheck.csv`。

详细验证统一命令：

```bash
python3 scripts/paper4/run_detail_batch.py \
    /home/wanghh/h3d/OpenROAD/detailroute-3dchange/bin/openroad \
    <global_root> <detail_root> --jobs 4 --threads 8 \
    --geometry-tool /home/wanghh/h3d/OpenROAD/detailroute-3dchange
python3 scripts/paper4/compare_h3d_files.py <global_root> <detail_root> --out <dir>
python3 scripts/paper4/verify_final_provenance.py <global_root> <detail_root>
```

**状态说明.** `v4trysoon` 的 GPU 集成、guide 并行、CMake 选项和文档目前
未提交；惰性播种/extendPath 已在 `v4try` 提交（32be0ec、95ff5bd），新配置
默认关闭，旧候选复现不受影响。文档记录的所有 "PASSED" 均来自七案例报告
齐全且 provenance 校验通过的结果；未验证的组合已按 GR-only 标注。

## 11. `v4time`（2026-12-09）：seed 预算 5→0.5 s，当前最优已验证候选

- 代码：`v4time` @ `81cba1b`；配置与 B0（`v4meeting` @ `95ff5bd`）相同，
  唯一改动是 `seed_seconds` 5 s → 0.5 s。
- 数据：GR `result-3/v4time/root_seed05/`；
  detailed `result-3/v4time/detail_seed05/`。

| 案例 | RT (s) | detailed WL (µm) | vias | HBT | 详细验证 |
| --- | ---: | ---: | ---: | ---: | --- |
| aes | 2.507 | 151,604 | 122,150 | 408 | DRC 0 |
| tinyRocket | 4.904 | 327,978 | 202,296 | 1,968 | DRC 0 |
| ethmac | 5.398 | 393,347 | 210,166 | 3,824 | DRC 0 |
| mor1kx | 16.552 | 1,331,275 | 521,565 | 4,707 | DRC 0 |
| jpegencode | 30.228 | 2,485,779 | 1,386,642 | 17,446 | DRC 0 |
| ariane | 41.053 | 3,080,196 | 1,330,850 | 15,826 | DRC 0 |
| bp | 74.752 | 4,399,915 | 1,872,651 | 17,648 | DRC 0 |
| **合计** | **175.394** | **12,170,094** | **5,646,320** | **61,827** | **7/7** |

7/7 全部 `geometry=passed`、`joint_connectivity=passed`、
`hbt_validation=passed`、`connectivity_report=passed`。

对比：
- vs B0（195.83 s / 12,170,909 / 5,647,110 / 61,835）：RT **−10.4%**，
  WL **−0.0067%**、vias **−0.014%**、HBT **−0.013%**，质量实质不变。
- vs H3D 空载（86.39 s / 12,590,358 / 5,895,784 / 78,649）：RT **2.03×**，
  WL **−3.34%**、vias **−4.23%**、HBT **−21.39%**。

结论：seed=0.5 是当前最优且已完整验证的候选；在用户确认前不覆盖已
发布的 B0 数据。`v4time-stage3` 的 publish skip + dense line membership
完整配置尚未空载重跑并做配套详细验证，暂不进入候选。

## 13. `v4time-par`（2026-12-11）：159.860 s 的完整验证（追加）

- 代码：`v4time-par` @ `dc6a564`（在 §12 的 seed=0.5 + publish skip +
  dense lines 之上，消除串行提交路径的重复可用性/连通性检查）。
- 数据：GR `result-3/v4time/root_opt2/`；detailed
  `result-3/v4time/detail_opt2/`。
- 条件：空载 clean run，7 case，单线程；RT 为 router 入口到最终提交。

| 案例 | RT (s) | detailed WL (µm) | vias | HBT | 详细验证 |
| --- | ---: | ---: | ---: | ---: | --- |
| aes | 2.542 | 151,604 | 122,150 | 408 | DRC 0 |
| tinyRocket | 4.617 | 327,978 | 202,296 | 1,968 | DRC 0 |
| ethmac | 5.728 | 393,347 | 210,166 | 3,824 | DRC 0 |
| mor1kx | 15.161 | 1,331,165 | 520,859 | 4,707 | DRC 0 |
| jpegencode | 26.281 | 2,485,671 | 1,386,743 | 17,446 | DRC 0 |
| ariane | 37.779 | 3,080,589 | 1,330,705 | 15,826 | DRC 0 |
| bp | 67.751 | 4,399,621 | 1,872,392 | 17,648 | DRC 0 |
| **合计** | **159.860** | **12,169,975** | **5,645,311** | **61,827** | **7/7** |

对比：

- vs §12 的 164.406 组：RT **−4.546 s（−2.8%）**，WL +0.0056%、
  vias −0.015%、HBT 相同（质量等价）；
- vs H3D 空载（86.39 s / 12,590,358 / 5,895,784 / 78,649）：
  RT **1.850×**，WL **−3.33%**、vias **−4.25%**、HBT **−21.39%**。

**进行中的 HBT 结构实验（`v4hbt_cross`，目标 WL/vias，不是减 HBT）：**
`hbt_first` 网序（零额外时间）、`wire_via` 目标的多穿 adaptive、
crossing-frontier 候选（die0/die1 最近引脚对 → HBT site 候选）。
只有 WL/vias 有收益且时间不增加才进入候选；否则记录负结果。
在用户确认前，不覆盖已发布的 164.406/195.83 论文数据。

## 14. HBT 结构实验（2026-12-11，负结果，追加）

在 `v4hbt_cross` 上测试了三类“利用双 die 结构改善 WL/vias”的改动，
基线为 §13 的 159.860 s GR：

| 实验 | 内容 | 结果 |
| --- | --- | --- |
| `wire_via` adaptive（bbox） | 多穿网删/加/换 site，接受 WL+vias 下降（HBT 不设限） | bp/ariane/jpeg **0 次接受**；每个 case 只增加 120 s 预算，WL/vias/HBT 不变 |
| crossing-frontier adaptive | die0/die1 最近引脚对中点 → HBT site 候选，再联合 DP | 同样 **0 次接受**；+120 s/case |
| `hbt_first` 网序 | 跨 die/HBT 需求大的网先布（纯排序） | 总 RT 159.86→**154.52 s（−3.3%）**，但 WL **+0.23%**、vias **+0.40%**、HBT **+1.8%** |

结论：

- 多穿网的局部 site 重优化（无论是 bbox 还是 crossing-frontier 候选）
  在严格合法性和当前 DP 下**找不到 WL/vias 改进**；只增加时间。
  这从实验上支持“3D 候选空间已饱和、剩余是 realization premium”的判断。
- `hbt_first` 是一个**时间/质量旋钮**：约 −5.3 s，但 WL/vias/HBT
  都略差；不作为质量优先的最终配置。
- 最终保留 §13 的 **159.860 s + 12,169,975 / 5,645,311 / 61,827
  （7/7，DRC 0）**；`v4hbt_cross` 的实验标志默认关闭，不影响主配置。

## 15. 多目标 A* 树生长（2026-12-11，负结果，追加）

在 `v4hbt_cross` 上实现的最后一次结构尝试：一次 A* 里沿树继续连接
K 个最近的 pin（`jdag_maze_multi_target=K`，默认 1 即原行为），
目标是省掉每个 pin 重复的 select/seed/setup。

| 测试 | 结果 |
| --- | --- |
| aes K=4 | SUCCESS，但 WL 132,884→135,874（**+2.25%**），vias +1.3%，RT 2.54→3.36 s |
| aes K=8 | WL 136,248（**+2.53%**），RT 3.57 s |
| ethmac K=4 | **PARTIAL_ROUTE**（178 unrouted），maze 3.22→5.29 s |
| 默认 K=1（新二进制） | WL/vias/HBT 与基线完全一致（132,884 / 73,075 / 408） |

结论：多目标 A* 的收益不成立——一次搜索的目标包围盒变大、A* 继续
扩展的工作量增加，省下的 select/seed 抵不过搜索本身；且 K 个目标
不可达时会导致整网失败。默认 K=1 路径未被改坏。该方向不作为候选；
最终保留 §13 的 **159.860 s + 12,169,975 / 5,645,311 / 61,827
（7/7，DRC 0）**。

## 16. 剪枝版 10 次重复计量（2026-12-11，追加）

代码：`v4hbt_cross` @ `546dbe5`（CPU nearest-pin select 的精确树 bbox
L1 下界剪枝，选中 pin 与剪枝前完全一致）。配置与 §13 相同：
seed=0.5 manifest、`-threads 1`、7 case 并发，只跑总体布线。

| run | 总 RT (s) |
| ---: | ---: |
| 1 | 149.504 |
| 2 | 143.524 |
| 3 | 149.412 |
| 4 | 147.314 |
| 5 | 147.850 |
| 6 | 148.625 |
| 7 | 150.475 |
| 8 | 145.843 |
| 9 | 147.061 |
| 10 | 137.329 |

min / median / max = **137.329 / 147.582 / 150.475 s**。

- 10/10 全部 7/7 SUCCESS，unrouted 0、overflow 0；
- 每次 HBT 合计 61,827；vias 逐 case 完全一致；WL 除
  mor1kx/ariane 有 ≤6 µm 的预算内抖动外逐 case 一致
  （总 WL 11,607,926–11,607,932 µm）；
- 逐 case 中位时间：aes 2.247、tinyRocket 4.108、ethmac 4.724、
  mor1kx 13.208、jpegencode 25.722、ariane 32.368、bp 63.838 s；
- 数据：`result-3/v4time/prune10_r1..r10/`，
  汇总 `result-3/v4time/prune10_summary.{csv,json,md}`。

注意：这 10 次是 **GR-only**；该剪枝代码尚无完成的详细布线验证，
已验证的质量数据仍是 §13 的 159.860 s 对
（12,169,975 / 5,645,311 / 61,827，7/7，DRC 0）。

## 17. 剪枝版最快样本的详细验证（2026-12-11，追加）

对象：§16 的 run 10（总 RT **137.329 s**，10 次中的最小值）。
详细流程与 §13 相同（`detailroute-3dchange`，`--jobs 4 --threads 8`，
7 case × top/bottom），输入 `result-3/v4time/prune10_r10/`，
输出 `result-3/v4time/detail_prune10_r10/`。

| 案例 | GR RT (s) | detailed WL (µm) | vias | HBT | DRC | 验证 |
| --- | ---: | ---: | ---: | ---: | ---: | --- |
| aes | 2.153 | 151,604 | 122,150 | 408 | 0 | PASSED |
| tinyRocket | 4.066 | 327,978 | 202,296 | 1,968 | 0 | PASSED |
| ethmac | 4.795 | 393,347 | 210,166 | 3,824 | 0 | PASSED |
| mor1kx | 12.712 | 1,331,274 | 521,735 | 4,707 | 0 | PASSED |
| jpegencode | 22.462 | 2,485,779 | 1,386,642 | 17,446 | 0 | PASSED |
| ariane | 30.881 | 3,080,333 | 1,330,898 | 15,826 | 0 | PASSED |
| bp | 60.260 | 4,399,974 | 1,872,632 | 17,648 | 0 | PASSED |
| **合计** | **137.329** | **12,170,289** | **5,646,519** | **61,827** | **0** | **7/7** |

7/7 全部 `geometry=passed`、`joint_connectivity=passed`、
`hbt_validation=passed`；`final_provenance_check.json` 中
top.guide/bottom.guide/components.jsonl/hbt_assignment.tsv 的
SHA-256 全部匹配。

对比：
- vs §13 已验证对（159.860 s / 12,169,975 / 5,645,311 / 61,827）：
  RT **−14.1%**，WL +314 µm（+0.0026%）、vias +1,208（+0.0214%）、
  HBT 相同——质量在噪声内等价；
- vs H3D 空载（86.39 s / 12,590,358 / 5,895,784 / 78,649）：
  RT **1.590×**，WL **−3.34%**、vias **−4.23%**、HBT **−21.39%**。

说明：137.329 s 是 10 次重复的最小值（10 次中位 147.582 s）；
详细质量在 10 次 GR 之间几乎不变（HBT/vias 逐 case 一致，WL 抖动
≤6 µm），但严格来说详细验证只覆盖了本样本的 guides。论文若用
中位数口径，应报 147.582 s；137.329 s 作为最好样本单列。

## 18. 全分支最好数据索引（2026-12-11，补录）

本表覆盖 paper4 主线截至 2026-12-11 的 14 个分支，给出每个分支定位下
最好的数据。§0 的速览止于 2026-12-08，v4time 及之后的分支以本表为准。
RT 为 `routing_total_seconds` 的 7 案例合计（除注明线程数外均为单线程）；
不跨分支拼接数字。

| 分支 | 代码点 | 最好数据：RT (s) / detailed WL / vias / HBT | 详细验证 | 数据 |
| --- | --- | --- | --- | --- |
| `paperV4` | `6353f7d` | v2 单线程 **373.65** / 12,262,593 / 5,925,643 / 61,910 | 7/7 | `result-3/paper4/singlefast_v2` + `result-3/paper4detail/singlefast_v2` |
| `paperV4try` | `c8bd029` | cap10 单线程 **313.44** / 12,169,321 / 5,647,241 / 61,908；mt8（8 线程）**297.1** / 12,169,245 / 5,647,156 / 61,907 | 7/7 | `result-3/paper4/singlefast_cap10`、`mt8_best` + 对应 `paper4detail` |
| `paperV4tryTwo` | `14399d4` | 无候选（MST 拓扑平均差 5–11%，负结果） | — | — |
| `paperV4Teatry` | `29b6b9a` | multiportal **221.2** / 12,472,296 / **5,582,966** / **50,712** | 7/7 | `result-3/paper4/multiportal/fast_final` + `result-3/paper4detail/multiportal_fast` |
| `v4try` | `81e8534` + 工作区 | **262.59** / 12,169,543 / 5,648,147 / 61,908 | 7/7 | `result-3/paper4/lazy_quality` + `result-3/paper4detail/lazy_quality` |
| `v4trysoon` | `95ff5bd` + 工作区 | 加速质量 **206.33** / 12,170,653 / 5,647,160 / 61,834（空载重测见 `v4meeting`） | 7/7 | `result-3/paper4soon/gpu_final_half` + `result-3/paper4detail/gpu_final_half` |
| `v4trynext` | `5aa4b0b` + WIP | q **227.7** / 12,179,906 / 5,661,343 / 61,795（detailed 变差，否决）；无优于 206.3 的候选 | q 7/7，但否决 | `result-3/paper4next/q` + `result-3/paper4next/detail_q` |
| `v4meeting` | `fa49fc1` | B0 run2 **195.83** / 12,170,909 / 5,647,110 / 61,835（3 次中位 196.69） | 7/7 | `result-3/v4meeting/baseline/run2_*`、`root_run2` + `result-3/v4meetingdetail/b0_idle_run2` |
| `v4time` | `81cba1b` | **175.394** / 12,170,094 / 5,646,320 / 61,827 | 7/7 | `result-3/v4time/root_seed05` + `detail_seed05` |
| `v4time-stage3` | `29a57fd` | **164.406** / 12,169,294 / 5,646,159 / 61,827 | 7/7 | `result-3/v4time/root_stage3_clean` + `detail_stage3_clean` |
| `v4hbt_quanzhong` | `5f039ec` | **164.406** 对（同 `v4time-stage3`；HBT 电学研究未改权重） | 7/7 | 同上；研究数据 `result-3/hbtTimingStudy/` |
| `v4time-par` | `dc6a564` | **159.860** / 12,169,975 / 5,645,311 / 61,827 | 7/7 | `result-3/v4time/root_opt2` + `detail_opt2` |
| `v4hbt_cross` | `546dbe5` | **137.329**（10 次最小，中位 147.582）/ 12,170,289 / 5,646,519 / 61,827 | 7/7 | `result-3/v4time/prune10_r10` + `detail_prune10_r10` |
| `v4big` | `7298c7a` | 论文计划/文档分支，无独立七案例候选 | — | — |

### 18.1 补录：`v4time-stage3` / `v4hbt_quanzhong` 的 164.406 s 已验证对（原 §12）

本分支文档从 `v4time-par` 继承时缺少 §12（该节只存在于
`v4hbt_quanzhong`），现按原记录补录，数字已与数据目录复核一致。
代码：seed=0.5 + publish skip + dense line membership；并行 Stage-3
原型默认关闭。GR `result-3/v4time/root_stage3_clean/`，detailed
`result-3/v4time/detail_stage3_clean/`；空载 clean run、7 case、单线程。

| 案例 | RT (s) | detailed WL (µm) | vias | HBT | 详细验证 |
| --- | ---: | ---: | ---: | ---: | --- |
| aes | 2.778 | 151,604 | 122,150 | 408 | DRC 0 |
| tinyRocket | 5.126 | 327,942 | 202,343 | 1,968 | DRC 0 |
| ethmac | 4.907 | 393,347 | 210,166 | 3,824 | DRC 0 |
| mor1kx | 15.074 | 1,331,274 | 521,735 | 4,707 | DRC 0 |
| jpegencode | 27.340 | 2,485,671 | 1,386,743 | 17,446 | DRC 0 |
| ariane | 38.053 | 3,079,835 | 1,330,630 | 15,826 | DRC 0 |
| bp | 71.128 | 4,399,621 | 1,872,392 | 17,648 | DRC 0 |
| **合计** | **164.406** | **12,169,294** | **5,646,159** | **61,827** | **7/7** |

7/7 全部 `geometry=passed`、`joint_connectivity=passed`。对比：
- vs seed=0.5（175.394 s / 12,170,094 / 5,646,320 / 61,827）：
  RT **−6.3%**，WL −0.0066%、vias −0.0029%、HBT 相同；
- vs B0（195.83 s / 12,170,909 / 5,647,110 / 61,835）：
  RT **−16.05%**，WL −0.0133%、vias −0.0168%、HBT −8；
- vs H3D 空载（86.39 s / 12,590,358 / 5,895,784 / 78,649）：
  RT **1.903×**，WL **−3.34%**、vias **−4.23%**、HBT **−21.39%**。

并行 Stage-3 负结果：6/7 `PARTIAL_ROUTE`，总 RT 322.3 s（串行 164.4 s），
瓶颈是共享 ledger 的内存/读取吞吐，不是批内冲突；不作为候选（详见
`docs/v4meeting/parallel_stage3.md` §5）。HBT 电学研究（阶段 1–3）：
Open3DBench 没有标定的 HBT RC，按 LEF 几何 proxy 等效线长约
0.2–4.5 µm；当前 `hbtWeight=4.0` 落在区间上端，**未改权重**；报告在
`result-3/hbtTimingStudy/`。

### 18.2 口径与说明

- `v4hbt_cross` 的 137.329 s 是 10 次重复的最小值，10 次中位
  147.582 s；详细质量在 10 次之间几乎不变，但详细验证只覆盖了该样本的
  guides。论文若用中位数口径，应报 147.582 s。
- `v4trysoon` 的 206.33 s 是 2026-12-08 的单次运行；同配置空载 3 次
  重测在 `v4meeting` 为 198.15 / 195.83 / 196.69 s（中位 196.69），
  其中 run2 的 195.83 s 已有配套 detailed（12,170,909 / 5,647,110 /
  61,835，7/7）。
- **Provenance 注意**：`routing_statistics.json` 的 `git_commit` 是 CMake
  configure 时用 `git rev-parse HEAD` 固化的。`build-gpu` 在 95ff5bd
  时配置、之后只做增量编译，因此多个数据根（`root_seed05`、
  `root_stage3_clean`、`root_opt2`、`prune10_r10` 等）都显示
  `95ff5bd`，不能据此判断分支；本表按各节记录的数据来源/构建时间映射，
  其中 `v4hbt_cross` 的源码已与 `546dbe5` 逐位一致（`git diff` 为空，
  二进制构建于 08:35，提交于 08:40）。
- 范围：本表只覆盖 paper4 主线（`paperV4*` 与 `v4*`）。更早的
  `2d-baseline`、`3d-*`、`h3d-*`、`cugr-*`、`native-3d-f2f`、
  `timeopt_native-3d-f2f`、`f2f-pareto-v1`、`main` 等 18 个历史分支
  不属于本 paper4 七案例口径，未列；其结论以各自分支为准。

## 19. 与 `paperV4` 的差异评估（2026-12-11，追加）

问题：当前 `v4hbt_cross` 相对最初的 `paperV4` 改了多少？是不是只是小
修补、主算法思路没变？

结论：**主算法没变，但改动不是小修补**——同一个 F2F-JDAG 主算法，
累计约 8× 的工程化提速，外加一个 guide 层面的质量改进；没有换算法。

### 19.1 主算法：没变

`paperV4`（`6353f7d`）→ `v4hbt_cross`（`546dbe5`）的源码差异中，
联合 DP 求解器 `src/native/UnifiedLayerDP.cpp/h` **0 行变化、0 个提交**。
没变的还有：统一 bonded 坐标、portal 嵌入 DAG、Die-Layer-HBT 联合 DP
（Naive/Interval/BS-JDP/Adaptive）、严格 wire/via/HBT 容量账本、
合法构造、maze fallback；权重仍为 wire 1 / via 1 / hbt 4 /
congestion 1 / overflow 1；portal width 仍为 32（大设计 16）。

### 19.2 代码改动量

`paperV4..v4hbt_cross` 的 `src/`：**31 个源码提交、16 个文件、
+2,379/−172 行**（native 代码当前 7,434 行）。

| 文件 | 变化 | 性质 |
| --- | ---: | --- |
| `JdagRouter.cpp` | +1,178 | 编排、预算、选项、并行/实验开关 |
| `SparseMaze.cpp` | +499 | A* fallback 运行时优化 + 实验 |
| `GuideOutput.cpp` | +342 | guide 并行输出、landing patch、expansion |
| `GpuSelect.cu/h` | +339 | 新增可选 GPU 最近点选择（精确） |
| `FluteTopology.cpp` | +53 | 巨型网 FLUTE 缩放（可选） |
| `RoutingGraph/PortalDAG/HBTCandidate` | +82 | 预检查/快速路径等小改 |

### 19.3 时间变化

| 版本 | 七案例 RT (s) | 主要来源 |
| --- | ---: | --- |
| `paperV4` final | 1,096.43 | 发布配置（长预算） |
| `paperV4` v2 | 373.65 | 预算收紧、dense maze |
| `paperV4try` cap10 | 313.44 | Stage-1 预算 cap |
| `v4try` | 262.59 | 代码级：lazy seeding、路径校验查询 |
| `v4trysoon` | 206.33 | GPU 选点 + guide 并行（加速模式） |
| `v4meeting` B0 | 195.83 | 空载重测 |
| `v4time` | 175.39 | seed 预算 5→0.5 s |
| `v4time-stage3` | 164.41 | publish skip + dense line membership |
| `v4time-par` | 159.86 | 消除串行提交的冗余检查 |
| `v4hbt_cross` | **137.33**（10 次最小；中位 147.58） | 精确 select 下界剪枝 |

- 相对 `paperV4` final：约 **8×**；
- 其中 1,096→373 s 主要来自预算/配置收紧，不是算法变化；
- 按 v2 的同质量口径，代码级优化约 **2.3–2.7×**
  （373.65 → 159.86 / 137.33）。

### 19.4 质量变化

| 版本 | detailed WL | detailed vias | HBT |
| --- | ---: | ---: | ---: |
| `paperV4` final | 12,265,493 | 5,939,460 | 61,963 |
| `paperV4` v2 | 12,262,593 | 5,925,643 | 61,910 |
| `paperV4try` cap10 | 12,169,321 | 5,647,241 | 61,908 |
| `v4hbt_cross` | 12,170,289 | 5,646,519 | 61,827 |

- v2 → cap10：detailed WL **−0.76%**、vias **−4.70%**，而 GR WL 几乎
  不变（11,606,172.5 → 11,605,943.6）。差别来自
  `guide_expand_gcells=1`（guide 后处理给 landing 层多留 1 个 gcell），
  不是路由算法变化；
- cap10 → 当前：WL +0.008%、vias −0.013%、HBT −81，噪声级。
  2026-12-08 之后质量基本持平，后续全是提速。

### 19.5 默认关闭/负结果的“算法像改动”

multiportal / portal backbone / FLUTE 缩放只在快速 multiportal 模式
使用，当前质量配置没有这些键；parallel Stage-3 为负结果（6/7
`PARTIAL_ROUTE`），HBT adaptive / crossing-frontier / `hbt_first` 为
0 接受或质量变差，multi-target A* 默认 K=1，HBT 权重最终未动（4.0）。
这些都没有进入当前有效算法。

### 19.6 一句话

**主算法没变，仍是 paperV4 的 F2F-JDAG；但这一版不是小修补：同一算法
的实现提速约 8×（同质量口径 2.3–2.7×），并用 guide expansion 把
detailed vias 降了约 4.7%。** 论文中算法主贡献仍是 F2F-JDAG；
137/159 s 这一层属于系统实现/精确剪枝/GPU 选点的工程贡献。

## 20. `finaltry`：最新时间统计（2026-12-11，追加）

在 `v4hbt_cross` 剪枝版基础上，`finaltry` 分支做了两处改动（均未提交）：

1. per-net 树顶点索引 `RTree`（`bgi::rstar<32>`）→ `MazeRTree`
   （`bgi::quadratic<16>`），只作用于 `SparseMaze.cpp` 的 `vertexIndex`，
   不动全局 `siteIndex`；
2. 精确热路径：`capacityAllows` 用 `id<2*volume` 代替 `location()` 的类型
   判断、`stepCost` 的 `add` 去掉重复 `capacity()`、迷宫边跳过重复
   `allowed()`、`excluded` 为空时不查 `std::set`。

配置与 §16 相同：seed=0.5 manifest、`-threads 1`、7 case 并发，只跑
总体布线；10 次连续运行，机器空载。

### 20.1 第一版（仅 quadratic 索引）：`finaltry10`

| run | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 | 10 |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| RT (s) | 139.308 | 141.071 | 147.615 | 142.332 | 138.551 | 147.714 | 137.676 | 143.139 | 144.137 | 134.201 |

min / median / max = **134.201 / 141.702 / 147.714 s**。

- 10/10 全部 7/7 SUCCESS、unrouted 0、overflow 0；HBT 每次 61,770；
  GR WL 11,608,748–11,608,775，vias 3,834,343–3,834,346；
- vs §16 的剪枝版 10 次（137.329 / 147.582 / 150.475）：median
  **−5.880 s（−4.0%）**，min −2.3%、max −1.8%；
- 数据：`result-3/v4time/finaltry10_r1..r10/`，
  汇总 `finaltry10_summary.{csv,json,md}`。

### 20.2 第二版（quadratic + 精确热路径）：`finaltry2`

| run | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 | 10 |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| RT (s) | 135.055 | 140.321 | 143.712 | 139.337 | 136.827 | 140.108 | 128.473 | 138.258 | 128.542 | **126.850** |

min / median / max = **126.850 / 137.543 / 143.712 s**。

- 10/10 全部 7/7 SUCCESS、unrouted 0、overflow 0；HBT 每次 61,770；
  GR WL 11,608,746–11,608,773，vias 3,834,343–3,834,346（与 20.1 相同，
  精确快路径不改变路由结果）；
- vs §16 剪枝版（137.329 / 147.582 / 150.475）：median **−10.039 s
  （−6.80%）**，min −7.63%、max −4.50%；
- vs 20.1 的 `finaltry10`（134.201 / 141.702 / 147.714）：median
  **−4.159 s（−2.94%）**，min −5.48%；
- 数据：`result-3/v4time/finaltry2_r1..r10/`，
  汇总 `finaltry2_summary.{csv,json,md}`。

### 20.3 选定的最终时间样本：`finaltry2_r10`（126.850 s）

| 案例 | RT (s) | HBT |
| --- | ---: | ---: |
| aes | 2.124 | 406 |
| tinyRocket | 3.818 | 1,966 |
| ethmac | 4.449 | 3,820 |
| mor1kx | 11.474 | 4,699 |
| jpegencode | 23.101 | 17,439 |
| ariane | 27.620 | 15,824 |
| bp | 54.264 | 17,616 |
| **合计** | **126.850** | **61,770** |

GR 质量：WL 11,608,771.3、vias 3,834,346、HBT 61,770。用户已决定以
**126.850 s（10 次最小值；10 次中位 137.543 s）** 作为最终时间版本。
guide 与 §16 不同（索引 tie-breaking 与预算路径共同导致）；详细验证已
启动，输出 `result-3/v4time/detail_finaltry2_r10/`，截至本节写入时
**尚未完成**——在 7/7 报告齐全前不得记为 PASSED。

说明：`finaltry` 分支上的两处改动目前仍在工作区、**未提交**；本节只记录
实测数据与条件，不做 git 操作。

### 20.4 `finaltry2_r10` 的完整详细验证（2026-12-11，追加）

§20.3 的 pending 说明已被本节取代。输入
`result-3/v4time/finaltry2_r10/`（GR 126.850 s），详细根
`result-3/v4time/detail_finaltry2_r10/`；流程同 §17
（`detailroute-3dchange`，`--jobs 4 --threads 8`，7 case × top/bottom）。
代码为 `finaltry` @ `f77c232`（quadratic 索引 + 精确热路径）。

| 案例 | GR RT (s) | detailed WL (µm) | vias | HBT | DRC | 验证 |
| --- | ---: | ---: | ---: | ---: | ---: | --- |
| aes | 2.124 | 151,765 | 122,315 | 406 | 0 | PASSED |
| tinyRocket | 3.818 | 328,221 | 202,208 | 1,966 | 0 | PASSED |
| ethmac | 4.449 | 392,883 | 209,832 | 3,820 | 0 | PASSED |
| mor1kx | 11.474 | 1,331,668 | 521,787 | 4,699 | 0 | PASSED |
| jpegencode | 23.101 | 2,486,601 | 1,387,542 | 17,439 | 0 | PASSED |
| ariane | 27.620 | 3,080,400 | 1,330,892 | 15,824 | 0 | PASSED |
| bp | 54.264 | 4,401,225 | 1,872,732 | 17,616 | 0 | PASSED |
| **合计** | **126.850** | **12,172,763** | **5,647,308** | **61,770** | **0** | **7/7** |

7/7 全部 `geometry=passed`、`joint_connectivity=passed`、
`hbt_validation=passed`；`final_provenance_check.json` 状态 PASSED、
0 errors，provenance 的 top/bottom guide、components.jsonl、
hbt_assignment.tsv SHA-256 全部匹配。

对比：

- vs §13 已验证对（159.860 s / 12,169,975 / 5,645,311 / 61,827）：
  RT **−20.65%**，WL +2,788 µm（+0.023%）、vias +1,997（+0.035%）、
  HBT −57（−0.092%）——质量在噪声内等价；
- vs §17 的 137.329 s 对（12,170,289 / 5,646,519 / 61,827）：
  RT **−7.63%**，WL +2,474 µm（+0.020%）、vias +789（+0.014%）、
  HBT −57；
- vs H3D 空载（86.39 s / 12,590,358 / 5,895,784 / 78,649）：
  RT **1.468×**，WL **−3.32%**、vias **−4.21%**、HBT **−21.46%**；
  `compare_h3d_files.py` 的 7-case 均值：WL 0.972、vias 0.959、
  HBT 0.789、Q_norm 0.880。

说明：126.850 s 是 10 次最小值（10 次中位 137.543 s，对应 H3D 空载
86.39 s 的 1.592×）；详细验证覆盖该样本的 guides。至此
`finaltry2_r10` 是一套 7/7、DRC 0、provenance 通过的完整 GR+detailed
自洽数据。

## 21. `finaltry-time`：精确热路径再优化与 E_r6 完整详细验证（2026-12-14，追加）

分支 `finaltry-time` 从 `finaltry` @`5ee1838` 创建；最终源码提交
`47adc14`（7 个文件，中文提交信息 `perf: 优化三维稀疏迷宫与资源账本热路径`）。
重建后的 `build-gpu/route` md5 为
`c43f9d8170948e0e96c22de6f05417d7`，与产生 106.948 s 的 opt6 二进制
完全一致；快照见 `result-3/finaltry_time/opt6_synced_source.diff` 与
`opt6_synced_binary.md5`。

改动（全部保持路由判定精确等价，另有默认关闭的配对 guide 输出实验选项）：

1. `SparseMaze` 热路径：O(1) target/connected 标记、复用 `nodeId`/`center`、
   deadline 每 64 次扩展检查一次；reserve 复用容器；
2. Stage 3 `pressured()` 改用 `usedDense` 精确镜像；`saveBest()` 只对
   `prepared` 指针变化的 net 做增量快照；`replacePrepared()` 去掉重复的
   全量 grid demand 发布；`publishDemand()` 用 dense 查询；
3. `normalizeRoute()` 增加无环树快速路径：单次连通性检查 + 非 required
   叶子剥离，输出与旧 union-find/剪枝算法相同的最小 Steiner 子树；异常
   route 回退原实现；
4. `GRPoint`/`Edge` 比较改为直接字段比较（与 tuple 顺序一致）；reroute
   旧路由 demand 用 O(1) 哈希查询；`normalizeRoute` 已验证连通性后
   `validate` 跳过重复邻接表构建；预计算 cell center 与 wire 长度表。

实验过程中还试过 opt7（OwnerEdit 改 unordered_map、overflow 差量双指针、
prepare/validate 顺序合并），C 阵列 10 次 min/median/max 为
110.876 / 112.656 / 115.279 s，未超过 opt6，已撤回，不包含在 `47adc14`。

### 21.1 C 阵列 10 次总体布线（最终配置，7 case × 单线程）

| 版本 | min | median | mean | max | 备注 |
| --- | ---: | ---: | ---: | ---: | --- |
| finaltry2 基线（§20） | 126.850 | 137.543 | 135.748 | 143.712 | 已发布 final 的 10 次 |
| D（opt4：快速 normalizeRoute 等） | 116.709 | 118.430 | 118.507 | 121.027 | 10/10 合法 |
| **E（opt6，提交 47adc14）** | **106.948** | **111.621** | **111.600** | **115.914** | 10/10 合法 |
| F（opt7，已撤回） | 110.876 | 112.656 | 112.879 | 115.279 | 10/10 合法 |

E 组 10 轮总时间（s）：115.914 / 107.126 / 110.109 / 113.979 / 112.137 /
106.948 / 114.102 / 115.386 / 109.188 / 111.105。

E_r6（106.948 s）逐 case：

| 案例 | RT (s) |
| --- | ---: |
| aes | 1.948 |
| tinyRocket | 3.264 |
| ethmac | 3.960 |
| mor1kx | 8.631 |
| jpegencode | 19.015 |
| ariane | 24.098 |
| bp | 46.031 |
| **合计** | **106.948** |

质量：70 份报告全部 SUCCESS、0 unrouted、0 wire/via/HBT overflow。
aes / tinyRocket / ethmac / mor1kx / jpegencode 与基线一致；ariane 为基线
已有的两种 WL 值之一；bp 因代码变快后 Stage-1 wall-clock 预算落点变化，
WL 4,241,115.620008（基线 4,241,119.820008，−4.2 µm）、via 1,214,819
（+5）、HBT 17,616 不变——不是逻辑回归。E 中位 111.621 s 对应 H3D 空载
86.39 s 为 **1.292×**（最好 1.238×）。

数据：`result-3/finaltry_time/E_r1..r10/`，汇总
`E_10run_summary.md`；D/F 汇总分别为 `D_10run_summary.md`、
`F_10run_summary.md`。

### 21.2 公平 H3D 阵列（B 组）3 次

`result-3/finaltry_time/B_opt4_r1..r3/`，同一最终配置改为 H3D 阵列：

| 轮次 | 总时间 (s) |
| --- | ---: |
| r1 | 119.125 |
| r2 | 124.036 |
| r3 | 121.706 |

min / median / max = **119.125 / 121.706 / 124.036 s**；旧 B 组 3 次
中位 132.587 s → 中位 **−8.2%**，对应 H3D 为 1.409×（最好 1.379×）。
GR 质量与旧 B 组基本一致（差异 ≤0.02% WL、≤0.008% via、≤0.07% HBT，
同样来自 Stage-1 预算落点）。注意本次未对 B 阵列重跑 detailed；论文主
对比仍使用 §2 已验证的 B 组 detailed 数据。

### 21.3 质量变体（B 阵列，单次，相对新 B 基线）

| 变体 | WL | via | HBT | 总时间 (s) | 结论 |
| --- | ---: | ---: | ---: | ---: | --- |
| via12 | +0.459% | −0.564% | −2.328% | 116.854 | via↓ 但 WL↑ |
| via15 | +0.470% | −1.197% | −4.729% | 117.444 | via/HBT↓ 但 WL↑ |
| guide2 | +0.001% | 0.000% | +0.002% | 114.770 | GR 不变（噪声） |
| hard_first | +0.449% | +0.333% | +2.274% | 114.079 | 质量全面变差，否决 |

`guide_expand_gcells` 0/1 的旧消融（ethmac G0→G1：detailed WL −0.86%、
via −3.53%）继续支持 guide1；G2 与 G1 的配对 detailed 实验见 21.4。

### 21.4 ethmac 同路由 G1/G2 配对详细布线（负结果）

同一份 ethmac GR 路由同时写出 G1（expand=1）与 G2（expand=2）两套 guide，
分别跑相同 TritonRoute 流程：

| 指标 | G1 | G2 | 变化 |
| --- | ---: | ---: | ---: |
| detailed WL (µm) | 396,183 | 396,434 | +251（+0.063%） |
| detailed vias | 209,983 | 208,819 | −1,164（−0.554%） |
| DRC | 0 | 0 | 持平 |
| joint connectivity | passed | passed | 持平 |
| detailed 运行时间 | 1,895 s | 7,916 s | 4.18× |

结论：G2 收益极小且 detailed 时间暴涨，**保留 guide1，不推广 guide2**。
数据：`result-3/finaltry_time/guidepair/`。

### 21.5 E_r6（106.948 s）完整详细布线验证（2026-12-14）

输入 `result-3/finaltry_time/E_r6/`（106.948 s），详细输出
`result-3/finaltry_time/detail_E_r6/`；流程同 §17
（`detailroute-3dchange`，`--jobs 4 --threads 8`，7 case × top/bottom）。

| 案例 | detailed WL (µm) | detailed vias | HBT | DRC | 验证 |
| --- | ---: | ---: | ---: | ---: | --- |
| aes | 151,765 | 122,315 | 406 | 0 | PASSED |
| tinyRocket | 328,282 | 202,112 | 1,966 | 0 | PASSED |
| ethmac | 392,883 | 209,832 | 3,820 | 0 | PASSED |
| mor1kx | 1,331,664 | 521,562 | 4,699 | 0 | PASSED |
| jpegencode | 2,486,661 | 1,387,658 | 17,439 | 0 | PASSED |
| ariane | 3,080,142 | 1,330,940 | 15,824 | 0 | PASSED |
| bp | 4,401,029 | 1,871,409 | 17,616 | 0 | PASSED |
| **合计** | **12,172,426** | **5,645,828** | **61,770** | **0** | **7/7** |

7/7 全部 geometry passed、joint connectivity passed、DRC 0；
`verify_final_provenance.py` status **PASSED**、0 errors，guides、
components.jsonl、hbt_assignment.tsv 哈希全部与 E_r6 匹配。

对比旧 C 阵列详细验证 `finaltry2_r10`（§20.4）：

- detailed WL 12,172,763 → **12,172,426 µm**（−337，−0.0028%）；
- detailed vias 5,647,308 → **5,645,828**（−1,480，−0.0262%）；
- HBT 61,770 持平；DRC 均 0；aes/ethmac 完全相同，其余 case 差异在
  ±258 µm / ±1,323 via 以内（Stage-1 预算落点导致的既有微小差异）。

数据：`result-3/finaltry_time/detail_E_r6/`（含
`final_provenance_check.json`），汇总 `detail_E_r6_summary.md`。
未修改或覆盖已发布的 final / 旧结果目录；E_r6 为 C 阵列最快样本，
论文的 H3D 公平主对比仍以 §2 的 B 组数据为准。

## 22. `finaltry-time2`：90 s 以内优化与 H_r6 完整详细验证（2026-12-15，追加）

分支 `finaltry-time2` 从 `finaltry-time` @`7f74a5a` 创建。两轮优化提交：

- `3d612fc`：A* 工作区标签压缩 40→16 字节、64 位 point key + 4-ary
  最小堆、dense HBT landing 表、Stage 3 线边容量按坐标读取、内联
  `validPoint`/`checkView`/neighbors 合法性、bp Stage 3 dense 容量缓存、
  Stage 3 压力标志增量维护。
- `4cd2364`：消除 A* 启发式每次扩展的 `jdag_maze_astar` JSON 配置查找
  与 distancePrice/层数/边界缓存；`stepCostStage3`/`wireUm`/`externalDemand`/
  `neighbors`/`center` 内联；`OwnerEdit` 单次提交有序 vector 暂存；
  `commitPrepared`/`replacePrepared` 循环合并；`extendPath` vector 差集 +
  稳定排序 demand 向量；复用 `PreparedRoute` 做容量校验。

### 22.1 第 1 轮（G 组，opt11 @ `3d612fc`）10 次总体布线

| 轮次 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 | 10 |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| RT (s) | **99.502** | 100.784 | 102.153 | 103.790 | 99.944 | 103.092 | 103.173 | 102.633 | 102.423 | 102.049 |

min / median / mean / max = **99.502 / 102.288 / 101.954 / 103.790 s**。
70/70 SUCCESS、0 overflow；质量与基线一致。G_r1（99.502 s）曾启动
详细布线，随后按用户要求停止，未记为验证结果。

### 22.2 第 2 轮（H 组，opt16 @ `4cd2364`）10 次总体布线

| 轮次 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 | 10 |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| RT (s) | 88.060 | 90.040 | 90.392 | 89.874 | 88.502 | **87.036** | 91.524 | 91.169 | 90.205 | 87.110 |

min / median / mean / max = **87.036 / 89.957 / 89.391 / 91.524 s**。
70/70 SUCCESS、0 overflow；7 个 case 的 WL/via/HBT 在 10 轮中完全确定
且与基线一致（ariane 为 2,912,918.400003 值）。H_r6（87.036 s）低于
G_r1（99.502 s）与 99.944 s，被选为详细布线输入。相对 E_r6（106.948 s）
−19.912 s（−18.62%）；H3D 空载 86.39 s 口径中位 1.041×、最好 1.007×
（注意这是 C 阵列结果，论文公平主对比仍以 B 组为准）。

### 22.3 H_r6（87.036 s）完整详细布线验证

输入 `result-3/finaltry_time2/H_r6/`，详细输出
`result-3/finaltry_time2/detail_H_r6/`，流程同 §17。

| 案例 | GR RT (s) | detailed WL (µm) | detailed vias | HBT | DRC | 验证 |
| --- | ---: | ---: | ---: | ---: | ---: | --- |
| aes | 1.694 | 151,765 | 122,315 | 406 | 0 | PASSED |
| tinyRocket | 2.766 | 328,282 | 202,112 | 1,966 | 0 | PASSED |
| ethmac | 3.090 | 392,883 | 209,832 | 3,820 | 0 | PASSED |
| mor1kx | 7.619 | 1,331,658 | 521,591 | 4,699 | 0 | PASSED |
| jpegencode | 16.229 | 2,486,661 | 1,387,658 | 17,439 | 0 | PASSED |
| ariane | 19.399 | 3,080,142 | 1,330,940 | 15,824 | 0 | PASSED |
| bp | 36.240 | 4,401,029 | 1,871,409 | 17,616 | 0 | PASSED |
| **合计** | **87.036** | **12,172,420** | **5,645,857** | **61,770** | **0** | **7/7** |

7/7 全部 geometry passed、joint connectivity passed、DRC 0；
`verify_final_provenance.py` status **PASSED**、0 errors，guides、
components.jsonl、hbt_assignment.tsv 哈希全部与 H_r6 匹配。

对比：

- vs E_r6（106.948 s；12,172,426 / 5,645,828 / 61,770）：GR **−18.62%**，
  detailed WL −6 µm（−0.00005%）、vias +29（+0.0005%）、HBT 相同；
- vs 旧 finaltry2_r10（126.850 s；12,172,763 / 5,647,308 / 61,770）：
  GR **−31.39%**，detailed WL −343 µm（−0.0028%）、vias −1,451
  （−0.0257%）、HBT 相同。

数据：`result-3/finaltry_time2/detail_H_r6/`（含
`final_provenance_check.json`），汇总 `detail_H_r6_summary.md`。
未修改或覆盖已发布的 final / 旧结果目录；本次结果仍为 C 阵列，
论文 H3D 公平主对比仍以 §2 的 B 组 detailed 数据为准。


---

## 23. `finaltry-time2` B 阵列 10 次总体布线与 B_r7（85.816 s）完整详细验证（2026-12-19，追加）

分支 `finaltry-time2` @ `4cd2364`，二进制 `/tmp/route_finaltry_time_opt16`
（md5 `b610fbf585da895cac03e7074c58a650`）。输入使用
`result-3/finaltry_experiment/02_fairness/manifests_h3d_array`（公平 B 阵列，
H3D 同口径 `origin=[0,140]`、`pitch=[6000,6400]`；站点数逐 case 与 H3D 可用数一致）。
每次 7 case 并行、每 case `--threads 1`。

### 23.1 B 阵列 10 次总体布线

| 轮次 | B_r1 | B_r2 | B_r3 | B_r4 | B_r5 | B_r6 | B_r7 | B_r8 | B_r9 | B_r10 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| RT (s) | 92.262 | 88.789 | 88.918 | 90.599 | 90.848 | 86.703 | **85.816** | 91.007 | 87.182 | 85.902 |

min / median / mean / max = **85.816 / 88.854 / 88.803 / 92.262 s**。
70/70 SUCCESS、0 unrouted、0 overflow；HBT 全部 61,175；GR WL 11,648,715.2–11,648,723.6 µm、
GR via 3,830,502–3,830,504。详细汇总见 `result-3/finaltry_time2/B_10run_summary.md`。

### 23.2 B_r7（85.816 s）完整详细布线验证

| case | GR RT (s) | detailed WL (µm) | detailed vias | HBT | DRC | 验证 |
|---|---:|---:|---:|---:|---:|---|
| aes | 1.636 | 151,788 | 122,275 | 408 | 0 | PASSED |
| tinyRocket | 2.753 | 331,266 | 202,486 | 1,967 | 0 | PASSED |
| ethmac | 3.373 | 396,210 | 209,976 | 3,789 | 0 | PASSED |
| mor1kx | 8.855 | 1,331,246 | 521,611 | 4,671 | 0 | PASSED |
| jpegencode | 15.776 | 2,488,520 | 1,386,756 | 17,371 | 0 | PASSED |
| ariane | 19.649 | 3,085,066 | 1,330,470 | 15,757 | 0 | PASSED |
| bp | 33.774 | 4,408,511 | 1,871,518 | 17,212 | 0 | PASSED |
| **合计** | **85.816** | **12,192,607** | **5,645,092** | **61,175** | **0** | **7/7** |

7/7 全部 geometry passed、joint connectivity passed、DRC 0；
`result-3/finaltry_time2/detail_B_r7/final_provenance_check.json` status **PASSED**、0 errors。
相对 H3D 逐 case 合计（12,590,432 / 5,896,904 / 78,649）：
detailed WL −3.16%、vias −4.27%、HBT −22.22%。

首次 B 阵列运行 `B_r1`（92.262 s）的详细验证仍保留在 `detail_B_r1/`：
12,193,203 µm / 5,645,415 / 61,175，7/7 PASSED、provenance PASSED。
B_r7 相对 B_r1：WL −596 µm、vias −323、HBT 相同。
详细汇总见 `result-3/finaltry_time2/detail_B_r7_summary.md`。
未修改或覆盖已有 H_r6/C 阵列、B_r1 及旧结果目录。


---

## 24. `finaltry-time3` B 阵列 10 次总体布线、W_r6 详细验证与三阶段时间占比（2026-12-24，追加）

分支 `finaltry-time3` @ `8769770`（`perf: 优化 JDAG 全局布线热路径并保持解等价`），
二进制 `/tmp/route_finaltry_time3_v9`（md5 `f9e1c6bb96bdde40aed829096f3a6be6`，
与 `build-gpu/route` 一致）。输入使用公平 B 阵列
`result-3/finaltry_experiment/02_fairness/manifests_h3d_array`；每轮 7 case 并行、
每 case `--threads 1`。本轮优化保持路由/guide 决定确定等价，Stage-1 关闭的
ariane/bp 确定性对照与优化前 route/guide 哈希一致。

### 24.1 W 组 10 次总体布线

| 轮次 | W_r1 | W_r2 | W_r3 | W_r4 | W_r5 | W_r6 | W_r7 | W_r8 | W_r9 | W_r10 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| RT (s) | 65.254 | 64.639 | 65.504 | 64.890 | 65.861 | **62.657** | 64.619 | 64.532 | 65.585 | 65.963 |

min / median / mean / max = **62.657 / 65.072 / 64.950 / 65.963 s**。
70/70 SUCCESS、0 overflow、0 unrouted；每轮 HBT 合计均为 `61,175`。
详细汇总见 `result-3/finaltry_time3_v4/W_10run_summary.md`。

### 24.2 W_r6（62.657 s）完整详细布线验证

| case | GR RT (s) | detailed WL (µm) | detailed vias | HBT | DRC | 验证 |
|---|---:|---:|---:|---:|---:|---|
| aes | 1.310 | 151,788 | 122,275 | 408 | 0 | PASSED |
| tinyRocket | 2.380 | 331,390 | 202,725 | 1,967 | 0 | PASSED |
| ethmac | 2.460 | 396,185 | 209,978 | 3,789 | 0 | PASSED |
| mor1kx | 5.864 | 1,331,246 | 521,611 | 4,671 | 0 | PASSED |
| jpegencode | 12.129 | 2,488,520 | 1,386,756 | 17,371 | 0 | PASSED |
| ariane | 14.487 | 3,085,145 | 1,330,231 | 15,757 | 0 | PASSED |
| bp | 24.028 | 4,407,791 | 1,871,037 | 17,212 | 0 | PASSED |
| **合计** | **62.657** | **12,192,065** | **5,644,613** | **61,175** | **0** | **7/7** |

7/7 全部 geometry passed、joint connectivity passed、DRC 0；
`result-3/finaltry_time3_v4/detail_W_r6/final_provenance_check.json` status
**PASSED**、0 errors。详细批处理实际 wall 约 4 小时 33 分钟
（2026-12-24 01:11:38 → 05:45:12，jobs=7、threads=8）。详细汇总见
`result-3/finaltry_time3_v4/detail_W_r6_summary.md`；未修改或覆盖已发布
final / 旧结果目录，论文 B 组主对比仍保留原统一版本数据。

### 24.3 W_r6 三阶段时间占比

计时口径为 `routing_total_seconds`：路由器入口到最终合法提交，不含输入导入、
guide 输出（W_r6 guide 输出 20.017 s）。阶段时间为 `routing_statistics.json`
中 `stage1_seconds / stage2_seconds / stage3_seconds`。

| 阶段 | 时间 (s) | 占 routing_total | 占三阶段合计 |
|---|---:|---:|---:|
| Stage 1：联合 DP 初始布线 | 3.521 | 5.62% | 6.49% |
| Stage 2：portal DAG 增广/事务重布 | 0.000021 | ~0.00% | ~0.00% |
| Stage 3：严格容量三维稀疏迷宫 | 50.712 | 80.94% | 93.51% |
| 三阶段合计 | 54.233 | 86.55% | 100% |
| 其他 | 8.424 | 13.44% | — |
| **routing_total** | **62.657** | **100%** | — |

其他 8.424 s 的组成：初始化 3.012 s（4.81%）、单 die `local_pattern`
预处理 3.106 s（4.96%，主要发生在 bp）、预处理/网排序/快照等 2.306 s（3.68%）。

逐 case 阶段时间（s）：

| case | Stage1 | Stage2 | Stage3 | Stage3 占该 case total |
|---|---:|---:|---:|---:|
| aes | 0.5159 | ~0 | 0.6435 | 49.10% |
| tinyRocket | 0.5008 | ~0 | 1.6911 | 71.06% |
| ethmac | 0.5010 | ~0 | 1.7381 | 70.67% |
| mor1kx | 0.5018 | ~0 | 4.8444 | 82.62% |
| jpegencode | 0.5009 | ~0 | 10.3667 | 85.47% |
| ariane | 0.5007 | ~0 | 12.6956 | 87.64% |
| bp | 0.5001 | ~0 | 18.7325 | 77.96% |

10 轮总体均值口径：Stage1 3.521 s（5.42%）、Stage2 约 0 s、Stage3
平均 52.045 s（80.13%），Stage3 占比范围 79.4%–81.4%。

关键观察：

- 当前最终配置实际是“Stage 1 短 seed + Stage 3 严格迷宫为主”：
  每个 case 的 `seed_seconds = 0.5`，Stage1 均在约 0.500 s 触发
  `SEARCH_LIMIT`，总计 3.521 s；Stage2 因 manifest `jdag_stage2_rounds = 0`
  未执行；Stage3 总 50.712 s，占核心路由 80.94%。
- Stage 3 的绝对主体是 SparseMaze 搜索：全局 `maze_seconds = 41.762 s`，
  占 `routing_total` 的 **66.65%**、占 Stage 3 wall 的 **82.35%**；
  其余为提交、校验、替换、压力刷新、快照等。全局 `commit_seconds = 3.519 s`、
  `validation_seconds = 1.330 s`、`save_best` 1.020 s（commit/validation
  包含 Stage1 与 local pattern 的提交校验）。
- 设计越大 Stage3 占比越高（ariane 87.64%，jpegencode 85.47%）；继续压缩
  核心时间的主要目标仍是 Stage 3 的迷宫搜索与严格容量事务开销。

---

## 25. `finaltry-time4`（2026-12-26 补录）：GPU 增量选点与 H 组混合局部精修（GR-only）

分支 `finaltry-time4` @ `e325b1d`（父提交 `494fd12`/`finaltry-time3` 线），
在 time3 上增加扇出分级局部路由与严格迷宫精修实验开关（`jdag_wl_refine_seconds`、
`jdag_wl_refine_local_first` 等）。本分支的候选均为 **GR-only**；在
`result-3/finaltry_time4/` 下没有任何 `report.json`/detail 输出，**详细布线未运行（NA）**。

### 25.1 G 组：GPU 增量最近邻查询 10 轮（B 阵列）

配置：`jdag_maze_gpu_select_kernel=true`、`jdag_maze_gpu_select_incremental=true`，
其余同 time3 W 组 B 阵列 manifest；每 case `-threads 1`。

| run | G_r1 | G_r2 | G_r3 | G_r4 | G_r5 | G_r6 | G_r7 | G_r8 | G_r9 | G_r10 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| RT (s) | 69.311 | 67.184 | 71.088 | 66.994 | 66.324 | 66.868 | 67.328 | 67.650 | 67.467 | 68.286 |

- RT：min 66.324 / median 67.397 / mean 67.850 / max 71.088 s；70/70 SUCCESS、0 overflow、0 unrouted。
- WL 11,648,652.2–11,648,721.5 µm；vias 3,830,502–3,830,526；HBT 61,175（G_r3 为 61,176）。
- 相对 W_r6 CPU 基线 62.657 s：均值 +8.29%，劣于 W_r6；相对 W 组 CPU 10 轮均值 64.950 s：+4.46%。
- 详细布线：**NA（未运行）**。数据：`result-3/finaltry_time4/gpu_inc_G_r1..r10/`。

### 25.2 H 组：混合 local_pattern min5 + 1s local-first 精修 10 轮（B 阵列）

统一配置：`jdag_local_pattern_seconds=30.0`、`jdag_local_pattern_min_pins=5`、
`jdag_order=hpwl`、`jdag_wl_refine_seconds=1.0`、`jdag_wl_refine_local_first=true`。

| 指标 | min | median | mean | max | 相对 W_r6 均值 |
|---|---:|---:|---:|---:|---:|
| WL (µm) | 11,563,899.75 | 11,563,981.65 | 11,564,001.81 | 11,564,149.65 | **-0.727%** |
| vias | 3,765,811 | 3,766,687 | 3,766,720.6 | 3,768,106 | **-1.665%** |
| HBT | 61,225 | 61,225 | 61,225 | 61,225 | +0.082% |
| RT (s) | 73.046 | 74.239 | 75.065 | 80.381 | **+19.802%** |

- 70/70 case SUCCESS、0 overflow、0 unrouted；相对 W_r6：WL -0.727%、vias -1.665%、HBT +0.082%、RT +19.802%。
- 最好时间样本为 `H_r10`（73.046 s），最好 WL 样本为 `H_r9`（11,563,899.75 µm，73.522 s）。
- 详细布线：**NA（未运行）**。数据：`result-3/finaltry_time4/H_10run_summary.md`、`H_r1..r10/`。

### 25.3 本分支其他实验

`result-3/finaltry_time4/exp_*` 下还有 20 余组 GR-only 探针（`exp_order_hpwl`、
`exp_bp_lp_min5`、`exp_hybrid_min4/5_all`、`exp_hybrid_min5_refine2_all`、
`exp_seed_tiny`、`exp_unified_hpwl`、`exp_stride2_probe`、`exp_parallel_*`、
`exp_multitarget_probe`、`exp_hbt_access_probe`、`gpu_probe_*` 等），均只有 GR summary，
**没有任何 detailed 验证**。其中 `exp_hybrid_min5_refine2_all`（GR-only）：
WL 11,562,209.3（-0.743%）、vias 3,757,115（-1.916%）、HBT 61,221（+0.075%）、
RT 83.563 s（+33.365%）。完整列表见 `result-3/finaltry_time4/*/summary.md`。

**结论**：`finaltry-time4` 的 H 组在线长/vias 上有小幅 GR 改善，但时间明显变慢（+19.8%），
且没有详细布线验证；G 组 GPU 增量方案反而比 W_r6 更慢。该分支暂无优于 W_r6 的完整验证候选。

---

## 26. `finaltry-ctssta`（2026-12-26 补录）：W_r6 的 Open3DBench 时序/PPA 验证

分支 `finaltry-ctssta` @ `38ef67e`（从 `finaltry-time3` 的 `0d709cb` 代码点分出），
不是新的布线算法分支：**没有产生新的 GR 或 detailed 路由结果**，而是新增
`scripts/open3dbench/` 转换/评估脚本与 `时序总结.md`、`docs/paper4/创新点包装.md`。
其布线输入固定为 W_r6：

- 总体布线：`result-3/finaltry_time3_v4/W_r6/`（62.657 s，7/7 SUCCESS，0 overflow/unrouted）。
- 详细布线：`result-3/finaltry_time3_v4/detail_W_r6/`（12,192,065 µm，5,644,613 vias，
  HBT 61,175，DRC 0，7/7 详细验证 PASSED，provenance PASSED）。

### 26.1 官方 Open3DBench SDC 时序（仅 AES 可做，proxy 非 signoff）

| 指标 | W_r6 AES | H3D author AES |
|---|---:|---:|
| Clock period (ns) | 0.82 (Open3DBench SDC) | 0.82 |
| Setup WNS (ns) | -1.458577 | -1.119125 |
| Setup TNS (ns) | -133.761887 | -92.260056 |
| Hold worst slack (ns) | 0.090996 | 0.091782 |
| Total power (W) | 0.345 | 0.345 |
| Area (µm²) | 18547.0 | 18564.0 |

- 只有 AES 有匹配的 Open3DBench 3D SDC（`aes_cipher_top.sdc`）；`tinyRocket`、
  `ethmac`、`mor1kx`、`jpegencode`、`ariane`、`bp` 缺少官方 3D SDC 或缺少时钟 pin/端口，
  其 WNS/TNS 记为 **UNVERIFIED/NA**，未编造时钟约束。
- 结果目录：`result-3/ctssta_probe/summarize_wr6.out`、`result-3/ctssta_probe/all_cases_status.out`。

### 26.2 统一 1.0 ns 虚拟时钟 proxy（七 case，全部标注为 proxy，不是 signoff STA）

| case | setup WNS (ns) | setup TNS (ns) | hold worst (ns) |
|---|---:|---:|---:|
| aes | -1.278577 | -105.654259 | 0.090996 |
| tinyRocket | -1.875930 | -2390.414062 | 0.076284 |
| ethmac | -0.476439 | -29.561914 | -0.004120 |
| mor1kx | -2.471368 | -947.648132 | 0.077879 |
| jpegencode | -1.378191 | -4335.410156 | 0.076984 |
| ariane | -23.468021 | -170138.328125 | 0.074870 |
| bp | -6.783342 | -39835.574219 | 0.059072 |

- 虚拟时钟为所有寄存器 clock pin 上的 ideal `vclk`（period 1.0 ns），无 CTS/时钟树；
  HBT 在 Open3DBench 中为零延迟虚拟 buffer，未建模真实 HBT RC/耦合；结果不是 signoff。
- 汇总来源：`result-3/ctssta_probe/uniform_vclk_summary.out`、`时序总结.md`。

---

## 27. `finaltry-coopt`（2026-12-26 补录）：FLUTE 组件级三维协同尝试

分支 `finaltry-coopt` @ `40eef3b`（基于 `finaltry-time3`）；新增
`src/native/FluteComponentRouter.{h,cpp}` 并接入 `JdagRouter` 的 late FLUTE 组件级候选。
记录分两轮：r1 为 v1 协同（GR-only，未做 detailed），r2 为统一配置的 FLUTE late
候选（GR + 完整 detailed）。

### 27.1 r1（GR-only，详细布线 NA）

| 指标 | W_r6 | coopt r1 | 变化 |
|---|---:|---:|---:|
| GR WL (µm) | 11,648,719.4 | 11,559,155.9 | -0.769% |
| GR vias | 3,830,503 | 3,760,753 | -1.821% |
| GR HBT | 61,175 | 61,220 | +0.074% |
| GR RT (s) | 62.657 | 140.433 | 2.24× |

- 7/7 SUCCESS，0 overflow/unrouted/HBT violation；配置包含 local_pattern min5、portfolio、
  refine、cooperative group；多网组重布耗时大但收益小。
- 详细布线：**NA（未运行）**。数据：`result-3/finaltry_coopt/r1/summary.md`。

### 27.2 r2（统一配置，GR + detailed 完整）

统一算法配置（7 case 相同）：`jdag_order=hpwl`、`jdag_local_pattern_seconds=30`、
`jdag_local_pattern_min_pins=5`、`jdag_flute_prepass_seconds=60`、
`jdag_flute_prepass_pins=16`、`jdag_flute_prepass_late=true`、
`jdag_flute_prepass_cross_only=true`、`jdag_flute_scale=true`、
`jdag_flute_plan_hbt_weight=8`、`jdag_flute_site_weight=1`、
`jdag_flute_cross_pair_keep=4`、`jdag_flute_order=pins_desc`、
`jdag_flute_post_seconds=60`；其余算法参数统一（详见 r2 manifest）。

**总体布线（GR）**：7/7 SUCCESS，WL 11,530,873.7（-1.012%）、vias 3,918,811（+2.305%）、
HBT 63,001（+2.985%）、RT 67.251 s（+7.3%）；详见 `result-3/finaltry_coopt/r2/summary.md`。

**详细布线**（`result-3/finaltry_coopt/detail_r2/`）：7/7 PASSED，DRC 0、joint passed、
geometry passed、provenance PASSED（errors=[]）。

| case | W_r6 detailed WL | r2 detailed WL | ΔWL | W_r6 vias | r2 vias | W_r6 HBT | r2 HBT | DRC |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| aes | 151,788 | 151,616 | -0.113% | 122,275 | 122,087 | 408 | 397 | 0 |
| tinyRocket | 331,390 | 330,293 | -0.331% | 202,725 | 202,587 | 1,967 | 1,969 | 0 |
| ethmac | 396,185 | 396,089 | -0.024% | 209,978 | 210,921 | 3,789 | 3,820 | 0 |
| mor1kx | 1,331,246 | 1,322,014 | -0.693% | 521,611 | 524,700 | 4,671 | 5,086 | 0 |
| jpegencode | 2,488,520 | 2,477,612 | -0.438% | 1,386,756 | 1,389,397 | 17,371 | 17,457 | 0 |
| ariane | 3,085,145 | 3,075,499 | -0.313% | 1,330,231 | 1,331,956 | 15,757 | 15,892 | 0 |
| bp | 4,407,791 | 4,390,079 | -0.402% | 1,871,037 | 1,896,731 | 17,212 | 18,380 | 0 |
| **合计** | **12,192,065** | **12,143,202** | **-0.401%** | **5,644,613** | **5,678,379** | **61,175** | **63,001** | **0** |

- detailed wall 合计约 14.06 h（W_r6 约 14.09 h）；详细汇总见
  `result-3/finaltry_coopt/detail_r2/summary_r2_vs_Wr6.md`、`summary.md`、
  `final_provenance_check.json`，完整记录见 `docs/paper4/coopt_r2_record.md`。
- **结论**：r2 只有 detailed WL 单项小幅下降（-0.401%）；HBT +2.985%、vias +0.598%、
  GR 时间 +7.3%，综合指标不优于 W_r6（按 WL+HBT 指标反而更差）。**W_r6 仍作为主版本，
  r2 作为负结果/边界记录，不替换主结果。**
- 分支中的 `flute_*`、`tmp_*`、`r2_*_dev` 等目录都是开发期 GR 诊断/负结果，不是正式候选；
  仅 r2 完成了全 7 case detailed 验证。

---

## 28. `finaltry_experiment`（2026-12-26 补录）：验证 campaign 与阵列公平性

分支 `finaltry_experiment` @ `d9f7670`（基于 `finaltry` @ `5ee1838`），是实验/分析
分支，不新增布线主候选；核心结果见
`result-3/finaltry_experiment/09_final_report/final_report.md`。

### 28.1 总体布线（B/C 组）

- B 组（H3D 实际 3.0×3.2 µm 阵列）：GR 3 次 **135.221 / 126.942 / 132.587 s**
  （中位 132.587 s，相对 H3D 空载 86.39 s 为 1.535×）；全部 7/7 SUCCESS。
- C 组（原 3.0×3.0 µm 阵列，对照）：同窗口中位 **130.317 s**；B 比 C 慢 1.74%，
  GR WL +0.34%、vias -0.10%、HBT -0.96%（阵列公平性差异）。

### 28.2 详细布线

- B 组 `02_fairness/detail_B_r3`：**7/7 PASSED**，detailed WL **12,193,372 µm**、
  vias **5,645,188**、HBT **61,175**、DRC 0，provenance PASSED。
  对比 H3D 逐 case 合计（12,590,432 / 5,896,904 / 78,649）：WL **-3.15%**、
  vias **-4.27%**、HBT **-22.22%**。
- C 组数值引用 `finaltry2_r10` 详细验证（§20.4）：12,172,763 / 5,647,308 / 61,770。
- `08_sensitivity/detail_G0` 仅覆盖 ethmac、mor1kx 两个 case，**不是完整 7/7 详细验证**。
- 另有 `guide_ablation_detailed.md` 等 sensitivity 结果，均只在报告指定子集上有效。

### 28.3 主要实验结论

- S0lp（关闭 joint DP、保留 local pattern + maze）与完整版在 7 case 上 WL/vias/HBT
  完全相同，空载中位 128.977 s，比完整 B 组 132.587 s 更快 2.7%：最终配置下
  **Stage-3 稀疏迷宫**是质量与时间主导；joint DP/BS-JDP 的正确性有 5,000+400 组
  等价验证，但当前配置下不贡献最终质量。
- 迷宫惰性源点/层间下界：M2→M3 解完全相同，pushes 下降明显，空载中位
  175.548→129.400 s（-26.3%）。
- 该分支没有新的独立路由候选；总体/详细数值均来自 finaltry/C/B 复现实验与已有详细输出。

---

## 29. 截至 2026-12-26 全分支索引（40 个本地分支）

### 29.1 Paper4 主线/近期分支（22 个）

| 分支 | 代码点 | 总体布线（GR） | 详细布线 | 详细验证/记录 |
| --- | --- | --- | --- | --- |
| `paperV4` | `6353f7d` | final 1,096.43 s；v2 单线程 373.65 s；7/7 | v2 12,262,593 / 5,925,643 / 61,910；final 12,265,493 / 5,939,460 / 61,963；DRC 0 | 7/7 PASSED；§1 |
| `paperV4try` | `c8bd029` | cap10 313.44 s；mt8（8t）297.1 s | cap10 12,169,321 / 5,647,241 / 61,908；mt8 12,169,245 / 5,647,156 / 61,907 | 7/7 PASSED；§2/§18 |
| `paperV4tryTwo` | `14399d4` | 无候选（MST 拓扑负结果） | NA | —；§3 |
| `paperV4Teatry` | `29b6b9a` | 快速 multiportal 221.2 s | 12,472,296 / 5,582,966 / 50,712；DRC 0 | 7/7 PASSED；§4/§18 |
| `v4try` | `81e8534`+工作区 | 262.59 s | 12,169,543 / 5,648,147 / 61,908 | 7/7 PASSED；§5/§18 |
| `v4trysoon` | `95ff5bd`+工作区 | 加速质量 206.33 s（空载中位 196.69 s） | 12,170,653 / 5,647,160 / 61,834 | 7/7 PASSED；§6/§18 |
| `v4trynext` | `5aa4b0b`+WIP | q 227.7 s | 12,179,906 / 5,661,343 / 61,795 | 7/7 PASSED 但 detailed 变差，否决；§7/§18 |
| `v4meeting` | `fa49fc1` | B0 run2 195.83 s（3 次中位 196.69 s） | 12,170,909 / 5,647,110 / 61,835 | 7/7 PASSED；§8/§18 |
| `v4big` | `7298c7a` | 文档/分析分支，无独立七案例候选 | NA | —；§18 |
| `v4time` | `81cba1b` | 175.394 s | 12,170,094 / 5,646,320 / 61,827 | 7/7 PASSED；§11/§18 |
| `v4time-stage3` | `29a57fd` | 164.406 s | 12,169,294 / 5,646,159 / 61,827 | 7/7 PASSED；§18.1 |
| `v4hbt_quanzhong` | `5f039ec` | 164.406 s（同 `v4time-stage3`；电学研究未改权重） | 12,169,294 / 5,646,159 / 61,827 | 7/7 PASSED；§18.1；研究数据 `result-3/hbtTimingStudy/` |
| `v4time-par` | `dc6a564` | 159.860 s | 12,169,975 / 5,645,311 / 61,827 | 7/7 PASSED；§13/§18 |
| `v4hbt_cross` | `546dbe5` | 137.329 s 最小 / 147.582 s 中位 | 12,170,289 / 5,646,519 / 61,827 | 7/7 PASSED（覆盖该样本 guides）；§16/§18 |
| `finaltry` | `5ee1838` | 126.850 s（10 次最小；中位 137.543 s） | 12,172,763 / 5,647,308 / 61,770 | 7/7 PASSED；§20/§20.4 |
| `finaltry-time` | `7f74a5a` | E_r6 106.948 s | 12,172,426 / 5,645,828 / 61,770 | 7/7 PASSED；§21.5 |
| `finaltry-time2` | `f55c6d6` | H_r6 87.036 s；B_r7 85.816 s（B 阵列） | H_r6 12,172,420 / 5,645,857 / 61,770；B_r7 12,192,607 / 5,645,092 / 61,175 | 均 7/7 PASSED；§§22–23 |
| `finaltry-time3` | `edee172` | W_r6 62.657 s（10 轮 min，均值 64.950 s） | 12,192,065 / 5,644,613 / 61,175 | 7/7 PASSED；§24/§24.2 |
| `finaltry-time4` | `e325b1d` | H 组 10 轮均值 75.065 s（WL 11,564,001.8，vias 3,766,720.6，HBT 61,225）；G 组均值 67.850 s；70/70 SUCCESS | **未运行（NA）** | 无详细验证；§25 |
| `finaltry-ctssta` | `38ef67e` | 无新 GR；复用 W_r6 62.657 s | 无新 detailed；复用 W_r6 12,192,065 / 5,644,613 / 61,175 | 复用 W_r6 7/7 PASSED；AES Open3DBench proxy 时序，其余 6 case UNVERIFIED/NA；§26 |
| `finaltry-coopt` | `40eef3b` | r1 140.433 s（7/7）；r2 67.251 s（7/7，WL 11,530,873.7，vias 3,918,811，HBT 63,001） | r1 NA；r2 12,143,202 / 5,678,379 / 63,001；DRC 0 | r2 7/7 PASSED；相对 W_r6 detailed WL -0.401%，HBT +2.985%、vias +0.598%、GR 时间 +7.3%；W_r6 仍主版本；§27 |
| `finaltry_experiment` | `d9f7670` | B 组 3 次 135.221 / 126.942 / 132.587 s（中位 132.587）；C 同窗中位 130.317 s | B 组 12,193,372 / 5,645,188 / 61,175；C 引用 12,172,763 / 5,647,308 / 61,770 | B 组 7/7 PASSED；S0lp/DP/迷宫消融；§28 |
| `f2f-coroute` | `455aaaf` | 三版本对比 v3：GR RT 86.50 s、WL 11,389,106.4 / vias 3,644,842 / HBT 61,198、固定成本 15,278,740.4（vs W_r6 -2.831%）；10 轮 R_r2 最快 84.070 s（wall 52.78 s，WL 11,388,470.1 / vias 3,645,005 / HBT 61,207） | 10 轮最快 R_r2 详细布线 7/7 PASSED：WL 12,182,988 / vias 5,643,157 / HBT 61,207 / DRC 0 / joint+geometry passed；vs W_r6 WL -0.074%、vias -0.026%、HBT +0.052% | 7/7 PASSED；§30 |

### 29.2 历史/早期分支结果（其余 18 个本地分支）

以下分支是 paper4 之前的历史 2D/3D 基线、H3D/CUGR 参考或早期 F2F 演进。它们不在
paper4 的 `finaltry-*` 统一口径里，但保留的历史目录中确实有 GR/详细数据，按实际
目录记录如下（没有全 7 case detailed 的明确标为 NA，不把缺失当 0）。各目录的 WL/via/HBT
为各自历史口径/阵列，不能与 paper4 B 阵列数字直接混算。

| 分支 | 代码点/定位 | 总体布线（GR） | 详细布线 | 数据来源/验证 |
| --- | --- | --- | --- | --- |
| `2d-baseline` | `13640fd`，CUGR 2D 基线 | 无 F2F 3D 七案例 GR 结果（仅有 2D 基线说明 `2d-baseline.md`） | NA | — |
| `3d-change-from-2d-baseline` | `677a1bf`，最早从 2D 移植的多 HBT 3D 阶段 | 无独立 summary；其历史数据与 `change3dResultsOne`/`one-3d` 同源（见下） | NA | — |
| `copy_3d-change-from-2d-baseline` | `016ebad`，数据整理/拷贝前置分支 | 无独立七案例运行 summary | NA | — |
| `one-3d-change-from-2d-baseline` | `991dd4b`，第一版多 HBT 改动；`f2f-phase1` 的 legacy 对照 | `change3dResultsOne`：7/7 GR，WL 12,169,205.3 / vias 4,258,825 / HBT 50,465；router 86.952 s / wall 118.690 s（诊断重跑 router 181.367 s / wall 211.35 s，WL/via/HBT 相同） | **未做全 7 detailed（NA）** | `change3dResultsOne/summary.md`；`results-3/f2f-phase1/comparison.tsv` |
| `two-3d-change-from-2d-baseline` | `4a2ebac`，HBT 候选与重布接受改进（phase1 improved） | `results-3/f2f-phase1` improved：7/7 GR，WL 12,131,745.44 / vias 4,236,416 / HBT 48,142；router 784.559 s / wall 815.29 s（含诊断开销） | 仅 AES detailed 通过：WL 151,536 / vias 123,028 / HBT 381 / DRC 0；**其余 6 case detailed NA** | `results-3/f2f-phase1/comparison.tsv`、`detailed-aes/summary.md` |
| `f2f-pareto-v1` | `f8ad5a6`，Pareto 候选版 | `results-3/pareto-f2f-pareto-v1`：7/7 passed，WL 12,041,476.365 / vias 4,273,724 / HBT 55,119 / overflow 0；router 合计 42,385.785 s / wall 42,419.90 s | `results-3/paretodetail-f2f-pareto-v1`：7/7 passed，detailed WL 12,569,438 / vias 5,677,363 / HBT 55,119 / DRC 0 / joint passed；sum die wall 43,623.21 s | 两目录 `summary.md/tsv`、`verification.json` |
| `3d-new-f2f` | `0172372`，新版 F2F 阶段 | `result-3/new3D`：7/7 PASS，WL 11,660,731.84 / vias 4,146,300 / HBT 57,288；wall 合计 432.917 s | `result-3/new3Ddetail`：7/7 PASS，detailed WL 12,223,066 / vias 5,766,517 / HBT 57,288 / DRC 0 / geometry passed / joint passed | `result-3/new3D/summary.md`、`new3Ddetail/summary.md` |
| `end-3d-new-f2f` | `7f59a3b`，final3D + 交换实验 | `result-3/final3D`：7/7 PASS，WL 11,658,314.745 / vias 4,147,615 / HBT 57,413 | `result-3/final3Ddetail`：7/7 PASS，detailed WL 12,220,993 / vias 5,765,897 / HBT 57,413 / DRC 0 / geometry passed / joint passed | `result-3/final3D/summary.md`、`final3Ddetail/summary.md` |
| `final-new-3d` | `b6396ae`，F2F-JDAG 优化阶段（finalopt） | `result-3/finalopt/summary`：6/7 SUCCESS，bp `PARTIAL_ROUTE`（119 unrouted）；6 个成功 case 合计 WL 7,581,906.5 / vias 2,825,962 / HBT 51,046（含 bp 部分路由合计 WL 10,411,370.9 / vias 3,757,048 / HBT 59,568；router 5,718.39 s / wall 5,748.18 s） | `result-3/finaloptdetail`：6/7 PASSED（aes/tinyRocket/ethmac/mor1kx/jpegencode/ariane），6 case detailed WL 7,882,561 / vias 3,940,477 / HBT 51,046 / DRC 0；**bp `GLOBAL_TREE_CHECK_FAILED`，无有效 detailed** | `result-3/finalopt/summary/global_summary.csv`、`finaloptdetail/summary/detail_summary.csv` |
| `native-3d-f2f` | `f3498c3`，原生 3D 基线 | `result-3/native3d`：7/7 `FEASIBLE_TIME_LIMIT`（均已提交可行解、0 overflow/unconnected）；WL 11,659,499.145 / vias 4,166,247 / HBT 57,459；sum wall 2,724.71 s | `result-3/native3d detail`：7/7 PASSED，detailed WL 12,217,434 / vias 5,754,505 / HBT 57,459 / DRC 0（14 die）/ joint passed | `result-3/native3d/summary.md`、`native3d detail/summary.md` |
| `timeopt_native-3d-f2f` | `b0103b2`，TimeOpt 版本 | `result-3/timeopt`：7/7 `FEASIBLE_FAST`、0 overflow/unconnected；WL 11,661,185.445 / vias 4,153,057 / HBT 57,314；wall 合计 470.529 s | `result-3/timeoptdetail`：7/7 PASSED，detailed WL 12,223,929 / vias 5,762,902 / HBT 57,314 / DRC 0 / joint passed | `result-3/timeopt/summary.md`、`timeoptdetail/summary.md` |
| `3d-update-from-newbranch` | `f7ad33c`，运行时间优化实验 | `result-3/update3Dsummary`：7/7 PASSED（单线程正式合计 WL 11,660,708.745 / vias 4,153,276 / HBT 57,314 / Global RT 437.275 s；包含输入/三阶段/输出口径） | `result-3/update3Dsummary/detailed_routing_summary`：7/7 PASSED（21/21 报告完整），detailed WL 12,222,768 / vias 5,761,913 / HBT 57,314 / DRC 0；detail wall 合计约 11,830.79 s | `result-3/update3Dsummary/summary.md`、`global_routing_summary.md`、`detailed_routing_summary.md` |
| `h3d-dev` | `76297e5`，H3D/CUGR 参考代码 | 无本仓库独立 F2F-JDAG 七案例记录；H3D 作者参考输出另存 `results_3D/results-3`（GR 7/7，WL 12,043,114.03 / vias 5,507,043 / HBT 78,152 / wall 131.12 s；bp wire overflow 93） | H3D 作者参考 `results_3D/detail-routing-3`：7/7 DRC 0（ariane bottom 初次几何审计因转义名失败，经 identifier recheck 通过，routed DEF/DRC 哈希未变），detailed WL 12,580,562 / vias 5,904,282 / HBT 78,152；sum die wall 11,192.79 s | `results_3D/results-3/README.md`、`results_3D/detail-routing-3/README.md`；这是 H3D 参考，不是本分支自跑 F2F-JDAG |
| `h3d-dp` | `f806117`，H3D DP 研究 | 无独立 F2F-JDAG 七案例 summary | NA | — |
| `h3d-2weimi` | `c1a3c89`，H3D 代码保存 | 无独立 F2F-JDAG 七案例 summary | NA | — |
| `cugr-hbt-lagal` | `76297e5`，CUGR/HBT 旧实验 | 无 F2F 3D 七案例 summary | NA | — |
| `cugr-study` | `33d6f73`，CUGR 注释/学习 | 无 F2F 3D 七案例 summary | NA | — |
| `main` | `76297e5`，CUGR 2D 上游主线 | 无 F2F 3D 七案例 summary | NA | — |

### 29.3 记录口径

- GR = `routing_total_seconds` 7 case 合计（除注明线程数外均为单线程 `-threads 1`）。
- detailed WL/vias/HBT 均为 7 case top+bottom 合计；DRC 为 top+bottom 合计。
- 标 `NA`/`未运行` 的 detailed 表示没有对应全 7 case `report.json`，不能当成 0；
  `UNVERIFIED/NA` 的时序表示缺少官方 SDC/时钟约束，不能编造。
- 本文件新增的 2026-12-26 补录均未修改或覆盖已发布结果目录。


---

## 30. `f2f-coroute`（2026-12-27 补录）：四阶段协同重构、运行时优化与详细布线

分支 `f2f-coroute` @ `455aaaf`（基于 `finaltry-time3` @ `066c9c9`），实现并验证了：
统一资源账本上的四阶段协同（Stage1 初始布线、Stage2 双 Steiner 森林 / 多状态 GF(2) 压缩 /
HBT 变换、Stage3 主动资源交换与 blocker 反推 / 精确或 Lagrangian 联合分配 / 原子提交、
Stage4 completion + pattern polish + FST / 增量重连 / 反馈交换修复）；动态资源价格；
安全非冲突组并行；重复状态检测；线性 + HGNN 真实 utility 标签训练/推理（默认关闭）；
独立 validator 扩展；同时修复站点池截断、`borrow_seconds`、统计计时与保留率等问题。
所有结果保留在 `result-3/f2f-coroute-v3/`；详细布线原始输出在 `/dev/shm/v3_detail_best/`。

### 30.1 总体布线三版本对比（同批次数值，FAIR B 阵列）

| 版本 | WL (um) | Via | HBT | 统一固定成本 | GR RT 7-case 合计 (s) | 批次 wall (s) |
|---|---:|---:|---:|---:|---:|---:|
| `finaltry-time3` 基线 | 11,648,717.30 | 3,830,504 | 61,175 | 15,723,921.30 | 64.79 | 48.58 |
| 改动前 A7 | 11,395,605.76 | 3,660,543 | 61,288 | 15,301,300.76 | 101.37 | 52.96 |
| `f2f-coroute` v3 | 11,389,106.42 | 3,644,842 | 61,198 | 15,278,740.42 | 86.50 | 52.74 |

- v3 vs time3：WL **-2.229%**、Via **-4.847%**、HBT +23（+0.038%，未强压）、统一固定成本 **-2.831%**；GR RT +33.5%，批次 wall +8.6%。
- v3 vs 改动前 A7：WL -0.057%、Via -0.429%、HBT -90、固定成本 -0.147%、GR RT -14.7%。
- 7/7 SUCCESS，独立 validator PASSED，unrouted=0、wire/via/HBT overflow=0、HBT conflict=0。

### 30.2 10 轮总体布线与选中轮

配置 `result-3/f2f-coroute-v3/configs/A7_collaborative_v3.json`，二进制 `build-gpu/route`，
每轮 7 case 并行、每 case `-threads 1`（`jobs=7`）。10/10 轮全部成功：

| round | RT 合计 (s) | wall (s) | WL (um) | Via | HBT | 状态 |
|---|---:|---:|---:|---:|---:|---|
| R_r1 | 85.948 | 53.76 | 11,388,738.92 | 3,645,000 | 61,207 | OK |
| **R_r2（最快/选中）** | **84.070** | **52.78** | **11,388,470.12** | **3,645,005** | **61,207** | **OK** |
| R_r3 | 86.010 | 54.75 | 11,388,690.62 | 3,645,407 | 61,200 | OK |
| R_r4 | 91.983 | 56.37 | 11,389,297.52 | 3,645,249 | 61,208 | OK |
| R_r5 | 88.601 | 54.43 | 11,388,888.02 | 3,645,317 | 61,209 | OK |
| R_r6 | 97.927 | 59.78 | 11,389,455.02 | 3,645,410 | 61,202 | OK |
| R_r7 | 88.699 | 53.85 | 11,389,060.22 | 3,644,971 | 61,197 | OK |
| R_r8 | 87.867 | 54.96 | 11,388,976.22 | 3,644,959 | 61,198 | OK |
| R_r9 | 88.265 | 58.33 | 11,388,770.42 | 3,645,464 | 61,194 | OK |
| R_r10 | 92.842 | 59.36 | 11,389,473.92 | 3,645,257 | 61,198 | OK |

R_r2 完整输出保存在 `/dev/shm/v3_10run_best/`；小文件在 `result-3/f2f-coroute-v3/10run/selected/`。

### 30.3 选中 R_r2 的完整 7-case 详细布线（vs time3 W_r6）

详细布线使用 OpenROAD/TritonRoute（7 case 并行，每 die 并行、8 线程，`--or-seed 0`），
结果在 `result-3/f2f-coroute-v3/detailed/`（原始大文件在 `/dev/shm/v3_detail_best/`）。

| case | W_r6 WL (um) | v3 WL (um) | dWL | W_r6 Via | v3 Via | dVia | W_r6 HBT | v3 HBT | dHBT | DRC | 状态 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|
| aes | 151,788 | 151,492 | -296 (-0.195%) | 122,275 | 122,075 | -200 (-0.164%) | 408 | 408 | 0 | 0 | PASSED |
| tinyRocket | 331,390 | 330,450 | -940 (-0.284%) | 202,725 | 202,290 | -435 (-0.215%) | 1,967 | 1,966 | -1 | 0 | PASSED |
| ethmac | 396,185 | 395,872 | -313 (-0.079%) | 209,978 | 209,450 | -528 (-0.251%) | 3,789 | 3,761 | -28 | 0 | PASSED |
| mor1kx | 1,331,246 | 1,329,523 | -1,723 (-0.129%) | 521,611 | 520,358 | -1,253 (-0.240%) | 4,671 | 4,674 | +3 | 0 | PASSED |
| jpegencode | 2,488,520 | 2,483,756 | -4,764 (-0.191%) | 1,386,756 | 1,384,721 | -2,035 (-0.147%) | 17,371 | 17,387 | +16 | 0 | PASSED |
| ariane | 3,085,145 | 3,081,438 | -3,707 (-0.120%) | 1,330,231 | 1,328,888 | -1,343 (-0.101%) | 15,757 | 15,774 | +17 | 0 | PASSED |
| bp | 4,407,791 | 4,410,457 | +2,666 (+0.060%) | 1,871,037 | 1,875,375 | +4,338 (+0.232%) | 17,212 | 17,237 | +25 | 0 | PASSED |
| **合计** | **12,192,065** | **12,182,988** | **-9,077 (-0.074%)** | **5,644,613** | **5,643,157** | **-1,456 (-0.026%)** | **61,175** | **61,207** | **+32 (+0.052%)** | **0** | **7/7 PASSED** |

- 所有 case：top/bottom DRC 0，joint connectivity 7/7 passed，geometry 7/7 passed。
- 详细布线 7-case wall：2026-12-27 09:50:17 → 15:15:34，约 **5h25m（19,517 s）**；各 case `detail_wall_seconds` 合计 56,344.4 s（约 15.65 h）。
- 相比 time3 W_r6：detailed WL **-0.074%**、detailed via **-0.026%**、HBT **+0.052%**；整体是正向但幅度很小，已在详细布线阶段收敛。
- 说明：详细布线按之前约定选择 10 轮中总体 RT 最短且校验通过的 R_r2；没有覆盖 time3 W_r6 的历史详细结果目录（仍在 `result-3/finaltry_time3_v4/detail_W_r6/`）。

### 30.4 与 `finaltry-time3` W_r6（62.657 s）主结果的对照结论

`finaltry-time3` 的 **W_r6**（B 阵列 10 轮总体布线最快轮，GR RT **62.657 s**，
`result-3/finaltry_time3_v4/W_r6/`）仍是综合效率与稳健性最好的主结果；完整 7/7 详细
验证在 `result-3/finaltry_time3_v4/detail_W_r6/`：

| 版本 | GR RT 7-case 合计 (s) | GR WL (um) | GR Via | GR HBT | Detailed WL (um) | Detailed Via | Detailed HBT | DRC | 验证 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---|
| `finaltry-time3` W_r6 | **62.657** | 11,648,719.4 | 3,830,503 | 61,175 | 12,192,065 | 5,644,613 | 61,175 | 0 | 7/7 PASSED |
| `f2f-coroute` v3（R_r2） | 84.070（同批三版本口径 86.50） | 11,388,470.1（-2.23%） | 3,645,005（-4.84%） | 61,207（+0.05%） | 12,182,988（-0.074%） | 5,643,157（-0.026%） | 61,207（+0.05%） | 0 | 7/7 PASSED |

- v3 的 GR WL/via/统一固定成本更低（-2.23% / -4.84% / -2.83%），但 GR RT 明显慢于
  W_r6；详细布线阶段差异收敛到 WL -0.074%、via -0.026%，HBT +0.05%，且两者均
  DRC 0、7/7 PASSED、joint/geometry passed。
- 因此综合结论：**主结果/性价比与稳健性选 `finaltry-time3` W_r6（62.657 s）；`f2f-coroute`
  v3 作为四阶段协同创新点完整、GR 质量略优但更慢的对照分支结果。**
- W_r6 的 10 轮数据与完整三阶段时间占比见 §24；`f2f-coroute` 10 轮与详细数据见 §30.1–30.3。

---

## 31. `realization-coroute`（2026-12-29 补录）：实现空间协同优化与并行严格补全

分支 `realization-coroute`，代码提交 `0e5d280`（`feat: 加入实现空间协同优化与并行严格补全`）。
本分支在 `f2f-coroute` 的四阶段框架上，重点增加实现空间优化器并压缩 Stage 4 严格补全时间。
实验配置与过程记录见 `docs/realization-coroute/README.md`。

### 31.1 算法改动与配置

- **Portal-Cut FLUTE-DP**：沿 HBT 边将三维路由树切成 die-local components，按
  `当前组件 WL − FLUTE 投影 WL` 选高潜力组件，再用 `buildPortalDAG + JdagSolver`
  联合决定平面实现、层与 via；同网组件组合提交，失败组按单组件收益恢复，每次提交
  均通过最新账本的连通、容量、HBT 与物理收益检查。
- **Realization-DP**：将实际 route 的 via/HBT 连通分量压缩成 realization DAG，
  保留 pin/via/HBT/拐弯/分支点，联合优化层、via 栈和 access；仅当 wire/via/HBT
  不回退且固定成本严格下降时提交；`RoutingGraph::physicalQuality()` 做轻量预筛。
- **Stage 4 严格补全并行化（R15）**：常驻线程池 `ReusableParallelFor` 按固定小批次
  并行执行 `computeMaze`；批内候选若因同批更早提交导致快照失效，延迟到下一轮基于
  新账本重算，最后对残余未布线网做串行严格补全。配置 `completion_threads=8`、
  `completion_batch=32`、`completion_passes=3`，严格容量/HBT 独占/物理成本验收条件不变。
- 修复 `normalizeRouteSlow()` 并查集未真正 union 的错误；新增多 access 精修与
  `tests/coroute/route_ops_test.cpp`；`saveBest()` 只在完整合法解物理目标严格改善时更新快照。
- 最终配置：`docs/realization-coroute/configs/R15_parallel_completion.json`；
  二进制：`build-gpu/route`（SHA-256 `df5c667cd6027fd13d7152a71cae4415f510cb3ed530e7757c37ee10495f7b70`）。
  改动前基线为 `R14_balanced_parallel.json`。

### 31.2 10 轮总体布线（fair-B 阵列，7 case 并行，每 case `-threads 1`）

所有 10 轮均为 7/7 `SUCCESS`、validator `PASSED`、0 unrouted、0 wire/via/HBT overflow：

| round | RT 合计 (s) | batch wall (s) | WL (µm) | Via | HBT | 状态 |
|---|---:|---:|---:|---:|---:|---|
| R1 | 96.447 | 62.95 | 11,357,481.87 | 3,632,092 | 61,327 | OK |
| **R2（最快）** | **92.293** | **57.61** | **11,359,306.72** | **3,631,762** | **61,263** | **OK** |
| R3 | 94.223 | 62.12 | 11,358,139.12 | 3,631,998 | 61,239 | OK |
| R4 | 94.117 | 61.17 | 11,358,697.72 | 3,631,193 | 61,288 | OK |
| R5 | 94.940 | 59.18 | 11,358,771.22 | 3,631,276 | 61,261 | OK |
| R6 | 94.051 | 56.66 | 11,360,417.62 | 3,631,114 | 61,244 | OK |
| R7 | 95.770 | 60.54 | 11,359,109.32 | 3,631,351 | 61,304 | OK |
| R8 | 98.000 | 65.16 | 11,359,203.82 | 3,632,932 | 61,321 | OK |
| R9 | 93.315 | 58.49 | 11,358,706.12 | 3,631,367 | 61,248 | OK |
| R10 | 93.000 | 60.47 | 11,358,918.22 | 3,631,963 | 61,278 | OK |

统计：

- RT 合计：最快 **92.293429 s（R2）**，中位数 **94.169692 s**，均值 94.615589 s，范围 92.293429–98.000410 s；
- 批次 wall：最快 **56.663768 s（R6）**，中位数 **60.506407 s**，均值 60.434427 s，范围 56.663768–65.155144 s；
- WL 中位数 **11,358,844.72 µm**（范围 11,357,481.87–11,360,417.62）；via 中位数 3,631,564.5；HBT 中位数 61,270.5；
- 相对 R14 基线 10 轮中位数（RT 110.303 s、批次 wall 66.355 s、WL 11,356,518.97 µm、via 3,630,595.5、HBT 61,246）：
  RT **−16.133 s（−14.6%）**，批次 wall **−5.849 s（−8.8%）**，WL **+0.020%**，via **+0.027%**，HBT **+0.04%**。
  质量有极小上浮，原因是批内冲突延迟到后续轮次后路由顺序变化；R14 质量点仍作为对照配置保留。

最快轮 R2 逐案例结果：

| case | RT (s) | WL (µm) | Via | HBT | validator |
|---|---:|---:|---:|---:|---|
| aes | 2.520 | 130,666.2 | 71,832 | 409 | PASSED |
| tinyRocket | 4.003 | 302,175.2 | 135,573 | 1,965 | PASSED |
| ethmac | 4.481 | 368,810.8 | 149,648 | 3,782 | PASSED |
| mor1kx | 8.894 | 1,251,206.6 | 343,883 | 4,667 | PASSED |
| jpegencode | 15.864 | 2,282,078.4 | 947,191 | 17,443 | PASSED |
| ariane | 20.079 | 2,874,963.0 | 879,898 | 15,802 | PASSED |
| bp | 36.453 | 4,149,406.5 | 1,103,737 | 17,195 | PASSED |
| **合计** | **92.293** | **11,359,306.7** | **3,631,762** | **61,263** | **7/7 PASSED** |

### 31.3 产物与验证状态

- GR 结果已保存到 `result-3/realization-coroute/GR/`：`GR_summary.xlsx`（10run_summary、
  case_stats、cases_by_round、algorithm_stage_savings、run_info）、`run_info.json`、
  `config.json`、`10run_summaries/summary_r1..r10.json`、`selected_R10/<case>/`。
- `selected_R10/` 保存第 10 轮完整 7-case GR 输出（第 10 轮 RT 合计 92.999548 s、批次
  wall 60.470658 s；10 轮驱动复用临时 work 目录，因此最快的 R2 完整 guide 未保留，
  `run_info.json` 同时记录分支最快轮 R2 的 92.293429 s）。复制后已重新通过 output
  validator 7/7 `PASSED`。
- 回归测试：`paper4_dp_equivalence` PASSED、`coroute_math_test` PASSED；
  `tests/coroute/route_ops_test.cpp` 单独编译运行 PASSED。
- 详细布线完整 7-case 结果见 §31.4。

### 31.4 完整 7-case 详细布线（基于 `GR/selected_R10`）

详细布线使用 OpenROAD/TritonRoute（`/home/wanghh/h3d/OpenROAD/detailroute-3dchange/bin/openroad`，
SHA-256 `5d70e3bb581451c436721b66017e51aaf5fcede96cc94f9c9671b0808ec043e7`），
参数 `--jobs 7 --threads 8 --or-seed 0 --geometry-tool /home/wanghh/h3d/OpenROAD/detailroute-3dchange`，
输入为 `result-3/realization-coroute/GR/selected_R10`（选中的第 10 轮完整 GR 输出，
其 GR RT 合计 92.999548 s；分支 10 轮最快 GR RT 为 R2 的 92.293429 s）。
批次运行时间：2026-12-29 21:12 → 2026-12-30 01:03，批次 wall **3 小时 51 分 09 秒（13,869 s）**；
各 case `detail_wall_seconds` 合计 45,458.5 s（12.63 h）。

| case | Detailed WL (µm) | Detailed Via | HBT | DRC | joint | geometry | provenance | 状态 |
|---|---:|---:|---:|---:|---|---|---|---|
| aes | 151,505 | 122,096 | 409 | 0 | passed | passed | PASSED | PASSED |
| tinyRocket | 329,241 | 201,424 | 1,965 | 0 | passed | passed | PASSED | PASSED |
| ethmac | 395,651 | 208,967 | 3,779 | 0 | passed | passed | PASSED | PASSED |
| mor1kx | 1,327,485 | 518,965 | 4,669 | 0 | passed | passed | PASSED | PASSED |
| jpegencode | 2,478,771 | 1,382,077 | 17,447 | 0 | passed | passed | PASSED | PASSED |
| ariane | 3,077,450 | 1,323,897 | 15,814 | 0 | passed | passed | PASSED | PASSED |
| bp | 4,402,255 | 1,862,395 | 17,195 | 0 | passed | passed | PASSED | PASSED |
| **合计** | **12,162,358** | **5,619,821** | **61,278** | **0** | **7/7 passed** | **7/7 passed** | **7/7 PASSED** | **7/7 PASSED** |

与已有完整 7-case 详细结果对比：

| 版本 | Detailed WL (µm) | Detailed Via | HBT | DRC | 详细验证 | 相对 W_r6 dWL | dVia | dHBT |
|---|---:|---:|---:|---:|---|---:|---:|---:|
| `finaltry-time3` W_r6 | 12,192,065 | 5,644,613 | 61,175 | 0 | 7/7 PASSED | — | — | — |
| `f2f-coroute` v3 R_r2 | 12,182,988 | 5,643,157 | 61,207 | 0 | 7/7 PASSED | -0.074% | -0.026% | +0.052% |
| `realization-coroute`（R10 GR） | **12,162,358** | **5,619,821** | 61,278 | 0 | 7/7 PASSED | **-0.244%** | **-0.439%** | +0.168% |

- 相对 `finaltry-time3` W_r6：detailed WL **−29,707 µm（−0.244%）**、via **−24,792（−0.439%）**、HBT **+103（+0.168%）**；
- 相对 `f2f-coroute` v3：detailed WL **−20,630 µm（−0.169%）**、via **−23,336（−0.414%）**、HBT **+71（+0.116%）**；
- 按固定成本 WL + via + 4×HBT：`realization-coroute` 为 **18,027,291**，比 W_r6 低 54,087（−0.299%），
  比 `f2f-coroute` 低 43,682（−0.242%）；
- 详细布线直接结果保存在 `result-3/realization-coroute/DR/<case>/`，汇总表为
  `result-3/realization-coroute/DR/DR_results.xlsx`（`DR_summary`/`totals`/`info` 三个 sheet，
  含 top/bottom 线长、via、HBT、GR 对比、DRC、joint/geometry/provenance、运行耗时）及
  `final_dr_summary.json`；详细布线 7/7 均 DRC 0、joint/geometry/provenance passed，
  临时中间结果未另行存档。

---

## 32. `timeopt-realization-coroute`（2026-12-30 补录）：运行时间压缩优化

分支 `timeopt-realization-coroute`（基于 `realization-coroute` @ `388767d`，优化改动位于该分支工作区）。
目标是在保持/改善 WL 与 via 的同时压缩总体布线时间；最终二进制 SHA-256
`72fc40972f7479c47402e948411f4a77c2091b8af8f78c754e0bf7897b706347`，
配置 `result-3/timeopt-realization-coroute/GR/config.json`（即 `docs/realization-coroute/configs/R16_timeopt.json`，
SHA-256 `afca23a321f466806509eeadb5c6932137f3ae34d9b3818d58ea694ed36736f2`）。

### 32.1 优化改动

- **Local pattern 并行化**：为 `PatternRoute` 的 FLUTE 调用增加互斥保护，按批次并行构造
  local-pattern 候选；主线程仍按顺序基于最新账本验证并提交，结果与串行路径一致。
- **Pattern polish 并行化**：常驻线程池并行生成 polish 候选，主线程串行检查并
  `replacePrepared` 提交；保留原物理 cost 严格改善条件。
- **Component FLUTE-DP 加速**：新增轻量 `flute_wl` 候选筛选（高 degree 保留精确 tree
  回退）；组件分解与筛选按块并行；并行准备候选并按批次提交/恢复；保留全部严格检查。
- **Realization-DP 加速**：改用常驻线程池并配置 8 线程，避免每批重复创建线程。
- **Stage 4 大网批调度**：当 large cross-die 网数量达到阈值（最终配置
  `completion_spread_large_min=256`）时，将其均匀分散到补全批次并优先于批内小网提交；
  最终配置 `completion_batch=64`、`completion_threads=8`、`completion_passes=3`。
  该调度显著降低 bp 的尾部 cleanup 与批内冲突重算，同时保持严格容量/HBT 验收。
- 保留并增加阶段/子阶段耗时统计字段，便于定位剩余瓶颈。

### 32.2 10 轮总体布线结果（fair-B 阵列，7 case 并行，每 case `-threads 1`）

10/10 轮全部成功，70/70 case validator `PASSED`，0 unrouted、0 overflow：

| round | RT 合计 (s) | batch wall (s) | WL (µm) | Via | HBT | 状态 |
|---|---:|---:|---:|---:|---:|---|
| R1 | 59.861 | 44.54 | 11,354,886.22 | 3,631,722 | 61,318 | OK |
| R2 | 58.739 | 44.49 | 11,356,062.22 | 3,631,861 | 61,305 | OK |
| R3 | 63.341 | 48.28 | 11,355,108.82 | 3,631,682 | 61,285 | OK |
| R4 | 61.153 | 44.57 | 11,355,373.42 | 3,631,571 | 61,278 | OK |
| R5 | 60.391 | 47.47 | 11,355,400.66 | 3,631,511 | 61,255 | OK |
| R6 | 60.583 | 45.25 | 11,355,407.02 | 3,631,571 | 61,279 | OK |
| R7 | 59.615 | 45.19 | 11,354,821.12 | 3,632,041 | 61,325 | OK |
| **R8（最快）** | **57.664** | **43.73** | **11,354,900.92** | **3,631,319** | **61,247** | **OK** |
| R9 | 58.609 | 44.30 | 11,354,392.72 | 3,631,905 | 61,335 | OK |
| R10 | 58.687 | 44.13 | 11,355,902.62 | 3,631,907 | 61,292 | OK |

统计：

- RT 合计：最快 **57.663896 s（R8）**，中位数 **59.737724 s**，均值 59.864218 s，范围 57.663896–63.340627 s；
- 批次 wall：最快 **43.731137 s（R8）**，中位数 **44.557831 s**，均值 45.197145 s，范围 43.731137–48.280605 s；
- WL 中位数 **11,355,241.12 µm**，via 中位数 3,631,702.0，HBT 中位数 61,288.5；
- 相对 §31 的 `realization-coroute` R15 中位数（RT 94.169692 s、批次 wall 60.506407 s、
  WL 11,358,844.72 µm、via 3,631,564.5、HBT 61,270.5）：
  RT **−34.432 s（−36.6%）**、批次 wall **−15.948 s（−26.4%）**、
  WL **−3,603.6 µm（−0.032%）**、via **+137.5（+0.004%）**、HBT **+18（+0.029%）**；
- 相对 §24 `finaltry-time3` W_r6（RT 62.657 s、WL 11,648,719.4、via 3,830,503、HBT 61,175）：
  RT 中位数 **−2.919 s（−4.7%）**，WL **−2.52%**，via **−5.19%**，HBT **+0.19%**。

逐案例 10 轮中位数：

| case | RT (s) | WL (µm) | Via | HBT |
|---|---:|---:|---:|---:|
| aes | 1.774 | 130,587.4 | 72,116 | 408 |
| tinyRocket | 2.979 | 302,238.2 | 135,754 | 1,971 |
| ethmac | 3.248 | 368,666.9 | 149,711 | 3,784 |
| mor1kx | 5.432 | 1,250,744.6 | 344,075 | 4,670 |
| jpegencode | 9.168 | 2,282,196.0 | 947,026 | 17,438 |
| ariane | 13.082 | 2,874,787.7 | 880,858 | 15,796 |
| bp | 23.577 | 4,145,813.4 | 1,102,122 | 17,223 |

### 32.3 产物与详细布线状态

- GR 结果保存在 `result-3/timeopt-realization-coroute/GR/`：`GR_summary.xlsx`
  （`10run_summary`、`case_stats`、`cases_by_round`、`algorithm_stage_savings`、
  `comparison_vs_R15`、`run_info`）、`run_info.json`、`config.json`、
  `10run_summaries/summary_r1..r10.json`、`selected_R10/<case>/`（第 10 轮完整 7-case
  GR 输出，复制后重新 validator 7/7 `PASSED`）。
- 10 轮驱动复用临时 work 目录，因此最快的 R8（57.664 s）完整 guide 未保留；保存的
  完整 GR 输出为 R10（RT 58.687 s，WL 11,355,902.62 µm / via 3,631,907 / HBT 61,292，
  为该 10 轮同配置/同二进制结果，与 R8 差异极小）。详细布线已基于保存的
  `GR/selected_R10` 完成，输出位于 `result-3/timeopt-realization-coroute/DR/`，
  完整结果见 §32.5。
- 回归测试：`paper4_dp_equivalence` PASSED、`coroute_math_test` PASSED。

### 32.4 时间下降的量化拆解（R15 R10 → R16 R10 同轮对照）

为避免只报总时间，下面用两分支各自第 10 轮完整输出（同 fair-B、同 7 case 并行、
每 case `-threads 1`）做分阶段对账。两轮均来自各自 10 轮驱动，R15 R10 总计
93.000 s，R16 R10 总计 58.687 s，相差 **−34.313 s（−36.9%）**：

| 阶段 | R15 R10 (s) | R16 R10 (s) | 变化 (s) | 主要原因 |
|---|---:|---:|---:|---|
| Pattern polish | 11.132 | 3.350 | **−7.783（−69.9%）** | polish 候选由 1 线程串行改为常驻线程池并行生成，主线程串行校验/替换 |
| Component FLUTE-DP | 13.174 | 4.655 | **−8.519（−64.7%）** | `flute_wl` 轻量筛选 + 高 degree 回退；组件分解/筛选按块并行；并行准备候选并按批提交 |
| Realization-DP | 11.212 | 4.387 | **−6.825（−60.9%）** | 每批新建线程改为常驻线程池，realization worker 从 4 提升到 8 |
| Stage 4 严格补全 | 30.179 | 25.314 | **−4.865（−16.1%）** | large cross-die 网均匀分散到补全批次（`completion_spread_large_min=256`、batch 64）；bp cleanup 由 8.78 s 降到 3.92 s（尝试次数 175→85），其余为批调度与冲突变化 |
| Stage 4 subtree/FST | 3.749 | 3.578 | −0.171 | 未改算法，仅运行波动 |
| Stage 2 | 1.867 | 1.844 | −0.023 | 未改算法 |
| Stage 3 | 0.853 | 0.972 | +0.119 | 路由顺序/计时波动 |
| Initial route（含 local pattern、初始化等） | 19.155 | 13.124 | **−6.031** | 其中 local pattern −5.559 s（`PatternRoute` FLUTE 加锁后按批并行构造候选、主线程顺序提交）、初始化 3.147→2.931 s（−0.216 s），其余为网排序/快照开销变化 |
| 其他/重叠开销 | — | — | 约 −0.215 | `saveBest`、价格更新、同步等 |

补充：

- Local pattern 的 −5.559 s 包含在 Initial route 行的 −6.031 s 中，不单独重复相加；
  stage1 预算计时 3.508→3.505 s 基本不变。

- Stage 4 严格补全内部：cleanup 合计 **10.953 → 6.731 s（−4.222 s）**，主要是 bp 的
  大网跨 die 尾部消除（8.78→3.92 s）；compute wall 12.441→12.202 s，commit wall
  1.618→1.717 s（变化很小）。说明这部分的收益来自**批调度减少冲突/避免尾部串行**，
  不是放宽容量或减少校验。
- R16 R10 的 component 内部：prep 1.583 s、parallel solve 0.419 s、commit 1.785 s，
  合计 4.655 s；realization 内部：compute 2.936 s、commit 0.614 s，合计 4.387 s。
  这些子计时字段为本次新增，R15 未拆分，故上表用总阶段时间对账。
- 10 轮中位数口径：RT 94.170→59.738 s（−34.432 s，−36.6%），批次 wall
  60.506→44.558 s（−26.4%）；WL 11,358,844.7→11,355,241.1 µm（−0.032%），
  via 3,631,564.5→3,631,702.0（+0.004%），HBT 61,270.5→61,288.5（+0.029%）。
  即时间下降来自并行化与调度优化，质量基本持平且 WL 略好，没有用降低质量换时间。

### 32.5 完整 7-case 详细布线结果

详细布线使用 OpenROAD/TritonRoute（`/home/wanghh/h3d/OpenROAD/detailroute-3dchange/bin/openroad`，
SHA-256 `5d70e3bb581451c436721b66017e51aaf5fcede96cc94f9c9671b0808ec043e7`），
参数 `--jobs 7 --threads 8 --or-seed 0 --geometry-tool /home/wanghh/h3d/OpenROAD/detailroute-3dchange`，
输入为 `result-3/timeopt-realization-coroute/GR/selected_R10`（GR RT 合计 58.687 s；
分支 10 轮最快 GR RT 为 R8 的 57.664 s）。批次运行时间约 **3 小时 27 分 27 秒（12,447 s）**；
各 case `detail_wall_seconds` 合计 43,762.6 s（12.16 h）。

| case | Detailed WL (µm) | Detailed Via | HBT | DRC | joint | geometry | provenance | 状态 |
|---|---:|---:|---:|---:|---|---|---|---|
| aes | 151,427 | 122,063 | 408 | 0 | passed | passed | PASSED | PASSED |
| tinyRocket | 329,163 | 201,354 | 1,971 | 0 | passed | passed | PASSED | PASSED |
| ethmac | 395,971 | 209,061 | 3,784 | 0 | passed | passed | PASSED | PASSED |
| mor1kx | 1,326,999 | 518,221 | 4,667 | 0 | passed | passed | PASSED | PASSED |
| jpegencode | 2,479,118 | 1,382,723 | 17,439 | 0 | passed | passed | PASSED | PASSED |
| ariane | 3,077,487 | 1,324,323 | 15,778 | 0 | passed | passed | PASSED | PASSED |
| bp | 4,399,134 | 1,858,867 | 17,245 | 0 | passed | passed | PASSED | PASSED |
| **合计** | **12,159,299** | **5,616,612** | **61,292** | **0** | **7/7 passed** | **7/7 passed** | **7/7 PASSED** | **7/7 PASSED** |

与已完整验证的分支详细结果对比：

| 版本 | Detailed WL (µm) | Detailed Via | HBT | DRC | 详细验证 | 相对 timeopt 的 dWL | dVia | dHBT |
|---|---:|---:|---:|---:|---|---:|---:|---:|
| `finaltry-time3` W_r6 | 12,192,065 | 5,644,613 | 61,175 | 0 | 7/7 PASSED | +0.269% | +0.496% | −0.191% |
| `f2f-coroute` v3 R_r2 | 12,182,988 | 5,643,157 | 61,207 | 0 | 7/7 PASSED | +0.194% | +0.470% | −0.139% |
| `realization-coroute`（R10 GR） | 12,162,358 | 5,619,821 | 61,278 | 0 | 7/7 PASSED | +0.025% | +0.057% | −0.023% |
| **`timeopt-realization-coroute`（R10 GR）** | **12,159,299** | **5,616,612** | 61,292 | 0 | **7/7 PASSED** | — | — | — |

- 当前分支详细 WL 为四者最低：比 `realization-coroute` 低 3,059 µm（−0.025%），
  比 `f2f-coroute` 低 23,689 µm（−0.194%），比 `finaltry-time3` 低 32,766 µm（−0.269%）；
- 详细 via 也为四者最低：比 `realization-coroute` 少 3,209（−0.057%），
  比 `f2f-coroute` 少 26,545（−0.470%），比 `finaltry-time3` 少 28,001（−0.496%）；
- HBT 比 `realization-coroute` 多 14（+0.023%），比 `f2f-coroute` 多 85（+0.139%），
  比 `finaltry-time3` 多 117（+0.191%）；
- 按固定成本 WL + via + 4×HBT：当前分支 **18,021,079**，比 `realization-coroute`
  低 0.035%，比 `f2f-coroute` 低 0.276%，比 `finaltry-time3` 低 0.334%；
- 详细布线批次 wall 约 3h27m，也短于 `realization-coroute`（3h51m）、
  `finaltry-time3`（4h33m）和 `f2f-coroute`（5h25m）。

产物：

- 汇总表：`result-3/timeopt-realization-coroute/DR/DR_results.xlsx`
  （`DR_summary` / `totals` / `info` 三个 sheet，含 top/bottom WL、via、HBT、GR 对比、
  DRC、joint/geometry/provenance、耗时）及 `final_dr_summary.json`；
- 详细布线直接结果：`result-3/timeopt-realization-coroute/DR/<case>/`；
- 7/7 均 top/bottom DRC 0、joint connectivity passed、geometry passed、provenance PASSED。

### 32.6 各阶段处理的线网占比（R16 R10 输出统计）

这里区分两个口径，避免把“最终归属”和“尝试处理”混在一起：

1. **最终路由归属（互斥，合计 100%）**：读取每个 case 的
   `routing_statistics.json` 中 `coroute_final_methods`（等价于 `net_methods.tsv`），
   按方法归入四个阶段：
   - Stage 1 初始布线：`local_pattern` + `joint_DP`
   - Stage 2 双森林 / HBT 变换：`coroute_dual_forest` + `coroute_die_borrow`
   - Stage 3 交换 / 联合分配：`coroute_joint_assignment`
   - Stage 4 补全 / polish / 子树 / component / realization：
     `sparse_maze` + `portal_cut_flute_dp` + `realization_layer_dp` +
     `flute_steiner_refine` + `coroute_incremental_reconnect` +
     `coroute_feedback_exchange` + `fallback_or_other`
2. **阶段实际处理量（可重复）**：读取 `coroute_stage2` / `coroute_stage3` /
   `coroute_stage4_completion_*` 等计数；同一个网可能被多个阶段尝试或替换。

**7 个 case 最终路由归属汇总（合计 749,239 个网）：**

| 阶段 | 最终保留方法 | 网数 | 占总网数 |
|---|---|---:|---:|
| Stage 1 初始布线 | `local_pattern` + `joint_DP` | 689,786 | **92.06%** |
| Stage 2 双森林 / HBT 变换 | `coroute_dual_forest` + `coroute_die_borrow` | 51 | **0.01%** |
| Stage 3 交换 / 联合分配 | `coroute_joint_assignment` | 23 | **0.00%**（0.003%） |
| Stage 4 补全 / 精修 | `sparse_maze` + `portal_cut_flute_dp` + `realization_layer_dp` + `flute_steiner_refine` 等 | 59,379 | **7.93%** |

逐案例最终归属占比：

| case | 总网数 | Stage 1 初始 | Stage 2 | Stage 3 | Stage 4 补全/精修 |
|---|---:|---:|---:|---:|---:|
| aes | 13,158 | 90.10% | 0.07% | 0.10% | 9.73% |
| tinyRocket | 26,084 | 88.48% | 0.05% | 0.02% | 11.46% |
| ethmac | 23,900 | 83.73% | 0.12% | 0.00% | 16.15% |
| mor1kx | 57,521 | 94.14% | 0.00% | 0.00% | 5.86% |
| jpegencode | 205,921 | 89.38% | 0.00% | 0.00% | 10.62% |
| ariane | 157,126 | 88.91% | 0.00% | 0.00% | 11.09% |
| bp | 265,529 | 96.76% | 0.00% | 0.00% | 3.24% |

补充说明：

- **Stage 1 的 92.06% 中，绝大多数来自单 die `local_pattern` 快速路径**，最终由
  `local_pattern` 保留的网占各 case 的 83%–97%；严格意义上的 Stage 1 联合
  Portal-DAG DP 因 `seed_seconds=0.5` 预算每 case 只处理 19–70 个尝试，最终归属
  `joint_DP` 的网每 case 仅 17–69 个（约 0.02%–0.29%）。
- **Stage 2 实际候选评估**：每 case 进入 `coroute_stage2.nets_considered` 的网仅
  7–48 个（aes 48、tinyRocket 32、ethmac 38、mor1kx 20、jpegencode 8、ariane 9、bp 7），
  最终保留为 `coroute_dual_forest`/`coroute_die_borrow` 的更少。
- **Stage 3 实际联合处理**：每个 case `joint_nets=30`，`nets_changed` 为 0–8 个
  （aes 8、ariane 3、tinyRocket 2、bp 2，其余 0）。
- **Stage 4 补全与精修**：补全尝试次数（含多轮重复尝试）每 case 约 637–16,965 次；
  最终保留的网占 3.24%–16.15%，主要包括缺少 local-pattern 快速路径的跨 die/大网，
  以及 polish、FST 子树、component FLUTE-DP 和 realization-DP 精修后的网。
- 数据来源：`result-3/timeopt-realization-coroute/GR/selected_R10/<case>/output/routing_statistics.json`
  的 `coroute_final_methods`、`total_nets`、`coroute_stage2`、`coroute_stage3` 和
  `coroute_stage4_completion_*` 字段（同一份 `selected_R10` 也用于 §32.5 的详细布线）。

### 32.7 Stage 1/全流程 DP 求解器与 `seed_seconds` 实验

为验证“区间 DP / 双向子集 DP 固定使用”与自适应联合选择的差异，以及 `seed_seconds`
预算对结果的影响，在 `timeopt-realization-coroute` 当前二进制与配置基础上做了单轮
强制 DP 实验（`dp_solver=interval` / `dp_solver=bs`），并补做了自适应 DP 的不同
`seed_seconds` 对照。所有实验均为 fair-B、7 case 并行、每 case `-threads 1`，7/7
`PASSED`、0 unrouted、0 overflow；除特别注明外均为单轮结果。

**强制单一 DP 求解器 × seed_seconds：**

| DP 求解器 | seed_seconds | RT 合计 (s) | 批次 wall (s) | GR WL (µm) | via | HBT | Stage1 实际耗时合计 (s) | Stage1 处理网数 | 验证 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---|
| 区间 DP | 0.5 | 64.167 | 51.186 | 11,357,093.4 | 3,632,300 | 61,359 | 3.51 | 202 | 7/7 PASSED |
| 区间 DP | 1.5 | 69.162 | 48.309 | 11,355,869.0 | 3,632,157 | 61,361 | 10.52 | 489 | 7/7 PASSED |
| 区间 DP | 3.0 | 76.376 | 47.032 | 11,357,040.9 | 3,632,224 | 61,327 | 21.02 | 846 | 7/7 PASSED |
| 区间 DP | 3.5 | 82.720 | 48.250 | 11,355,801.8 | 3,631,743 | 61,308 | 24.52 | 932 | 7/7 PASSED |
| 区间 DP | 5.0 | 90.517 | 49.537 | 11,356,606.2 | 3,632,045 | 61,334 | 35.03 | 1,184 | 7/7 PASSED |
| 双向子集 DP | 0.5 | 63.347 | 46.375 | 11,357,003.1 | 3,632,108 | 61,345 | 3.51 | 212 | 7/7 PASSED |
| 双向子集 DP | 1.5 | 67.142 | 48.783 | 11,355,766.2 | 3,631,716 | 61,324 | 10.51 | 541 | 7/7 PASSED |
| 双向子集 DP | 2.5 | 75.167 | 51.494 | 11,357,446.2 | 3,631,914 | 61,315 | 17.51 | 786 | 7/7 PASSED |
| 双向子集 DP | 3.0 | 80.172 | 51.278 | 11,356,459.2 | 3,631,294 | 61,308 | 21.03 | 880 | 7/7 PASSED |
| 双向子集 DP | 5.0 | 92.417 | 49.409 | 11,355,911.0 | 3,632,442 | 61,349 | 35.05 | 1,233 | 7/7 PASSED |

**自适应联合 DP 对照：**

| 配置 | seed_seconds | RT 合计 (s) | 批次 wall (s) | GR WL (µm) | via | HBT | Stage1 处理网数 | 验证 |
|---|---:|---:|---:|---:|---:|---:|---:|---|
| 自适应（R16 10 轮中位参考） | 0.5 | 59.738 | 44.558 | 11,355,241.1 | 3,631,702 | 61,288.5 | — | 70/70 PASSED |
| 自适应（单轮） | 1.5 | 68.631 | 46.962 | 11,356,389.9 | 3,631,643 | 61,287 | 833 | 7/7 PASSED |
| 自适应（单轮） | 2.0 | 72.167 | 49.634 | 11,356,986.3 | 3,631,628 | 61,271 | 1,040 | 7/7 PASSED |

主要观察：

- **Stage 1 预算对 RT 合计的影响近似为 `7 × seed_seconds`**：`seed_seconds` 0.5→5.0 时
  Stage1 实际耗时合计 3.51→35.03 s，RT 合计 63–64→90–92 s；但 7 个 case 并行执行，
  批次 wall 只在 46–51 s 间变化，没有同步增加 7 倍。`seed_seconds` 属于“每个 case
  的 Stage 1 搜索上限”，不是全局总预算。
- **两种单 DP 之间没有稳定的绝对胜负**：
  - seed=0.5：双向子集比区间快 0.82 s；
  - seed=1.5：双向子集快 2.02 s；
  - seed=3.0：区间快 3.80 s；
  - seed=5.0：区间快 1.90 s；
  - 差异都在 1–4 s（约 1%–5%）量级，且与单轮 2–3 s 波动同阶。分 case 也是混合：
    如 seed=3 时区间在 ariane/jpeg/bp 的后续 Stage 4 补全累计更快，而双向子集在
    同样 3 s Stage1 预算下处理网数更多（880 vs 846）且 WL/via/HBT 略低。
- **自适应联合 DP 在小预算（seed=0.5，10 轮中位 59.738 s）下明显优于强制单 DP
  单轮（63.3–64.2 s）**；seed=1.5 时三种方式集中在 67.1–69.2 s，差距 2 s 内；
  adaptive seed=2.0 在 Stage1 总预算 14.01 s 下处理了 1,040 个网，预算利用率高于
  同阶段单 DP 对照（区间 seed=3.5 为 24.52 s/932 网，双向子集 seed=2.5 为
  17.51 s/786 网）。
- 因此：**自适应联合选择仍有边际收益，但两种单 DP 都已可用；若为简化实现只保留
  一种，双向子集 DP 在多数 seed 下吞吐/质量略优，区间 DP 在部分大 case 的总时间
  更稳。** 该结论不影响当前 R16 默认 `dp_solver=adaptive` 的配置。

数据目录（每个目录下含 `config.json`、`summary.json/md/csv` 和逐 case 验证/统计）：

- 区间 DP：`result-3/timeopt-realization-coroute/GR/qvjiandp/`（根为 seed=3.5，
  `seed0.5/`、`seed1.5/`、`seed3/`、`seed5/` 分别保存对应 seed）；
- 双向子集 DP：`result-3/timeopt-realization-coroute/GR/zijidp/`（根为 seed=2.5，
  `seed0.5/`、`seed1.5/`、`seed3/`、`seed5/` 保存对应 seed）；
- 自适应联合 DP：`result-3/timeopt-realization-coroute/GR/lianhedp/`（根为 seed=1.5，
  `seed2/` 为 seed=2.0）。

### 32.8 与 zyx H3D 作者基线对齐口径后的耗时记录

此前 §32.2 的时间（R16 10 轮中位 `routing_total_seconds` 59.738 s）只统计 router
入口到最终合法提交，不包含输入导入、结果整理和 guide 输出；它与 zyx 作者批次的
`router_elapsed_seconds`（86.385 s）口径不同，不能直接对比。

**口径核对（来自 `/home/wanghh/h3d/h3d_zyx/install/results/`）：**

- `README.md`：`router_elapsed_seconds` 取各 case `run.log` 中 `Terminated.` 对应的
  内部计时；`wall_seconds` 是 `/usr/bin/time` 外部进程耗时（合计 90.76 s）。
- 以 aes 为例，`run.log` 计时从 `[0.000]` 开始，经过 LEF/DEF parsing
  （约 0.133 s）、全局布线/统计（约 0.867 s）、生成 route guides（约 1.013 s）、
  写 guide 输出（约 1.034 s）以及 top/bottom placed DEF 写出（约 1.198 s 到
  `Terminated.`）。
- 因此 zyx 的 `router_elapsed_seconds` = **输入解析/导入 + 初始化/HBT 构建 +
  全局布线 + 统计 + guide/DEF 写出**，不含进程启动/退出开销。

**当前分支对齐方法：**

- `routing_total_seconds` 只含“router 入口到最终合法提交”；
- 加上 `JDAG_PROFILE_IMPORT`（`src/main.cpp` 里 `MultiDieDesign` 构造期间的 LEF/DEF
  解析与设计导入）；
- 加上 `process_wall_seconds - routing_total_seconds`（结果整理/统计 + `writeSolution`
  的 guide/components/hbt assignment 输出写出）；
- 即 `对齐时间 = JDAG_PROFILE_IMPORT + process_wall_seconds`；与 zyx 一致采用内部
  router 计时口径，不加外部进程启动/退出。

以 R16 R10 为例（七 case 合计）：

| 项目 | 时间 (s) |
|---|---:|
| 输入导入/解析 `JDAG_PROFILE_IMPORT` | 18.571 |
| 纯总体布线 `routing_total_seconds` | 58.687 |
| 结果整理/统计 + guide 输出 | 15.530（其中 guide 输出约 13.705） |
| **对齐后合计** | **92.788** |

R16 10 轮同口径对齐结果（`import + process_wall`）：

| 轮次 | 纯布线 `routing_total_seconds` (s) | 输入导入 (s) | process_wall (s) | 对齐后合计 (s) |
|---|---:|---:|---:|---:|
| R1 | 59.861 | 18.729 | 75.829 | 94.558 |
| R2 | 58.739 | 18.794 | 74.688 | 93.482 |
| R3 | 63.341 | 18.788 | 80.621 | 99.409 |
| R4 | 61.153 | 18.908 | 77.484 | 96.392 |
| R5 | 60.391 | 19.047 | 77.262 | 96.309 |
| R6 | 60.583 | 18.946 | 76.285 | 95.232 |
| R7 | 59.615 | 19.069 | 75.697 | 94.766 |
| R8 | 57.664 | 18.355 | 73.431 | **91.786（最快）** |
| R9 | 58.609 | 18.535 | 74.442 | 92.977 |
| R10 | 58.687 | 18.571 | 74.217 | 92.788 |

- 对齐后 10 轮中位数：**94.662 s**；最快 91.786 s（R8），最慢 99.409 s（R3），
  均值约 94.770 s。
- zyx `router_elapsed_seconds` 合计：**86.385 s**（其外部 `wall_seconds` 合计 90.76 s）。
- 对比：对齐后当前分支中位比 zyx 多 **8.277 s（+9.6%）**；最快轮比 zyx 多 5.401 s
  （+6.3%）；R10 比 zyx 多 6.403 s（+7.4%）。
- 结论：**当前分支纯布线核心时间快于 zyx，但纳入输入导入与 guide/DEF 写出后，
  同口径总耗时仍比 zyx 慢约 6%–10%**；论文/对比中若引用 59.738 s，必须注明其
  不含 import 和 guide output，不能直接与 zyx 的 86.385 s 混比。

### 32.9 对齐口径后的全阶段时间占比（R16 R10，92.788 s）

以 §32.8 的对齐总时间 R16 R10 **92.788 s** 为分母（输入导入 + 纯布线核心 +
结果整理 + guide/DEF 输出）：

| 大项 | 时间 (s) | 占对齐后总时间 |
|---|---:|---:|
| 输入解析 / 设计导入（`JDAG_PROFILE_IMPORT`） | 18.571 | **20.01%** |
| 纯总体布线核心（`routing_total_seconds`） | 58.687 | **63.25%** |
| 结果整理 / 统计 | 1.825 | **1.97%** |
| guide / DEF 输出写出 | 13.705 | **14.77%** |
| **对齐后总计** | **92.788** | **100%** |

纯布线核心内部各阶段（最后一列是占纯布线核心的比例）：

| 阶段 | 时间 (s) | 占对齐总时间 | 占纯布线核心 |
|---|---:|---:|---:|
| **Stage 1 初始布线** | 13.124 | **14.14%** | 22.36% |
| ├ 初始化 | 2.931 | 3.16% | 4.99% |
| ├ local pattern 快速路径 | 4.176 | 4.50% | 7.12% |
| ├ Stage 1 联合 DP | 3.505 | 3.78% | 5.97% |
| └ 排序 / 快照等其他开销 | 2.512 | 2.71% | 4.28% |
| **Stage 2 双森林 / HBT 变换** | 1.844 | **1.99%** | 3.14% |
| **Stage 3 交换 / 联合分配** | 0.972 | **1.05%** | 1.66% |
| **Stage 4 补全 / 精修** | 41.284 | **44.49%** | 70.35% |
| ├ 严格补全（strict completion） | 25.314 | 27.28% | 43.13% |
| ├ pattern polish | 3.350 | 3.61% | 5.71% |
| ├ subtree / FST | 3.578 | 3.86% | 6.10% |
| ├ component FLUTE-DP | 4.655 | 5.02% | 7.93% |
| └ realization-DP | 4.387 | 4.73% | 7.48% |
| 其他未归入阶段开销 | 1.462 | 1.58% | 2.49% |
| **对齐后总计** | **92.788** | **100%** | — |

关键观察：

- 对齐 zyx 口径后，纯布线核心只占 **63.25%**；输入导入（20.01%）+ 结果整理（1.97%）
  + guide/DEF 输出（14.77%）合计占 **36.75%**，其中输入导入是单项最大开销。
- 纯布线内部仍以 Stage 4 为绝对大头（占核心 70.35%、占全时间 44.49%），
  其中严格补全单独占全时间 **27.28%**。
- Stage 1 占全时间 14.14%（local pattern 4.50% + 联合 DP 3.78% + 初始化 3.16%
  + 其余 2.71%）；Stage 2/3 合计仅占全时间约 3.04%。
- 若目标是端到端对齐 zyx 压缩时间，除继续优化 Stage 4 补全外，**输入导入和
  guide/DEF 输出也是两个显著目标**；只看纯布线 59.738 s 会低估端到端口径的
  非核心开销。
