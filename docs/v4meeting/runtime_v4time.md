# v4time：运行时间优化（Stage-1 预算与 Stage-3 加速探测）

## 0. 目标与基线

目标：把最终配置的 195.83 s 往下压（原论文/作者二进制 86.4 s）。
基线：`result-3/v4meeting/baseline/root_run2`（v4meeting 的最终配置，
代码 `95ff5bd`，单线程 `routing_total`）。

## 1. 有效：Stage-1 预算 5 s → 0.5 s（−10.4%）

Stage-1（FLUTE + joint DP）的预算来自 `seed_seconds`，B0 每个大案例
用 5 s，但只处理约 100 个网，对 detailed 的贡献已被证明只有 0.011%
（accelerated vs 10 s cap）。把 `seed_seconds` 统一改为 **0.5 s**
（v4time 分支，干净重建后重跑七案例）：

| 案例 | RT (s) | GR WL (µm) | GR vias | HBT |
| --- | ---: | ---: | ---: | ---: |
| aes | 2.51 | 132,883.8 | 73,075 | 408 |
| tinyRocket | 4.90 | 306,133.4 | 139,194 | 1,968 |
| ethmac | 5.40 | 373,181.6 | 153,218 | 3,824 |
| mor1kx | 16.55 | 1,269,281.3 | 351,936 | 4,707 |
| jpegencode | 30.23 | 2,372,785.6 | 993,544 | 17,446 |
| ariane | 41.05 | 2,913,201.9 | 909,500 | 15,826 |
| bp | 74.75 | 4,240,458.3 | 1,215,254 | 17,648 |
| **合计** | **175.39** | **11,607,858.7** | **4,835,721** | **61,827** |

与 B0 相比：RT **195.83 → 175.39 s（−10.4%）**；GR WL
11,607,573.1 → 11,607,858.7（**+0.0025%**）；各案例最大变化
ethmac +0.015%、ariane +0.014%、bp −0.002%；HBT 61,834 → 61,827；
vias 逐案例变化在 ±50 内。Stage-3 时间基本不变（bp 58.1 s、ariane
34.1 s），省下的是 Stage-1 的 4–4.5 s/大案例。

seed=0.1 反而更慢（ariane 41.16 s vs 0.5 s 的 39.53 s），因为 DP 少
播下的网回到迷宫；0.5 s 是甜点。`jdag_stage3_rounds=1` 无收益
（ariane 45.63 s、bp 84.20 s，持平或更慢）。

## 2. 负结果：并行 Stage-3、pin batch、步长、GPU

**并行 Stage-3（代码已有，`jdag_parallel_stage3`）。** 批内并行
`computeMaze`、批间串行提交 + HBT 冲突回退。实测：
- bp `-threads 16`、batch 256：RT 79.95 s（vs 81.14），WL 持平；
- ariane `-threads 8`、batch 256：**PARTIAL_ROUTE**（快照过期导致
  HBT 冲突，回退失败）；ethmac t8 7.15 s（比串行 6.45 慢）；
- batch 8：ethmac 也 PARTIAL_ROUTE。
结论：严格容量 + HBT 独占使快照批量语义不可靠，冲突回退吃掉并行收益；
当前实现不能用于最终配置。

**巨网 pin batch（`jdag_maze_pin_batch`）。** bp ≥128 脚用 K=4：
WL +0.39%、RT 89.70 s（更慢）；ariane ≥64 脚 K=8：WL +0.70%、
RT 41.58 s（−3.7 s，但不免费）。不作为全局改动。

**稀疏步长（`sparse_stride`）。** stride 8：ariane −1.5 s（−3.3%）、
jpeg −0.87 s、bp −0.36 s、mor −0.07 s、ethmac +0.16 s；WL 变化
≤0.01%。合计约 −3 s，质量中性，但不足以改变结论；stride 2 之前已测
（无质量收益、更慢）。

**Stage-3 rounds。** rounds=1 与 4 基本持平（ariane 45.63 vs 45.30，
bp 84.20 vs 81.14），不是成本来源。

**GPU 迷宫。** 之前 GAMER sweep 已在真实生产任务上测过：每趟 A* 只
扩展 4–49 个节点（CPU 0.25 ms/趟），GPU sweep 0.0008 s + 传输，反而
更慢；本次并行 Stage-3 的结果也说明瓶颈在批语义/冲突，不在单趟搜索的
算力。**GPU 用于逐趟迷宫搜索不成立；CPU 的网级并行方向对，但需要
重新设计事务/预留。**

## 3. 剩余时间在哪

Stage-3 仍是主体：bp 58.1 s（512+ 巨网 31.2 s、≤15 脚跨 die 网
15.2 s）、ariane 34.1 s（0–15 脚 13.4 s、64–127 脚 6.7 s）、
jpeg 24.2 s、mor 13.6 s。要把 175 s 再压到 ~130 s，需要 Stage-3 的
算法/实现重设计：
1. 并行 Stage-3 的可靠版本（批前预留 HBT 站点/按站点区域分区，避免
   快照冲突；线程池而非每批开销）；
2. 巨网构造（多点批量搜索，而不是逐脚 A*）；
3. 增量/热启动搜索。
这是天–周级工作，不保证；当前配置层面的收益已经拿到（−10.4%）。

## 4. 下一步

- 已用 seed=0.5 的 guide 启动详细验证
  （`result-3/v4time/detail_seed05`，7 案例，约 3.5 h）。
- 若 detailed WL/vias 与 B0（12,170,909 / 5,647,110）在噪声内，
  采用 seed_seconds=0.5 作为最终配置：**175.39 s + detailed**，
  相对 H3D 86.39 s 的 RT 比值从 2.27× 降到 **2.03×**。
- 若 detailed 变化超预期，保留 B0 的 195.83 s 版本。
