# finaltry-coopt r2 总体/详细布线结果记录

记录日期：2026-12-26

## 1. 运行对象与分支

- 工作分支：`finaltry-time3`（r2 代码提交在 `finaltry-coopt`，commit `40eef3b`）
- r2 全局布线输出：`result-3/finaltry_coopt/r2/`
- r2 详细布线输出：`result-3/finaltry_coopt/detail_r2/`
- 对照 W_r6 全局布线输出：`result-3/finaltry_time3_v4/W_r6/`
- 对照 W_r6 详细布线输出：`result-3/finaltry_time3_v4/detail_W_r6/`
- 详细布线工具：`/home/wanghh/h3d/OpenROAD/detailroute-3dchange/bin/openroad`
  （SHA256 `5d70e3bb581451c436721b66017e51aaf5fcede96cc94f9c9671b0808ec043e7`，与 W_r6 一致）
- 详细布线参数：`--jobs 7 --threads 8 --or-seed 0 --geometry-tool /home/wanghh/h3d/OpenROAD/detailroute-3dchange`
- 未修改 benchmark 输入；r2 与 W_r6 的 `dies`/`mapping`/`bonding`/`provenance` 输入字段一致。

## 2. 详细布线 7/7 对比：r2 vs W_r6

| case | W_r6 detailed WL (µm) | r2 detailed WL (µm) | dWL | W_r6 vias | r2 vias | dVias | W_r6 HBT | r2 HBT | dHBT | DRC | joint | geometry |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|---|
| aes | 151,788 | 151,616 | -0.113% | 122,275 | 122,087 | -0.154% | 408 | 397 | -2.696% | 0 | passed | passed |
| tinyRocket | 331,390 | 330,293 | -0.331% | 202,725 | 202,587 | -0.068% | 1,967 | 1,969 | +0.102% | 0 | passed | passed |
| ethmac | 396,185 | 396,089 | -0.024% | 209,978 | 210,921 | +0.449% | 3,789 | 3,820 | +0.818% | 0 | passed | passed |
| mor1kx | 1,331,246 | 1,322,014 | -0.693% | 521,611 | 524,700 | +0.592% | 4,671 | 5,086 | +8.885% | 0 | passed | passed |
| jpegencode | 2,488,520 | 2,477,612 | -0.438% | 1,386,756 | 1,389,397 | +0.190% | 17,371 | 17,457 | +0.495% | 0 | passed | passed |
| ariane | 3,085,145 | 3,075,499 | -0.313% | 1,330,231 | 1,331,956 | +0.130% | 15,757 | 15,892 | +0.857% | 0 | passed | passed |
| bp | 4,407,791 | 4,390,079 | -0.402% | 1,871,037 | 1,896,731 | +1.373% | 17,212 | 18,380 | +6.786% | 0 | passed | passed |
| **合计** | **12,192,065** | **12,143,202** | **-0.401%** | **5,644,613** | **5,678,379** | **+0.598%** | **61,175** | **63,001** | **+2.985%** | **0** | **7/7 passed** | **7/7 passed** |

验证结果：

- 7/7 `SUCCESS`，top/bottom DRC 均为 0，joint connectivity 7/7 passed，geometry 7/7 passed。
- guide provenance：`top.guide`/`bottom.guide`/`components.jsonl`/`hbt_assignment.tsv` 的 SHA256 均与 r2 输出一致。
- 标准校验文件：`result-3/finaltry_coopt/detail_r2/final_provenance_check.json`，status `PASSED`，errors `[]`。
- 标准汇总文件：`result-3/finaltry_coopt/detail_r2/summary.md`、`summary.csv`、`validation_report.json`。
- r2 与 W_r6 详细布线对比表：`result-3/finaltry_coopt/detail_r2/summary_r2_vs_Wr6.md`。
- `ariane` 最终完成，detailed wall 约 4.38 h，DRC 0、joint passed、geometry passed。

## 3. 全局布线（GR-only）7/7 对比

| case | W_r6 GR WL (µm) | r2 GR WL (µm) | dWL | W_r6 vias | r2 vias | W_r6 HBT | r2 HBT | W_r6 GR RT (s) | r2 GR RT (s) |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| aes | 132,953.1 | 132,224.4 | -0.548% | 73,050 | 76,763 | 408 | 397 | 1.310 | 1.097 |
| tinyRocket | 309,878.6 | 309,976.7 | +0.032% | 139,157 | 142,589 | 1,967 | 1,969 | 2.380 | 1.704 |
| ethmac | 377,677.7 | 377,614.7 | -0.017% | 152,921 | 157,816 | 3,789 | 3,820 | 2.460 | 1.943 |
| mor1kx | 1,270,782.8 | 1,259,761.2 | -0.867% | 351,565 | 372,241 | 4,671 | 5,086 | 5.864 | 4.583 |
| jpegencode | 2,381,036.5 | 2,364,790.6 | -0.682% | 992,937 | 1,017,080 | 17,371 | 17,457 | 12.129 | 11.521 |
| ariane | 2,922,601.5 | 2,914,506.0 | -0.277% | 908,771 | 940,193 | 15,757 | 15,892 | 14.487 | 20.315 |
| bp | 4,253,789.1 | 4,172,000.0 | -1.923% | 1,212,102 | 1,212,129 | 17,212 | 18,380 | 24.028 | 26.088 |
| **合计** | **11,648,719.4** | **11,530,873.7** | **-1.012%** | **3,830,503** | **3,918,811** | **61,175** | **63,001** | **62.657** | **67.251** |

GR 结果：7/7 SUCCESS，0 unrouted，0 wire/via capacity overflow，0 HBT violation/conflict，0 used mirror mismatch。

## 4. 结论与版本判断

- **只看 detailed 线长**：r2 略好，7/7 合计 **-0.401%**（-48,863 µm）。
- **看 detailed vias**：r2 略差，**+0.598%**。
- **看 HBT**：r2 明显更差，**+2.985%**，主要来自 mor1kx（+8.885%）和 bp（+6.786%）。
- **DRC / joint / geometry / provenance**：两边 7/7 通过，打平。
- **detailed wall 合计**：约 14.06 h vs 14.09 h，基本持平。
- **GR 总时间**：62.657 s → 67.251 s，r2 慢 **+7.3%**。
- 按 manifest 权重（WL + via + 4×HBT）的 7/7 详细结果总成本几乎打平（r2 约 -0.04%）；按 detailed WL + HBT 的综合指标看，HBT 增长远大于线长下降，r2 综合反而不如 W_r6。
- **最终判断：W_r6 是更均衡、更稳的版本，建议继续作为主结果；r2 仅作为“detailed 线长单项略好但 HBT/via/GR 时间变差”的局部尝试/负结果边界记录，不替换主结果。**

## 5. 说明

- `result-3/` 被 `.gitignore` 忽略，上述结果目录不纳入 git；源码提交在 `finaltry-coopt` 分支的 `40eef3b`。
- 所有数字均来自实际运行输出；未编造数据、未放松容量/合法性约束。
