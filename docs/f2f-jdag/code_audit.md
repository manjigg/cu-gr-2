# 源码审计与基线

## 来源和环境

开发分支为 `final-new-3d`，起点为 `01723729f51e907797194a1f968b42f472eacf90`，对应第三版 `3d-new-f2f`。任务开始时工作区干净。未切换、创建或推送分支，未执行清理或重置。原始版本通过独立 `git archive` 快照构建，源码及 Release 二进制位于 `result-3/finalopt/baseline/source` 和 `baseline/build`。修改后的二进制按 r1 等独立编号保存。R12 在四例完成后因性能诊断暂停，原目录及中断证据保留。R13 仅优化精确终端覆盖元数据，在独立 final-r13/ 统一重跑，不覆盖早期实验。后续重复运行不能择优替换第一轮正式结果。

环境为 Xeon Gold 5218、128 逻辑线程、64 物理核，GCC 9.4、CMake 3.24，Release 使用 C++14、`-O3 -DNDEBUG`。正式新旧全局路由均为一个线程，Profile（性能剖析）关闭。完整 CMake 缓存、操作系统与 CPU 信息、二进制 SHA-256（文件指纹）见配置目录及 run_provenance.json。详细布线使用实际 OpenROAD 可执行文件，其版本字符串为 bazel-nostamp，因此还记录文件指纹，不能由该字符串推断具体构建提交。

原协议有七层金属和 metal7/metal7 接入，区别于六层论文示例。沿用原始协议，不修改为六层。HBT 阵列 pitch 为 6000 封装 DBU（3 µm），origin 为 [3000,3000]，最小间距 6000，封装单位为 2000 DBU/µm。正式 Wire/Via/HBT 权重分别为 1/1/4。所有 16 个 LEF/DEF 原始文件均按 benchmark-array.json 验证指纹。旧结果目录未被覆盖。

## 第三版已有能力

NativeRouter 在双 Die 导入后构建 RoutingGraph（统一物理资源图），然后由 IncrementalRoute 执行三阶段。Stage 1 的 initialCandidates 复用单 Die EDGE 构树、单 HBT 和 Prim 初解，必要时转 SparseMaze。Stage 2 先执行已有 ConflictOptimizer，再调用 PatternSearch::enumerateFast，采用保存完整物理边集合的多标签及束宽截断。Stage 3 包含 SparseMaze 以及原有 PatternSearch::refineMaze。原来的 ResourceReadView、groupView、replaceGroup、资源反向拥有者查询、WorkerPool 和并行 Maze 均已存在，不能列为本轮新发明。

第三版有 HBT 非增保护和独立 Budgeted Mode（预算模式）。这些逻辑保留在 Legacy fast/exact 流程。新 f2f_jdag 入口在进入旧流程前分支，不调用旧 SeedTopology、Beam Search（束搜索）或多个拓扑优化器。新模式明确拒绝 true 的 prefer_hbt_nonincrease、任何 hbt_budget 字段、budgeted 目标模式和并行配置。

## 实际基线

冻结版本 13 项原有 CTest 全部通过。B、C 两套单线程七例全局实验已实际完成，分别是原正式配置与原有 Joint Mode 关闭非增保护的配置。C 保留第三版原有限候选生成能力，不将其称为无限物理图求解。B 的七例详细布线已完成，14 个 Die DRC=0，几何与联合连通验证通过。各实验的实际命令、输入配置、程序返回码和日志均保留。

原正式协议 seed=1200、stage=15、master=15 秒。源码确认旧 Stage 2 的冲突优化器 master Deadline 与后续 stage Deadline 分别计时，不能把 15 秒当作完整 Stage 2 上限。新主实验 Stage 2/3 各 120 秒，属于不同搜索分配，不能用主表直接宣称同预算加速。另安排名义总后处理预算 240 秒的对照，旧版采用 master80+stage2_80+stage3_80，新版采用 stage2_120+stage3_120。两者保留原有工作流程，初始阶段均为 1200 秒。所有实际开销仍以程序墙钟时间评价，名义上限不等于实际用时。

H3D h3d-dp 分支已只读归档并构建，六项原有测试通过。真实基准协议缺少该实现要求的 pad_size_dbu。七例实际尝试均明确拒绝缺失参数，记录 BLOCKED；没有用人工焊盘尺寸填补，也没有将缺失指标当成零。

## 真实性能诊断

V3 AES 的诊断运行中 Total 为 28.415 秒。Stage 1 为 0.741 秒、Stage 2 为 17.110 秒、Stage 3 为 9.385 秒。Pattern DP 的包含时间为 23.953 秒，不能与其他嵌套时间相加。Stage 3 所标迷宫链路 8.364 秒中，实际 SparseMaze 搜索仅约 0.493 秒，约 7.869 秒属于后续细化。把整个链路都说成 A* 搜索会错误判断瓶颈。

新算法早期 AES 中，逐候选计算两次全设计 Overflow 平方的提交链路约 120 秒，占总路由时间约 40%。已改为新旧资源并集上的精确差量。R2 与 R3 的初始目标、Overflow 和未连接数一致，Stage 1 由约 148 秒降到约 64 秒；没有保存该阶段的完整边表校验值，不能将这条实验描述为逐边哈希对照。

随后诊断显示重复逻辑路径前缀、局部区间更新和资源边价评分占主要耗时。已针对相同逻辑来源复用门户和拐点前缀，跳过无穷状态的单流更新，并在一次冻结求解内缓存物理边价。固定候选问题下的参考／优化值和回溯对照均有测试。端到端实验受时限影响，工作量及最终质量可能随加速发生变化，需要独立报告，不能由局部等价性推导整体结果不变。

## 本轮代码范围

新增 HBTCandidate、CrossDieDAG、JointDieLayerDP、JointDAGRouting、CrossDieDAGAugmentation、F2FJDAG，分别承担门户、候选图、局部递推、全 DAG 求解与回溯、图扩展和主调度。修改 RoutingGraph 的新模式代价、容量策略和事务边界；PatternSearch 只抽离原 FLUTE 投影接口；SparseMaze 复用原搜索，适配统一代价、缓存及安全下界；GuideOutput 支持明确的部分结果；Profile 与 CMake 增加诊断及测试入口。

原始二维 CLI 由冻结 V3 和新二进制分别运行 14 个 Die，与原参考的线长、Via、Overflow 和 Guide 指纹全部一致。这个结论是二维功能未回归，不代表这些单 Die 参考本身全部没有 Overflow。
