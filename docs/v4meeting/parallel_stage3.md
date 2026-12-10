# v4time-par：空间不相交批的并行 Stage-3（原型）

## 1. 问题

Stage-3 严格容量迷宫是串行主体（B0 空闲 profile：Stage-3 141.5 s，
其中 maze 105.4 s）。原有的 `jdag_parallel_stage3` 让一批网在同一份
ledger 快照上并行搜索，提交时按网序串行检查：

- 批内两个网选中同一个 HBT 站点（容量 1、独占）时，后提交者
  `available()` 失败，只能退回串行 `mazeAttempt()` 重跑；
- 重跑吃掉并行收益，预算紧时甚至留下 unrouted（之前 ariane t8
  batch 256 出现 PARTIAL_ROUTE）。

## 2. 设计：空间不相交批

新增两个配置（`v4time-par`，默认关闭，不影响现有配置）：

- `jdag_parallel_stage3_spatial`：批选择时要求批内各网的
  “引脚 bbox + margin”两两不相交；
- `jdag_parallel_stage3_margin`：bbox 外扩量，单位 DBU，默认 4000
  （DEF 单位 2000/µm，即 2 µm）。

选择规则：每批从待处理网中按原顺序取第一个受压网，然后继续向后
扫描，跳过 bbox 与已选网相交的网，直到批满（`jdag_stage3_batch`，
默认 = 线程数）。bbox 不相交的网共享走线/HBT 站点的概率很低，因此
提交阶段基本不再触发串行回退。串行回退仍保留，合法性语义不变。

新增统计 `stage3_batch_conflicts`：批内 `available()` 失败、触发
串行重跑的次数。

巨网的 bbox 覆盖大半个 die，通常无法进入任何批，仍按单网串行处理；
这是该方案的上限，也是后续巨网算法工作的目标。

## 3. 已有验证（功能正确性，非计时）

机器当时正被 7-case 详细验证占满，只用于正确性检查：

| case | 配置 | status | unrouted | overflow | batch conflicts | GR WL 差 |
| --- | --- | --- | ---: | ---: | ---: | --- |
| aes | threads 8，stage3 30 s | SUCCESS | 0 | 0 | 0 | −16.8 µm（−0.013%） |
| ethmac | threads 8，stage3 60 s | SUCCESS | 0 | 0 | 7 / 23,868（0.03%） | +75.6 µm（+0.02%） |

两案例 HBT 数与串行一致（408 / 3,824），guide 有差异属于并行批下
同质量噪声。aes 在原始 3 s Stage-3 预算、负载下会撞预算留下 128 个
unrouted；这是负载截断，串行版在同等负载下也会被截断。

## 4. 待做

- 等详细验证结束、机器空闲后，用 `result-3/v4time/root_par8/`
  的 7 份 manifest 跑 `-threads 8` 的 A/B，记录：
  - 各 case `routing_total_seconds`、`stage3_batch_conflicts`、
    unrouted/overflow；
  - 与串行 `root_stage3_clean`（164.406 s）对比；
  - 若加速成立且质量在噪声内，再跑配套详细验证。
- 根据冲突率调整 margin / batch（当前 4000 DBU、batch=8）。
- 巨网（bp 512+ 约 31 s）仍是串行；若并行化收益到顶，再评估
  FLUTE 引导的巨网多终端路由。

数据：`result-3/v4time/par_test/`（单案例原型）、
`result-3/v4time/root_par8/`（7 案例 manifest）。
