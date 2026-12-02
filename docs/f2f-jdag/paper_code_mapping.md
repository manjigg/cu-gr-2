# 论文公式与代码映射

开发分支 final-new-3d，基线提交 01723729f51e907797194a1f968b42f472eacf90。以下测试结果指 Release 构建的已执行测试；大型实验状态另由实际结果记录决定。

| 论文内容 | 文件及函数 | 输入与输出 | 调用阶段 | 独立验证 | 当前边界 |
|---|---|---|---|---|---|
| F_z(d,l) | JointDAGRouting.cpp / solveJointDAG | 固定候选 DAG、冻结只读资源 → 标量状态及回溯 | Stage 1、2 | native_joint_dp、native_jdag_resources、native_jdag_flow 已通过 | 只保证有限 DAG 的可加代理问题 |
| A_i(d,k) | solveJointDAG 的 predecessor/stream 扫描及 line | 前驱状态与真实直线 Wire 价 → 每流每层最小值 | 同上 | 全 DAG 参考／优化比较已通过 | 长 Wire 逐边评分开销另计 |
| 层区间及 Via Stack | JointDieLayerDP.cpp / solveIntervals | 每层 Via 价、非法 Via → 区间价与回溯 | 每个逻辑节点 | 500 固定种子独立完整枚举，M3/M5 与 M2 案例 7 Via 已通过 | Via 非负；仅顶层 HBT 层对 |
| 实际 Via 物理回溯 | solveJointDAG；test_jdag_physical.py | 六层与异构层数人工输入 → 导出逐条物理 Via/HBT | 完整 Stage 1 | 6+6 层恰 7 Via/1 HBT，6+4 异构网格恰 5 Via/1 HBT；端点和释放回放通过 | 人工正确性测试；不替代真实详细布线 |
| Die Mask 递推 | solveIntervals / calculate | 各流的 Die／Layer 候选 → 必要参与掩码 | 每个逻辑节点 | 穷举掩码、接入层及双 Die 过滤已通过 | 先枚举双 Die 区间不代表必定收费 HBT |
| HBT 需求及共享 | solveIntervals、solveJointDAG 回溯 | 掩码 11 与真实门户 → 单个 HBT 物理边 | 每个门户节点 | native_jdag_quantity 已通过 | 逻辑节点之间共享须再规范化 |
| 78 种局部配置 | solveIntervals / configurations | 6+6 层 → 21+21+36；实际 7+7 层为 105 | 每个逻辑节点 | 不同层数随机穷举已通过 | 不是整个算法状态数量 |
| 单位 L1 几何区间 | HBTCandidate.cpp / unitTreeRegion | 子区间端点 → 中位数区间 | 构建 DAG | 独立离散下卷积枚举已通过 | 连续几何代理，不是完整物理最优区 |
| 合法 HBT 候选 | HBTCandidate.cpp / hbtCandidates | 区域、空间索引、外部资源 → 内部与八方向候选 | Stage 1、2 | 物理价格选择较远门户的手工例已通过 | 候选宽度有损，统计截断 |
| 真正候选 DAG／Stream | CrossDieDAG.cpp / buildCrossDieDAG、validate | FLUTE 骨架、接入点、门户 → 有序逻辑节点及 Wire 弧 | Stage 1、2 | 真实流覆盖、同 XY、固定门户、全流程测试已通过 | 路径专属逻辑身份，物理相交不合并流 |
| 精确终端覆盖共享 | CrossDieDAG.h / DAGTerminalSet；CrossDieDAG::validate | 不可变精确数组、真实分区 → 每弧检查与已证分区复用 | 构建与扩展校验 | 四组各三次完整新旧 DAG／代理／回溯文本逐字节一致；错误分区反例测试通过 | 仅共享覆盖元数据，不共享不同必要 Stream 的决策；不使用概率集合 |
| DAG 扩展 | CrossDieDAGAugmentation.cpp / augmentCrossDieDAG | 旧图及 Z／绕行／门户新图 → 保留旧候选的并图 | Stage 2 | 冻结价格下代理最优值不增已通过 | 目前完整重算 DP，不宣称局部增量等价加速 |
| 资源价格更新 | RoutingGraph.cpp / updateJdagPrices | 当前 Wire／Via 需求、容量、正步长 → 非负价格 | Stage 2 轮边界 | 人工 Via Overflow 与价格更新已通过 | 不宣称迭代收敛 |
| J 与容量策略 | RoutingGraph::baseCost、capacityAllows、overflowSquared；F2FJDAG.cpp | 真实物理资源 → WL／Via／HBT／Overflow 平方 | 提交与最终评价 | 中间软容量、零容量禁用、最终严格、差量与全量重算测试已通过 | 中间 Overflow 不能标成成功 |
| 无 HBT 数量保护 | NativeRouter.cpp / routeF2fJDAG / publishJdagRoute | 新模式配置及候选 → 接受或拒绝 | 全流程 | 少 HBT 与多 HBT 都可按真实目标选择并提交；非法配置报错已通过 | 保留全部物理 HBT 硬约束 |
| 三维 Sparse Maze | SparseMaze.cpp / grow、seed | 同一资源图及价格 → 真实三维树 | Stage 3 | 零启发式／安全 A* 与工作区对照已通过 | 多端点贪心接树不证明物理全局最短路 |
| 完整物理回溯 | normalizeJointRoute、RoutingGraph::validate、native_replay | 物理边、Pin、固定站点 → 完整树、独立重放 | 每次提交／最终 | 原有与新增 17 项 CTest 已通过；七例新算法验证尚在进行 | 代理代价与物理去重代价分开 |

性能核的三次 Release 对照日志在 result-3/finalopt/performance/local-dp-r3，参考与优化先分别通过同一组独立穷举，再在同一进程计时。不能把该局部加速比当作完整路由加速比。

完整 Sanitizer 检测首次受到 LeakSanitizer 在受限环境中无法进行线程检查，以及 Boost serialization 初始化的 UBSan 告警影响。原始失败日志保留。独立纯 DP 已在关闭不可用的泄漏检查后通过 ASan／UBSan。完整检测的状态以 unit-tests 实际日志为准，未将上述告警隐藏为完全通过。
