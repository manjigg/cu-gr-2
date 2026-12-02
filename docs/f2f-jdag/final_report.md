# F2F-JDAG 实际开发与实验报告

生成时间：2026-12-02T01:03:58.241484+00:00。本报告由真实结果表生成；缺失值保留 N/A。当前实验编号 r13。

七例全局独立验证通过 6/7；七例详细验证通过 6/7。主队列状态 `BASELINE_NO_LIMIT_DETAIL_RUNNING`，研究队列状态 `WAITING_FOR_MAIN_COHORTS`。只有原始日志、独立回放及验证报告已完成的项目才记为通过。队列启动不等于实验完成。

## 实现与来源

开发分支 final-new-3d，基线 01723729f51e907797194a1f968b42f472eacf90。保留原始输入、FLUTE 内核、DieTransform（裸片坐标变换）、RoutingGraph（统一资源图）、资源事务、原有 Sparse Maze（稀疏迷宫）、Guide 输出和 Legacy fast/exact。没有创建或切换其他分支。

新入口采用门户嵌入的有向无环候选图、标量联合 Die-Layer-HBT 动态规划和真实图扩展。没有在新流程调用旧 SeedTopology/Prim 初解、完整边集合 Beam 合并或多个独立拓扑优化器。单 Die 网使用同一递推的层分配退化形式；不借用另一颗 Die。

| 模块 | 实际类／函数 | 工作 |
| --- | --- | --- |
| HBTCandidate.cpp | unitTreeRegion、hbtCandidates | 单位 L1 几何区间及内部／八方向合法门户 |
| CrossDieDAG.cpp/.h | buildCrossDieDAG、validate、DAGTerminalSet | 真实 Pin、路径、门户及精确 Stream 覆盖 |
| JointDieLayerDP.cpp | solveIntervals | 参考递推、区间最小值、Via 前缀和、Die Mask 与紧凑回溯 |
| JointDAGRouting.cpp | solveJointDAG、normalizeJointRoute | 全 DAG 状态、直线 Wire 评分、真实回溯与规范化 |
| CrossDieDAGAugmentation.cpp | augmentCrossDieDAG | 并入旧候选与新增门户／Z 型／Steiner 位置 |
| F2FJDAG.cpp | routeF2fJDAG、publishJdagRoute | 三阶段、价格协商、实际目标接受、历史完整可行解保护 |
| RoutingGraph.cpp/.h | capacityPolicy、overflowSquaredDelta、replaceGroup | 容量策略、精确差量、只读视图和原子发布 |
| PatternSearch、SparseMaze、NativeRouter、GuideOutput、Profile、CMake | 现有模块的最小接口接入 | 保留原功能及测试入口 |

## 数学模型及保证

实际目标 J=αW·WL(µm)+αV·Via+αH·唯一 HBT 站点数+αO·Σ max(0,D−C)²。正式权重为 1/1/4，溢出权重显式配置为 1。搜索在冻结非负资源价格下使用逐物理边可加代价。旧模式的容量基础罚项不混入新模式的基础目标。

F_z(d,l) 保存每个逻辑节点必要终端子问题向父方向暴露裸片／金属层时的最小代理代价。A_i(d,k)=min_u(F_u(d,k)+W(u,z;d,k))。枚举单 Die 层区间和双 Die 顶层锚定区间，四状态参与掩码保证实际同时涉及两 Die 时才收取一次局部 HBT；共享 Via Stack（通孔堆叠）只计一次。六层时局部配置 78，实际原始协议七层时 105。

固定候选 DAG、固定搜索价、正确互斥终端流和可加子问题成立时，递推对该有限代理问题最优。物理边非局部共享、间距及累计资源约束在回溯规范化后重算，不能推导物理三维全局最优。有限门户、工作量和协作期限均限制搜索；搜索失败不是物理不可行证明，价格迭代不保证收敛。

中间仅允许正容量、物理合法的 Wire/Via 暂时溢出；HBT 独占、间距、固定站点及零容量规则始终严格。最终 SUCCESS 还要求完整连接与零溢出。新入口明确拒绝 HBT nonincrease、任何 HBT 预算和并行配置。真实多 HBT 较低代价方案及 HBT 增加的发布流程已有专项测试。

局部代价更新为 O(P_z·L+m_z·L²)，不包含实际路径、门户、图构建、冲突重求解、协商及 Maze。终端集合按逻辑覆盖共享，不改变物理节点或 Stream 身份。完整复杂度及边界见 complexity_analysis.md。

## 正确性与工程性能证据

Release 17/17 CTest 通过；500 个固定随机种子独立穷举问题比较参考／优化递推。六层 7 Via/1 HBT、异构层数、多接入、固定 HBT、无数量保护、容量策略、组视图和回滚均有执行记录。新旧二进制各完成 14 个 Die 的原二维回归，Guide 指纹和指标与原参考一致。

冻结主二进制后另补充 native_jdag_physical，定向 CTest 通过。完整 Stage 1 在六层／六层人工输入中导出精确 7 Via、1 HBT、代价 11，在六层／四层及不同 GCell 网格中导出精确 5 Via、1 HBT、代价 9。逐条物理边、三个真实端点与完整释放回放均验证，实际文件见 unit-tests/r13-physical-stacks-v3/。该人工测试不改变正式 Benchmark，也不用于性能或工艺结论。CMake 仅增加测试注册，正式路由器指纹不变。

ASan/UBSan 的 17 项测试执行完成，但 Boost serialization 静态初始化仍有 UBSan 告警，不能称为无告警通过。LeakSanitizer 受当前环境限制未运行，TSan 缺少 libtsan_preinit.o 未构建成功。原始告警和失败日志均保留。

R13 元数据优化与 R12 在四组各三次完整快照中，节点、弧、终端集合、代理值和物理回溯逐字节一致。73 引脚扩展图全进程中位时间 2.709→2.485 秒，峰值 RSS 中位 357660→337900 KiB。纯局部递推三次中位时间参考约 0.02735 秒、优化约 0.01140 秒。两种局部证据均不是整体加速比。

AES 完整设计的 R12/R13 对照具有相同的候选节点、弧、DP 状态、区间更新次数及逐字节相同的最终物理边。这一次实际墙钟 124.557→112.060 秒，峰值 RSS 485728→444128 KiB；证据在 performance/r13-r12-aes-equivalence.json。该端到端样本未重复三次，不据此宣称稳定的七设计加速。

## 七例总体全局布线

实际输入目录：`/home/wanghh/h3d/cu-gr-2/result-3/finalopt/final-r13`。统计表：`/home/wanghh/h3d/cu-gr-2/result-3/finalopt/summary/global_summary.csv`。

| Benchmark | 状态 | WL µm | Via | HBT | Wire 溢出 | 未布通 | 墙钟 s | 峰值 KiB | 独立验证 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| aes | SUCCESS | 136707.899999975 | 79048 | 483 | 0.0 | 0 | 112.06 | 444128 | passed |
| tinyRocket | SUCCESS | 320122.28500046 | 148674 | 2158 | 0.0 | 0 | 248.256 | 462204 | passed |
| ethmac | SUCCESS | 416411.750000726 | 168771 | 4864 | 0.0 | 0 | 590.815 | 480492 | passed |
| mor1kx | SUCCESS | 1280855.71249264 | 382207 | 6393 | 0.0 | 0 | 635.868 | 686500 | passed |
| jpegencode | SUCCESS | 2444649.69500221 | 1065553 | 19590 | 0.0 | 0 | 1313.532 | 1193568 | passed |
| ariane | SUCCESS | 2983159.20002288 | 981709 | 17558 | 0.0 | 0 | 1385.158 | 1168304 | passed |
| bp | PARTIAL_ROUTE | 2829464.40001606 | 931086 | 8522 | 0.0 | 119 | 1462.495 | 1113868 | partial_or_overflow |

## 版本三对比

只比较完整连接且独立验证通过的相同覆盖结果。变化为 (New−Baseline)/Baseline×100%，负值表示减少。基线与新模式搜索分配及目标机制不同，主表运行时间比仅描述开销；不能归因于联合 DP 单一贡献。原基线后处理 15+15+15 秒，新模式 120+120 秒；另有名义总上限 240 秒对照。

| Benchmark | WL变化 % | Via变化 % | HBT变化 % | 内部RT变化 % | 比较状态 |
| --- | --- | --- | --- | --- | --- |
| aes | 1.2252958280871207 | -8.056993312009306 | 24.164524421593832 | 303.96290207234046 | COMPARABLE_COMPLETE |
| tinyRocket | 2.1915138042662523 | -1.7836616592017123 | 9.71021860701576 | 601.7361006275779 | COMPARABLE_COMPLETE |
| ethmac | 10.806310699032158 | 3.0851453701441485 | 28.779454593592796 | 1879.4292787765792 | COMPARABLE_COMPLETE |
| mor1kx | 0.7831934952555399 | -3.521574725235891 | 50.31742299553257 | 1463.0838044382015 | COMPARABLE_COMPLETE |
| jpegencode | 2.6158167065151647 | -0.19641268205872708 | 14.041215508208174 | 1902.3882005331106 | COMPARABLE_COMPLETE |
| ariane | 1.2301813810727584 | -3.4644128463822845 | 16.571504448280443 | 1137.9026518231617 | COMPARABLE_COMPLETE |
| bp | N/A | N/A | N/A | N/A | INCOMPLETE_OR_DIFFERENT_COVERAGE |
| ARITHMETIC_MEAN_COMPLETED_COMPARABLE | 3.1420519857048324 | -2.3229849757906287 | 23.93072342903726 | 1214.7504897118285 | CASES=6 |
| SUM_VERIFIED_COMPARABLE_CASES | 2.1234933261386404 | -1.9381869147138766 | 19.753202270914468 | 1277.4018884842455 | CASES=6 |

## 控制、消融与敏感性

当前保存 0 行已完成代理求解。固定真实资源快照中比较参考／优化、顺序决策／联合决策、单门户／多门户，并输出各条真实物理边，参考与优化交替先执行，三次独立进程重复。样本按真实 Pin 数分组取稳定 Net ID，不将局部代理改善当作整个电路改善。

端到端消融为 sequential、fixed-portal、no-augmentation、no-maze；完整联合及多门户由相同配置的正式组共享来源。参数实验包括 HBT/Via 基础价、门户宽度、扩展轮数和 2/4 µm 阵列密度。密度实验仍保持原最小间距 3 µm，属于另行声明的敏感性协议，不混入正式 3 µm 主表。缺失及失败行见 ablation_summary.csv、sensitivity_summary.csv，不能当成零。

## 七例详细布线与验证

实际输入目录：`/home/wanghh/h3d/cu-gr-2/result-3/finaloptdetail/final-r13`。统计表：`/home/wanghh/h3d/cu-gr-2/result-3/finaloptdetail/summary/detail_summary.csv`。

| Benchmark | 状态 | WL µm | Via | HBT | Top DRC | Bottom DRC | 联合连通 | 实际墙钟 s |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| aes | PASSED | 151689.0 | 125263 | 483 | 0 | 0 | passed | 651.475585013628 |
| tinyRocket | PASSED | 333657.0 | 208492 | 2158 | 0 | 0 | passed | 791.339465148747 |
| ethmac | PASSED | 428642.0 | 223086 | 4864 | 0 | 0 | passed | 263.22600918635726 |
| mor1kx | PASSED | 1341116.0 | 557941 | 6393 | 0 | 0 | passed | 783.6662373095751 |
| jpegencode | PASSED | 2512759.0 | 1427725 | 19590 | 0 | 0 | passed | 1474.2876806855202 |
| ariane | PASSED | 3114698.0 | 1397970 | 17558 | 0 | 0 | passed | 5237.202876742929 |
| bp | GLOBAL_TREE_CHECK_FAILED | N/A | N/A | 8522 | N/A | N/A | N/A | N/A |

每个 Die 请求 8 线程，两 Die 并行总请求 16；Top、Bottom、耗时之和和实际流程墙钟分别保存。DRC、几何审计、实际 HBT 对应和跨 Die 连通分别检查，不能当作完整先进工艺签核。基线 V3 七例详细结果已完成，14 Die DRC=0、几何与联合连通均通过；早期 R5 新算法 AES 详细结果不冒充最终结果。

## 局限与未完成事项

H3D h3d-dp 已独立归档、构建、六测试通过并实跑七例，缺少其要求的真实 HBT 焊盘尺寸，均明确 BLOCKED；没有编造尺寸或直接计算改善率。

R12 四例结果显示质量和性能存在明显退化，ethmac 的 WL/Via/HBT 均更差；原始失败和中断目录保留。R13 的数学等价局部加速不能消除候选模型本身的局限。最终是否有研究收益必须由完整端到端和详细结果判断，不得预设优于 V3 或 H3D。没有证据支持的原创性、全球最优性、收敛性和制造签核结论均不作声明。

尚未完成的全局、详细、控制、消融、敏感性项以各自表中的状态为准；最终实验队列未结束时，本报告为进度报告。复现命令见 reproduce.md。
