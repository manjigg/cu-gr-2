# v4meeting 阶段 5（H4/H5）：跨线网 HBT 协同优化的候选空间上界

## 方法

按提示词 §8.5，先算"忽略候选间竞争"的乐观上界，再决定是否实现 Swap/匹配。

- 新增探针开关 `jdag_hbt_probe_nets` / `jdag_hbt_probe_seconds`（默认 0）和
  `RoutingGraph::probeFreeSites`：探针期间 `availableSites` **忽略其他网
  对 HBT 站点的占用、间距与 fixed owner**，只保留站点存在性；Wire/Via
  容量与最终合法性完全不变。探针**不提交**任何路线。
- 对每个案例取线长最大的前 50 个使用 HBT 的网；用与 Stage-3 相同的
  `computeMaze`（SparseMaze 候选，不提交）在 free-site 模式下重算，
  比较 `current_cost − best_free_cost`。
- 另外尝试过联合 DP 候选空间（`computeJoint`）：在最终拥塞视图下 50 个网
  **全部无法重建合法候选**（solved=0），说明当前路线是 maze 精化结果、
  不在 DP 候选空间内；因此上界采用 maze 候选空间（实际布线器的空间）。

## 结果（B0 manifest，top-50 HBT 网）

| case | solved | improved | current cost sum | best free cost sum | 上界收益 | 最大单网收益 | 时间 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| ethmac | 50/50 | 0 | 50,982.3 | 50,982.3 | **0** | 0 | 0.6 s |
| mor1kx | 50/50 | 0 | 90,747.9 | 90,747.9 | **0** | 0 | 1.2 s |
| bp | 50/50 | 3 | 722,437.9 | 722,411.5 | **26.4（0.0037%）** | 16.0 | 23.4 s |

说明：bp 探针运行的当前 sum 来自该次运行（负载下 WL 4,239,567.9），上界是
相对该运行的乐观值。

## 结论

1. **HBT 站点占用对这些大网不构成约束**：即使允许使用任何站点（包括其他
   网已占用的），最优候选的代价与当前路线相同（ethmac/mor1kx）或只低
   0.0037%（bp）。
2. 因此跨线网 HBT Swap、稀疏二分图匹配、多 HBT 联合候选（H4/H5/H6）在
   maze 候选空间内的**上界几乎为零**；按提示词规则停止该方向，不投入
   实现。
3. 这与 H2 的负结果（整网 Add/Remove/Move 1,093 次候选 0 接受）和 HBT
   统计（全局利用率低、多 HBT 巨网线长大但站点不紧）一致：**HBT 分配不是
   当前的质量瓶颈**；瓶颈在平面 Wire/Via 拥塞、拓扑与 GR→DR 差距。
4. 探针开关保留为诊断能力；不进入正式结果。

## 复现

```bash
# 例：bp top-50，free-site 上界
python3 - <<'PY'
import json
m=json.load(open('result-3/paper4soon/gpu_final_half/bp/manifest.json'))
m['jdag_hbt_probe_nets']=50; m['jdag_hbt_probe_seconds']=120
json.dump(m,open('/tmp/bp_probe.json','w'))
PY
build-paper4/route -native /tmp/bp_probe.json -output /tmp/bp_probe -threads 1
# 读取 routing_statistics.json 的 hbt_probe 块
```
