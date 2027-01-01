#!/usr/bin/env python3
"""Write a compact REPORT.md from the archived experiment summaries."""
import json, statistics
from pathlib import Path
ROOT = Path('/home/wanghh/h3d/cu-gr-2/result-3/gpu-maze-coroute')
CASES = ['aes', 'tinyRocket', 'ethmac', 'mor1kx', 'jpegencode', 'ariane', 'bp']
ARMS = ['baseline', 'cpu_lb', 'gpu_full', 'gpu_local', 'gpu_hybrid', 'spread']
LABELS = {
    'baseline': '原版多线程 CPU',
    'cpu_lb': 'CPU A* + HBT 下界',
    'gpu_full': 'GPU 全窗口扫描',
    'gpu_local': 'GPU 局部扫描',
    'gpu_hybrid': 'GPU 局部 + HBT 下界 + 混合调度',
    'spread': 'HBT 冲突批次分散（独立开关）',
}

def fnum(x, nd=3):
    try: return f'{float(x):.{nd}f}'
    except Exception: return str(x)

def main():
    summary = json.load(open(ROOT / 'summary_arm_stats.json'))
    replay = json.load(open(ROOT / 'replay/replay_summary.json'))
    totals = []
    import csv
    for row in csv.DictReader(open(ROOT / 'summary_round_totals.csv')):
        totals.append(row)
    lines = []
    lines.append('# gpu-maze-coroute 实验报告\n')
    lines.append('分支：`gpu-maze-coroute`（基线 `timeopt-realization-coroute` @ `5fa365e`）。'
                 '所有新功能默认关闭，验证仅做总体布线（未跑详细布线，不声明 DRC=0）。\n')
    lines.append('## 1. 改动\n')
    lines.append('- Stage4 迷宫分阶段计时汇总到所有工作线程，新增 `active_grow_wall_seconds`、校验失败/重试计数、HBT 粗图下界/GPU 分项计时与窗口大小直方图；Stage4 commit 冲突按 HBT 独占、着陆资源、Wire/Via 容量归因。\n')
    lines.append('- 新增双 Die 搜索任务 v3 导出（`jdag_maze_export_v3`，默认关闭，旧导出格式保留）：两侧网格/层/窗口/稀疏线、树源点、目标接入点、逐边 `stepCostStage3(Strict)`、合法 HBT 显式边表、layer pair、excluded edges。\n')
    lines.append('- 新增 CPU HBT 感知剩余代价下界（`jdag_maze_hbt_lb`，粗图为 Die×层×空间块并保留全部显式 HBT 边，反向 Dijkstra；默认关闭）。\n')
    lines.append('- 新增独立 CUDA 迷宫求解器 `GpuMaze`（`CUGR_GPU_MAZE` 编译开关 + `jdag_maze_gpu_maze` 运行开关，默认关闭）：全窗口 wire/via/HBT 扫描、局部 active-tile 扫描、独立 HBT 边表、精确收敛检测、回退 CPU、超时/显存/未收敛保护；支持集中批次调度 `jdag_maze_gpu_batch_size`。\n')
    lines.append('- 新增独立 `completion_spread_hbt_conflict` 开关：按实际 commit 冲突 HBT 站点把易冲突线网分散到不同批次。\n')
    lines.append('\n## 2. 合成正确性测试\n')
    lines.append('- `build-gpu-maze/gpu_maze_test`：Dijkstra / CPU A* / CPU A*+HBT 下界 / GPU 全窗口 / GPU 局部全部通过；覆盖 HBT 开关、excluded edge、稀疏线、多源多目标、路径和、v3 任务读写、下界不高于独立反向 Dijkstra。\n')
    lines.append('\n## 3. 真实搜索任务回放（同一任务 Dijkstra 对照）\n')
    lines.append('| case | tasks | cpu_astar 总时间(s) | cpu_astar_lb 总时间(s) | gpu_full 总时间(s) | gpu_local 总时间(s) | 全模式 cost/reach 不匹配 |\n')
    lines.append('|---|---:|---:|---:|---:|---:|---:|\n')
    for case in ['aes', 'bp', 'ariane', 'jpegencode']:
        if case not in replay: continue
        r = replay[case]
        modes = r['modes']
        mis = sum(m.get('cost_or_reachability_mismatches', 0) for m in modes.values())
        def t(m): return fnum(modes.get(m, {}).get('seconds_total', 0), 5)
        lines.append(f"| {case} | {r['tasks']} | {t('cpu_astar')} | {t('cpu_astar_lb')} | {t('gpu_full')} | {t('gpu_local')} | {mis} |\n")
    lines.append('\n注：真实任务很短（单任务 CPU A* 几十微秒量级，GPU 每次约 0.7–1.1 ms，首次还有 CUDA 上下文开销）；所有模式的可达性与最短路代价一致，HBT 下界经独立 Dijkstra 验证未高估。合成任务上 HBT 下界可明显减少扩展（如 79→8），但真实回放中扩展总数几乎不变（aes 747→747、ariane 85→84），而粗图构图/查询时间已远大于 CPU A* 搜索。\n')
    lines.append('\n## 4. 七 case 总体布线对比（每轮 7 case 顺序执行，单线程入口、completion_threads=8，相同预算）\n')
    lines.append('\nGPU arm 使用实测窗口阈值 50,000 节点、20 ms GPU slice、每 case 64 次调用上限和 batch size 8；CPU LB arm 使用 200,000 节点阈值与 256 次查询上限（实验保护）。未加保护的探索性诊断见 `diagnostics/README.md`：bp 无限查询 LB 需 156.48 s，无上限 GPU 会耗尽 Stage4 预算造成 PARTIAL_ROUTE；最终 arm 全部 SUCCESS、0 unrouted。\n')
    lines.append('| arm | 轮数 | 每轮 RT 合计中位(s) | 每轮 RT 范围(s) | 每轮 WL 中位 | 每轮 via 中位 | 每轮 HBT 中位 | Stage4 中位(s) | cleanup 中位(s) | 全部 SUCCESS |\n')
    lines.append('|---|---:|---:|---|---:|---:|---:|---:|---:|---|\n')
    for arm in ARMS:
        if arm not in summary: continue
        s = summary[arm]
        tot = [t for t in totals if t['arm'] == arm]
        rtmed = statistics.median([float(t['routing_total_seconds']) for t in tot]) if tot else 0
        rtmin = min([float(t['routing_total_seconds']) for t in tot]) if tot else 0
        rtmax = max([float(t['routing_total_seconds']) for t in tot]) if tot else 0
        wl = statistics.median([float(t['wirelength_um']) for t in tot]) if tot else 0
        via = statistics.median([float(t['vias']) for t in tot]) if tot else 0
        hbt = statistics.median([float(t['hbt']) for t in tot]) if tot else 0
        s4 = statistics.median([float(t['stage4_seconds']) for t in tot]) if tot else 0
        cl = statistics.median([float(t['stage4_cleanup_seconds']) for t in tot]) if tot else 0
        lines.append(f"| {LABELS.get(arm, arm)} | {len(s['rounds'])} | {fnum(rtmed)} | {fnum(rtmin)}–{fnum(rtmax)} | {fnum(wl,1)} | {fnum(via,0)} | {fnum(hbt,0)} | {fnum(s4)} | {fnum(cl)} | {s['all_success']} |\n")
    lines.append('\n### 分 case RT 中位数 (s)\n')
    lines.append('| arm | ' + ' | '.join(CASES) + ' |\n|---|' + '---:|' * len(CASES) + '\n')
    for arm in ARMS:
        if arm not in summary: continue
        cs = summary[arm]['cases']
        vals = []
        for c in CASES:
            v = cs.get(c, {}).get('routing_total_seconds_median')
            vals.append(fnum(v, 3) if v is not None else '-')
        lines.append(f"| {LABELS.get(arm, arm)} | " + ' | '.join(vals) + ' |\n')
    lines.append('\n## 5. 分项计时与冲突归因\n')
    lines.append('### 每轮 Stage4 关键分项中位数（七 case 合计）\n')
    lines.append('| arm | 冲突总数 | HBT 独占 | 着陆 | Wire/Via | cleanup(s) | GPU calls | GPU 成功 | GPU 回退/超时 | GPU build/transfer/compute(s) | LB 查询数/查询(s) |\n')
    lines.append('|---|---:|---:|---:|---:|---:|---:|---:|---:|---|---|\n')
    for arm in ARMS:
        if arm not in summary: continue
        tot = [t for t in totals if t['arm'] == arm]
        def med(k): return statistics.median([float(t[k]) for t in tot]) if tot else 0
        gpu_str = f"{fnum(med('gpu_maze_build_seconds'))}/{fnum(med('gpu_maze_transfer_seconds'))}/{fnum(med('gpu_maze_compute_seconds'))}"
        lb_str = f"{fnum(med('hbt_lb_queries'),0)}/{fnum(med('hbt_lb_query_seconds'))}"
        lines.append(f"| {LABELS.get(arm, arm)} | {fnum(med('stage4_batch_conflicts'),0)} | {fnum(med('stage4_reject_hbt'),0)} | {fnum(med('stage4_reject_landing'),0)} | {fnum(med('stage4_reject_wire_via'),0)} | {fnum(med('stage4_cleanup_seconds'))} | {fnum(med('gpu_maze_calls'),0)} | {fnum(med('gpu_maze_success'),0)} | {fnum(med('gpu_maze_fallback'),0)}/{fnum(med('gpu_maze_timeout'),0)} | {gpu_str} | {lb_str} |\n")
    lines.append('\n### 每轮 Stage4 迷宫线程累计计时中位数（s，跨所有 worker 线程）\n')
    lines.append('| arm | 选点 | setup | seed | search | validate | retry | 线程累计合计 | active grow wall |\n|---|---:|---:|---:|---:|---:|---:|---:|---:|\n')
    for arm in ARMS:
        if arm not in summary: continue
        tot = [t for t in totals if t['arm'] == arm]
        def med(k): return statistics.median([float(t[k]) for t in tot]) if tot else 0
        lines.append(f"| {LABELS.get(arm, arm)} | {fnum(med('maze_select_thread_seconds'))} | {fnum(med('maze_setup_thread_seconds'))} | {fnum(med('maze_seed_thread_seconds'))} | {fnum(med('maze_search_thread_seconds'))} | {fnum(med('maze_validate_thread_seconds'))} | {fnum(med('maze_retry_thread_seconds'))} | {fnum(med('maze_thread_seconds_sum'))} | {fnum(med('maze_active_grow_wall_seconds'))} |\n")
    lines.append('\n## 6. 结论与边界\n')
    lines.append('- 真实任务回放与完整运行均显示：**CPU 粗图 HBT 下界在合成任务上能减少扩展，但真实 Stage4 任务只扩展几十个节点，扩展数几乎不变，构图/查询开销大于收益；GPU 扫描单任务延迟远大于 CPU A*（真实任务回放中 GPU 局部约 1–2 ms/任务，CPU A* 约 10–40 µs/任务），端到端无稳定收益**。全窗口/局部扫描均保留为默认关闭的实验实现。\n')
    lines.append('- **HBT 冲突批次分散**是本轮唯一稳定正收益的独立改动：3 轮中位 RT 60.166→58.073 s（-3.5%），Stage4 42.137→40.806 s，batch conflict 5309→4399（-17.1%，其中 HBT 独占 4309→3612、Wire/Via 1000→798、着陆 0），cleanup 7.145→4.889 s；WL/via/HBT 变化在运行噪声量级（WL +0.007%、via -0.002%、HBT +0.028%）。是否启用仍由独立开关控制。\n')
    lines.append('- Stage4 commit 失败归因在 baseline 各 case 与 batch conflict 总数逐项相等（aes 56+10=66、tinyRocket 408+55=463、ethmac 569+30=599、mor1kx 465+259=724、jpegencode 915+77=992、ariane 1493+436=1929、bp 403+133=536），着陆资源冲突在这批 case 中为 0。\n')
    lines.append('- 所有已跑完整 case（98 条 arm×round×case 记录）均为 SUCCESS、unrouted=0、wire/via/HBT overflow=0、validation_failures=0；未跑详细布线，不声明 DRC=0。\n')
    lines.append('- 未完成/限制：GPU 批次调度是集中任务批次（按 pass 提交到单 GPU 线程），kernel 仍按任务逐个执行，未实现多任务同 kernel 并发；GPU arm 受 cap 保护，默认关闭。CPU LB arm 使用查询上限，默认关闭。质量差异为并行/同代价路径选择的运行间差异量级；详见 summary_arm_stats.json / summary_all.csv。\n')
    (ROOT / 'REPORT.md').write_text(''.join(lines))
    print('wrote', ROOT / 'REPORT.md')

if __name__ == '__main__':
    main()
