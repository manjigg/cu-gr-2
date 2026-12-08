# v4trysoon: GPU 选点、快速模式 + 惰性播种、通孔 Pareto

分支 `v4trysoon` 从 `v4try`（95ff5bd）创建，接续上文所有分支的工作：保留
质量模式（惰性播种 + extendPath）与快速 multiportal 模式，新增 **GPU 最近
引脚选点**，并针对线长 / 通孔 / 时间做了成组对照实验。所有数字均为实测，
未验证的组合明确标注。

## 1. GPU 最近引脚选点（新增，可选编译）

### 1.1 动机与原理

bp 分段计时显示，质量模式在惰性播种之后，最大剩余项是每 pass 的
**最近引脚 R-tree 扫描**（45.2 s / 142k pass ≈ 318 µs/pass）。该扫描对每个
未连引脚求欧氏最近树点的 L1 + 层代价，只用于挑选下一个生长引脚；迷宫搜索
本身不变。

新增 `GpuSelect`（`src/native/GpuSelect.{h,cu}`）：一个 CUDA block 对应一个
引脚，256 线程并行扫描全部树点，规约出欧氏最近树点索引（平局取最小索引），
CPU 只收到 n 个索引并沿用原来的 double 代价公式。树点增量上传（每个 pass
只传新增路径点），引脚每 pass 上传活跃集合。

构建是**可选的**：`cmake src -B build-gpu -DCMAKE_BUILD_TYPE=Release
-DCUGR_GPU_SELECT=ON`，默认 OFF 时 `route` 仍是原来的静态 CPU 二进制。
运行期再受 `jdag_maze_gpu_select`（默认 false）与
`jdag_maze_gpu_select_min_pins`（默认 128）门控；任何 CUDA 失败自动回退
CPU 路径。

### 1.2 独立基准（A800, sm_80）

| 规模 n 引脚 × m 树点 | GPU 每 pass | 与 CPU 暴力参考不一致 |
| --- | ---: | ---: |
| 450 × 2,400（bp 平均） | **31.1 µs** | 0 |
| 900 × 6,000（巨网后期） | 72.6 µs | 0 |
| 100 × 20,000（树大引脚少） | 130.4 µs | 0 |

对照：生产 CPU 扫描 318 µs/pass。基准源码
`experiments/gpu_maze_probe/gpu_select_bench.cu`。

### 1.3 bp 结果

| bp | CPU 质量（惰性） | GPU，≥128 pin | GPU，≥512 pin |
| --- | ---: | ---: | ---: |
| router | 125.76 s | 91.17 s | 92.91 s |
| select | 45.21 s | **6.71 s** | 10.82 s |
| maze | 84.35 s | 46.88 s | 51.04 s |
| GR WL (um) | 4,239,105.9 | 4,241,581.8 (+0.058%) | 4,240,475.1 (+0.032%) |
| HBT | 17,717 | 17,634 | 17,648 |
| 状态 | SUCCESS | SUCCESS | SUCCESS |

≥512 门槛的 WL 更接近 CPU 质量模式（差值来自欧氏最近点的平局选择与 Stage 1
截止点），时间只多 1.7 s，因此确定采用 512 作为质量模式的门槛。

### 1.4 七案例 GPU 质量模式（gate 512）

| Benchmark | CPU 质量 (s) | GPU 质量 (s) | Δ | GR WL (um) | ΔWL vs CPU | HBT |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| aes | 4.09 | 4.21 | +2.9% | 132,881.7 | −0.0095% | 408 |
| tinyRocket | 8.25 | 8.07 | −2.2% | 306,139.7 | 0 | 1,968 |
| ethmac | 8.01 | 8.23 | +2.7% | 373,127.0 | 0 | 3,824 |
| mor1kx | 24.83 | 26.07 | +5.0% | 1,269,266.6 | +0.0005% | 4,707 |
| jpegencode | 39.66 | 40.74 | +2.7% | 2,372,796.2 | 0 | 17,444 |
| ariane | 52.00 | 52.92 | +1.8% | 2,912,748.3 | +0.0040% | 15,835 |
| bp | 125.76 | **93.20** | **−25.9%** | 4,240,475.1 | +0.0323% | 17,648 |
| **总** | **262.59** | **233.43** | **−11.1%** | **11,607,434.6** | **+0.0127%** | **61,834** |

全部 SUCCESS、0 unrouted、0 overflow。小案例的 +2-5% 是惰性播种的 shell
固定开销在中等网上的表现（见 §2.3 的门槛建议），绝对量 <1.5 s。

### 1.5 详细布线验证（已完成，7/7 PASSED）

`result-3/paper4detail/gpu_quality512`（4 案例并行、每 die 8 线程）：

| Benchmark | detailed WL (um) | 已验证 CPU 质量 | Δ | detailed vias | HBT | DRC | joint |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| aes | 151,585 | 151,829 | −0.161% | 122,313 | 408 | 0 | passed |
| tinyRocket | 327,956 | 327,956 | 0 | 202,377 | 1,968 | 0 | passed |
| ethmac | 393,201 | 393,201 | 0 | 210,286 | 3,824 | 0 | passed |
| mor1kx | 1,331,460 | 1,331,476 | −0.001% | 521,325 | 4,707 | 0 | passed |
| jpegencode | 2,486,348 | 2,485,887 | +0.019% | 1,387,222 | 17,444 | 0 | passed |
| ariane | 3,080,748 | 3,080,517 | +0.008% | 1,331,221 | 15,835 | 0 | passed |
| bp | 4,399,840 | 4,398,455 | +0.032% | 1,871,382 | 17,648 | 0 | passed |
| **总计** | **12,171,138** | **12,169,321** | **+0.0149%** | **5,646,126** | **61,834** | **0** | **7/7** |

`verify_final_provenance.py`：**PASSED、0 errors**（七案例 detail_passed，
guide/components/assignment/manifest 哈希全部匹配）。相对 H3D：

| | WL ratio | vias ratio | HBT ratio | RT ratio | Q_norm |
| --- | ---: | ---: | ---: | ---: | ---: |
| **GPU 质量模式** | **0.9713** | **0.9588** | **0.7900** | **2.308** | **0.8806** |

六案例（剔除 H3D ariane 详细失败）：WL 0.969、vias 0.959、HBT 0.786、
RT 2.333、Q 0.877。

## 2. 快速 multiportal 模式的时间优化

### 2.1 惰性播种接到快速模式（exact）

快速模式用 multiportal 处理巨网，残余 Stage 3 仍走迷宫。加上惰性播种后
bp：**92.71 → 83.64 s（−9.8%）**，GR WL 4,481,459.08 与 HBT 8,209 与
验证过的快速模式**完全一致**。递归回填/校验逻辑不变。

六小案例（惰性开）没有收益：aes 3.99 vs 3.53、ethmac 8.64 vs 7.82、
jpeg 41.48 vs 38.84、ariane 47.97 vs 44.61（部分为 6 进程并行的测量偏差，
部分是小树上的 shell 开销）；七案例合计 219.88 s vs 221.2 s，收益集中在 bp。

注意：快速模式的详细验证是在未开惰性的 guide 上做的。bp 的 top.guide 与
旧快速模式不同（bottom.guide 相同），因此"快速+惰性"若要作为正式候选，
需要重新跑详细验证；本文只把它作为时间实验记录。

### 2.2 GPU 接到快速模式（无收益）

bp 快速 + 惰性 + GPU（gate512）：84.01 s（vs 83.64），WL +0.025%，
HBT 8,178。残余 Stage 3 的 select 只剩 11 s，GPU 把 select 压到 2.6 s
但搜索波动抵消，因此快速模式不再叠加 GPU。

### 2.3 multiportal 只用于 ≥512 pin（WL 折中）

| bp | multiportal ≥128（默认快速） | multiportal ≥512 + 迷宫 |
| --- | ---: | ---: |
| router | 83.64 s（+惰性） | 87.88 s（+惰性） |
| GR WL (um) | 4,481,459.1 | **4,468,155.6（−0.30%）** |
| HBT | 8,209 | 8,723（+6.3%） |
| 状态 | SUCCESS | SUCCESS |

用 +4.2 s 换回 0.30% WL，但 HBT 增加、Q 略变差；作为 WL 优先的快速变体记录。

## 3. 通孔 / HBT 的权重 Pareto（GR，惰性播种）

只改全局 `weights.via`（不是按案例调参），三个案例的测量：

| Benchmark | via 权重 | GR WL (um) | ΔWL | GR vias | Δvias | HBT | ΔHBT |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| bp | 1.0（候选） | 4,239,105.9 | 0 | 1,215,920 | 0 | 17,717 | 0 |
| bp | 1.5 | 4,263,619.2 | +0.578% | 1,192,963 | −1.89% | 15,742 | −11.15% |
| bp | 2.0 | 4,291,750.8 | +1.238% | 1,182,055 | −2.79% | 14,038 | −20.76% |
| mor1kx | 1.0 | 1,269,260.3 | 0 | 351,931 | 0 | 4,707 | 0 |
| mor1kx | 1.5 | 1,277,679.2 | +0.663% | 346,874 | −1.44% | 4,328 | −8.05% |
| mor1kx | 2.0 | 1,283,939.3 | +1.157% | 345,919 | −1.71% | 4,068 | −13.58% |
| ethmac | 1.0 | 373,127.0 | 0 | 153,221 | 0 | 3,824 | 0 |
| ethmac | 1.5 | 374,903.6 | +0.476% | 151,404 | −1.19% | 3,748 | −1.99% |
| ethmac | 2.0 | 375,999.8 | +0.770% | 151,240 | −1.29% | 3,696 | −3.35% |

GR 孔数降幅在 ~2% 饱和，而 HBT 降幅大得多（HBT 落点本身要过孔）。detailed
孔数是否同比例下降需要详细验证；未验证前不把 via 权重改动引入候选。
Q 视角：via 1.5/2.0 明显改善 HBT 比值，但 detailed WL 变差，属于交换点。

## 4. 双 die 性质与线长前沿（这批实验的结论）

* 联合 DP / multiportal 已经把 bond 平面利用起来：混合 cell 选 portal、
  HBT 站点与 die 侧走线联合优化。
* 测过的 WL 杠杆与余量：网序 `hpwl` −0.051%；HBT 局部重分配 ~0；portal
  width 64/128 饱和；MST 拓扑 −5~11%（负）；multiportal 分解在 bp 有
  ~+5% 的 WL 底线；guide spare-aware 1 gcell 已在候选里，2 gcell 饱和。
* 因此在本 formulation 下，GR WL 再降 0.5% 以上的杠杆已经用尽；detailed
  WL 比 GR 高约 4.9%，这是 detailed 路由器从 guide 到 track 的 detour，
  要显著下降需要 detailed-aware 的全局目标（换 formulation），不是调参。
* 这批实验里真正同时改善"时间 + 质量"的是 GPU 选点：时间 −11.1%、
  WL +0.0127%、HBT −0.12%。

## 5. 产物

| 内容 | 路径 |
| --- | --- |
| GPU 构建 | `build-gpu/route`（`-DCUGR_GPU_SELECT=ON`） |
| GPU 选点源码 | `src/native/GpuSelect.h`、`src/native/GpuSelect.cu` |
| GPU 独立基准 | `experiments/gpu_maze_probe/gpu_select_bench.cu` |
| GPU 质量模式 GR | `result-3/paper4soon/gpu_quality512/<case>/` |
| GPU 质量模式详细 | `result-3/paper4detail/gpu_quality512`（进行中） |
| 快速 + 惰性 | `result-3/paper4soon/fast_lazy/<case>/`、`bp_fast_lazy` |
| fast+惰性+mp512 | `result-3/paper4soon/bp_fast_lazy_mp512` |
| via 权重扫描 | `result-3/paper4soon/*_via15`、`*_via2` |
| 实验 manifest | `result-3/paper4soon/manifests/` |

复现：`cmake src -B build-gpu -DCMAKE_BUILD_TYPE=Release -DCUGR_GPU_SELECT=ON
&& cmake --build build-gpu --target route -j 32`，然后
`python3 scripts/paper4/run_from_manifest.py build-gpu/route
result-3/paper4soon/manifests/bp_gpu512.json <out> --workdir run-paper4`。

**状态.** GPU 质量模式的七案例详细验证已完成（7/7 PASSED、provenance
PASSED），detailed WL 12,171,138（+0.0149%）、Q_norm 0.8806。guide 8 线程
加速配置的 guide 与验证配置在部分案例上因 Stage 1 墙钟截止点不同而略有
差异（WL 合计差 +0.0002%）；若作为正式候选需重跑详细验证。`v4trysoon`
上的 GPU 集成、guide 并行与 CMake 选项尚未提交。

## 6. guide 输出并行化与 <200 s 路径

七案例的 guide 输出阶段合计 46.9 s（bp 17.3 s），是 GPU 选点之后最大的
固定开销。guide 生成按网独立（`componentGuides` + spare-aware 扩展 + JSON
构造），因此把 `GuideOutput` 改成按块并行、按网序写回：

* `guide_output_threads`（默认 1，保持原行为）。worker 线程只填每网的结果
  字符串，主线程按网 id 顺序写文件，跨网累加统计；
* 确定性验证：ethmac 用 `seed_seconds≈0` 强制 Stage 1 不播种（
  `SEARCH_LIMIT, processed=0`，只跑确定性 Stage 3），t1 与 t8 的
  top.guide、bottom.guide、components.jsonl、hbt_assignment.tsv、
  route_edges.tsv **五个文件逐字节一致**；
* guide 阶段实测：ethmac 1.86 → 0.76 s；bp 17.9 → 8.6 s（8 线程，
  在详细验证占 64 线程时）；七案例 46.9 → 21.4-22.8 s；
* 注意：总时间的绝对值在详细验证占核时被抬高（路由阶段 +7-10%），
  不能用这几次跑的总和直接对比。用旧光载总时间替换 guide 阶段得到
  **投影总时间 ≈ 233.4 − 46.9 + 21 ≈ 207 s**；精确值需要机器空闲后重测。

要到 200 s 以内，剩余杠杆与风险：

| 杠杆 | 预计节省 | 风险 |
| --- | ---: | --- |
| guide 输出并行（已实现、已验证） | ~25 s | 无（输出逐字节不变） |
| `enable_route_edges_log=false` | ~5-8 s | 产物缺审计日志；provenance 不需要它 |
| Stage 1 预算 10 s → 5 s（bp/ariane/jpeg） | ~15 s | 需在空闲机器上做 WL A/B；截止点是墙钟 |
| Stage 3 搜索 | 0 | 已是 A* 最优代价，GPU 不帮 |

因此质量模式在"GPU 选点 + guide 8 线程"下预计到 **~207 s**；叠加关闭
route_edges 日志约 **~200 s**；要稳定低于 200 s 还需 Stage-1 预算下探，
后两者都必须在机器空闲时重新测量，并对新的 guide 集合重新做详细验证
（Stage 1 的墙钟截止点本身就会让两次运行的路由略有差异）。

### 6.1 同条件 A/B（2026-12-08 凌晨，共享机器）

* **guide 输出串行 vs 8 线程**（完全相同 manifest，背靠背跑）：
  guide 阶段 47.82 → 20.51 s（−27.3 s，2.33×），五个输出文件在确定性配置下
  逐字节一致。端到端七案例合计 236.64 vs 235.94 s（−0.69 s）：guide 的
  27 s 收益被两次跑之间共享机器的负载漂移抵消（t8 批次的路由阶段恰好更慢）。
  因此 guide 并行的收益按**阶段时间**认定，端到端绝对值需要在稳定负载下重测。
* **Stage 1 预算 10 s vs 5 s**（同条件，GPU + guide 8 线程）：

| case | 10 s 总时间 | 5 s 总时间 | Δ | 10 s GR WL | 5 s GR WL | ΔWL | HBT |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| bp | 86.52 | 78.60 | **−7.92 s** | 4,240,475.12 | 4,240,449.92 | −0.0006% | 17,648→17,647 |
| ariane | 51.48 | 47.60 | **−3.88 s** | 2,912,735.70 | 2,912,834.40 | +0.0034% | 同 |
| jpegencode | 41.87 | 45.54 | +3.67 s | 2,372,796.15 | 2,372,800.35 | +0.0002% | 同 |

  三个大案例统一砍到 5 s，净节省约 **8 s**，WL 变化 ≤0.004%；但 jpeg 反而
  变慢 3.7 s（Stage 3 需要补更多网），说明预算与设计相关，统一减半不是
  处处有利。按阶段证据，质量模式在"GPU + guide 8 线程 + seed 5 s（大案例）"
  下的干净总时间预计为 **~199 s**；再关闭 route_edges 日志约 **~192 s**。
  这些是 GR 层面的投影/同条件增量，正式低于 200 s 的候选仍需在稳定负载下
  重测并对新的 guide 集合重新做详细验证。

### 6.2 加速配置的端到端实测（2026-12-08 早晨）

配置：GPU 选点（gate 512）+ 惰性播种 + guide 输出 8 线程 + Stage 1 预算
统一减半（aes 1 / tiny 1.75 / ethmac 1.5 / mor 4.5 / jpeg 5 / ariane 5 /
bp 5 s）。当前共享机器负载约 11/128。

| 配置 | 七案例总时间 | guide 阶段 | GR WL vs 已验证 GPU 配置 | HBT |
| --- | ---: | ---: | ---: | ---: |
| GPU + lazy（已验证） | 233.4 s（光载） | 46.9 s | 0 | 61,834 |
| **+ guide 8 线程 + seed 减半** | **206.33 s** | 20.2 s | **+0.001%** | 61,834 |
| + 关闭 route_edges 日志 | 209.06 s | 15.8 s | +0.001% | 61,834 |

第二行是这套加速配置的实测总时间（bp 84.4 s、ariane 46.6 s、jpeg 37.7 s）；
第三行的 guide 阶段再降到 15.8 s，但那一批跑的路由阶段恰好慢了几秒，总时间
受共享机器 ±3–5 s 噪声影响，不能据此声称低于 200 s。按阶段收益，同负载下
关日志的版本约 202 s。**<200 s 尚未被干净实测**，需要一段稳定的机器时间。

加速配置的详细布线验证已启动：`result-3/paper4detail/gpu_final_half`
（4 案例并行、每 die 8 线程，预计约 6 小时）。完成前该配置的 detailed
WL/vias/HBT 为 UNVERIFIED；已验证的 detailed 12,171,138 / Q 0.8806 属于
233.4 s 的 GPU 质量配置。

### 6.3 加速配置详细验证通过（2026-12-08 10:44）

`result-3/paper4detail/gpu_final_half`（与 §6.2 的 206.33 s GR 运行同一套
manifest/guide）：**7/7 PASSED、DRC 0、joint passed、geometry passed、
provenance PASSED、0 errors**。

| Benchmark | detailed WL (um) | GPU 质量配置 | Δ | vias | HBT |
| --- | ---: | ---: | ---: | ---: | ---: |
| aes | 151,498 | 151,585 | −0.057% | 122,152 | 408 |
| tinyRocket | 328,079 | 327,956 | +0.037% | 202,673 | 1,968 |
| ethmac | 393,365 | 393,201 | +0.042% | 210,263 | 3,824 |
| mor1kx | 1,331,407 | 1,331,460 | −0.004% | 521,716 | 4,707 |
| jpegencode | 2,486,070 | 2,486,348 | −0.011% | 1,386,471 | 17,445 |
| ariane | 3,080,073 | 3,080,748 | −0.022% | 1,330,883 | 15,835 |
| bp | 4,400,161 | 4,399,840 | +0.007% | 1,873,002 | 17,647 |
| **总计** | **12,170,653** | **12,171,138** | **−0.004%** | **5,647,160** | **61,834** |

相对官方 H3D：**WL 0.9713、vias 0.9589、HBT 0.7900、RT 1.918、Q_norm
0.8806**（六案例剔除 H3D ariane：WL 0.969、vias 0.959、HBT 0.786、
RT 1.920、Q 0.877）。**RT 比值首次低于 2**。

最终加速配置（统一版本）：GPU 选点（gate 512）+ 惰性播种 + guide 输出
8 线程 + Stage 1 预算统一减半；七案例 GR 总时间 **206.33 s**，detailed WL
**12,170,653**（比 CPU 质量模式 12,169,321 差 +0.011%，比 H3D 短 2.9%），
vias 5,647,160，HBT 61,834，DRC 0，7/7 PASSED，provenance 0 errors。
<200 s 尚未干净实测（同负载关日志约 202 s，机器噪声 ±3–5 s）。
