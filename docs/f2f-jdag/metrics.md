# 统计口径

全局 WL 为实际导出的 Wire 边长度之和，单位 µm。普通 Via 为真实 Via 边数，HBT 按唯一物理 Site ID 计数。Wire/Via 容量属于原有全局资源抽象，不能直接等同于详细布线线长或 Via。旧版 CUGR wire metric 不与 µm 混算。

router_reported/routing_seconds 的范围从 GlobalRouter::route 进入、资源图初始化开始，到 Guide 等输出结束，排除 MultiDieDesign 导入和最后统计 JSON 写入。主表同时提供 Python 记录的完整 wall_seconds，后者包含整个进程。新旧该入口内部计时边界一致，完整性能判断还应看 wall_seconds。

Stage 1/2/3 时间包括各自调度、搜索、校验和提交。dag_build_seconds 含门户查询，joint_dp_seconds 含 Wire 评分和回溯；不能将父计时与包含的子模块相加。精细拆分见独立 Profile。commit_seconds 为已计时的单网发布链路和组事务，不是整个阶段之和。

jdag_max_nodes 限制每次 buildCrossDieDAG 构造的候选节点数。Stage 2 保留基础图并追加单独构造的扩展图，因此合并后可达到两个构图上限之和；不是整个阶段的累计节点上限，也不是 HBT 个数限制。图统计为实际成功构建部分的累计值，不表示峰值存活节点数。单网和阶段期限为协作式检查，不能保证截止时刻精确停止；诊断版另记实际超限量。

joint_dp_calls 计真正调用标量 DAG 求解的次数，sequential_control 的几何与层分配分别计调用；joint_dp_success 计获得通过物理规范化的候选，joint_dp_committed 才计真正接受发布。unique 已布通网数量应读 routed_nets 和 net_methods.tsv。joint_dp_states、interval_updates 和 completed_dp_edge_cache_* 只统计成功返回的求解调用，超时丢弃的部分工作不包含在这些计数里。因此它们是该口径的实际值，不能当成含全部中断工作量的总计。

joint_dp_proxy_cost 是最终保留的 DP 路线各自历史代理值之和，排除 Maze 路线，可能来自不同价格快照。它不是一个设计级统一搜索目标，也不用于接受比较。真实目标比较使用规范化后的物理需求与同一外部状态下的 J。固定资源快照控制实验的各代理值才在相同价格和候选空间下比较。

fallback_net_count 在本实现指额外 Legacy fallback，正常第三阶段 Sparse Maze 不算 Legacy fallback。它不能被解释为所有网均由 DP 完成。各网最终方法由 net_methods.tsv 如实标记，DAG_NODE_LIMIT、墙钟 SEARCH_LIMIT 和聚合失败分别保留。正式版本没有逐网保留所有已恢复网的历史失败原因，诊断版本会输出完整 JDAG_TASK 记录；这一观测限制不能被隐藏。

CUGR_JDAG_NET_PROFILE=ON 的独立 Release 诊断构建，配合 CUGR_NATIVE_PROFILE=1，增加逐网耗时、任务截止超限量、失败原因和接受原因。JDAG_ACCEPT 区分首次连通、连通性伙伴恢复、真实 J、Overflow 和冻结搜索价；JDAG_GROUP_ACCEPT 保存组更新原因。单网 Pattern 计时标签在诊断中承载新联合 DAG 任务，不表示调用了旧 Beam。诊断构建不用于正式运行时间比较。最初加入 guard 时，宏关闭的构建逐位复现冻结 R12；R13 另有精确终端覆盖共享改动，已冻结新的独立指纹，不再声称与 R12 的程序文件相同。

详细布线分开报告 Top、Bottom、两者耗时之和和整个流程实际墙钟。两个 Die 并行，各 8 线程，总请求 16。详细 DRC=0、几何审计通过、HBT 对应和联合连通通过分别记录，不等同于完整制造签核。

汇总保留全部七行。未执行为 NOT_RUN，执行中为 RUNNING，缺失数字为 N/A。变化率为 (New−Baseline)/Baseline×100，负号表示减少。只有完整且独立验证通过的同覆盖结果进入质量变化及合计。合计后的变化、逐例变化算术平均、几何平均时间比属于不同统计量，不能互相替代。主对照搜索预算不同，时间比只描述实际开销；另有明确的名义总预算对照。
