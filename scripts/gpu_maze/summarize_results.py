#!/usr/bin/env python3
"""Aggregate gpu-maze-coroute experiment runs and replay verification."""
import csv, json, statistics, sys
from pathlib import Path
from collections import defaultdict

REPO = Path('/home/wanghh/h3d/cu-gr-2')
ROOT = REPO / 'result-3/gpu-maze-coroute'
CASES = ['aes', 'tinyRocket', 'ethmac', 'mor1kx', 'jpegencode', 'ariane', 'bp']
ARMS = ['baseline', 'cpu_lb', 'gpu_full', 'gpu_local', 'gpu_hybrid', 'spread']

def load_stats(arm, r, case):
    p = ROOT / 'runs' / arm / f'r{r}' / case / 'routing_statistics.json'
    if not p.exists(): return None
    return json.load(open(p))

def mval(d, m, key, default=0):
    v = (d.get('maze_sections') or {}).get(key, default)
    return v if v is not None else default

def row_for(arm, r, case, d):
    return {
        'arm': arm, 'round': r, 'case': case,
        'status': d.get('status'),
        'routing_total_seconds': d.get('routing_total_seconds', 0.0),
        'process_wall_seconds': d.get('process_wall_seconds', 0.0),
        'wirelength_um': d.get('gr_wirelength_um', 0.0),
        'vias': d.get('gr_via_count', 0),
        'hbt': d.get('gr_hbt_count', 0),
        'unrouted_nets': d.get('unrouted_nets', 0),
        'wire_overflow': d.get('wire_overflow', 0.0),
        'via_capacity_overflow': d.get('via_capacity_overflow', 0.0),
        'hbt_capacity_overflow': d.get('hbt_capacity_overflow', 0.0),
        'validation_failures': d.get('validation_failures', 0),
        'stage4_seconds': d.get('coroute_stage4_seconds', 0.0),
        'stage4_completion_seconds': d.get('coroute_stage4_completion_seconds', 0.0),
        'stage4_strict_completion_seconds': d.get('coroute_stage4_strict_completion_seconds', 0.0),
        'stage4_compute_wall_seconds': d.get('coroute_stage4_completion_compute_wall_seconds', 0.0),
        'stage4_commit_wall_seconds': d.get('coroute_stage4_completion_commit_wall_seconds', 0.0),
        'stage4_cleanup_seconds': d.get('coroute_stage4_completion_cleanup_seconds', 0.0),
        'stage4_maze_thread_seconds': d.get('coroute_stage4_completion_maze_thread_seconds', 0.0),
        'stage4_validation_thread_seconds': d.get('coroute_stage4_completion_validation_thread_seconds', 0.0),
        'stage4_batch_conflicts': d.get('coroute_stage4_completion_batch_conflicts', 0),
        'stage4_reject_hbt': d.get('coroute_stage4_commit_reject_hbt_exclusive', 0),
        'stage4_reject_landing': d.get('coroute_stage4_commit_reject_landing_resource', 0),
        'stage4_reject_wire_via': d.get('coroute_stage4_commit_reject_wire_via_capacity', 0),
        'stage4_reject_other': d.get('coroute_stage4_commit_reject_other', 0),
        'stage4_spread_reordered': d.get('coroute_stage4_spread_hbt_conflict_reordered_passes', 0),
        'stage4_attempts': d.get('coroute_stage4_completion_attempts', 0),
        'stage4_accepted': d.get('coroute_stage4_completion_accepted', 0),
        'maze_select_thread_seconds': mval(d, 'maze', 'select_seconds'),
        'maze_setup_thread_seconds': mval(d, 'maze', 'setup_seconds'),
        'maze_seed_thread_seconds': mval(d, 'maze', 'seed_seconds'),
        'maze_search_thread_seconds': mval(d, 'maze', 'search_seconds'),
        'maze_validate_thread_seconds': mval(d, 'maze', 'validate_seconds'),
        'maze_retry_thread_seconds': mval(d, 'maze', 'retry_seconds'),
        'maze_active_grow_wall_seconds': mval(d, 'maze', 'active_grow_wall_seconds'),
        'maze_thread_seconds_sum': mval(d, 'maze', 'thread_seconds_sum'),
        'maze_passes': mval(d, 'maze', 'passes'),
        'maze_grow_calls': mval(d, 'maze', 'grow_calls'),
        'maze_validate_failures': mval(d, 'maze', 'validate_failures'),
        'hbt_lb_builds': mval(d, 'maze', 'hbt_lb_builds'),
        'hbt_lb_queries': mval(d, 'maze', 'hbt_lb_queries'),
        'hbt_lb_build_seconds': mval(d, 'maze', 'hbt_lb_build_seconds'),
        'hbt_lb_query_seconds': mval(d, 'maze', 'hbt_lb_query_seconds'),
        'gpu_maze_calls': mval(d, 'maze', 'gpu_maze_calls'),
        'gpu_maze_success': mval(d, 'maze', 'gpu_maze_success'),
        'gpu_maze_fallback': mval(d, 'maze', 'gpu_maze_fallback'),
        'gpu_maze_timeout': mval(d, 'maze', 'gpu_maze_timeout'),
        'gpu_maze_oom': mval(d, 'maze', 'gpu_maze_oom'),
        'gpu_maze_build_seconds': mval(d, 'maze', 'gpu_maze_build_seconds'),
        'gpu_maze_transfer_seconds': mval(d, 'maze', 'gpu_maze_transfer_seconds'),
        'gpu_maze_compute_seconds': mval(d, 'maze', 'gpu_maze_compute_seconds'),
        'gpu_maze_backtrack_seconds': mval(d, 'maze', 'gpu_maze_backtrack_seconds'),
        'gpu_maze_rounds': mval(d, 'maze', 'gpu_maze_rounds'),
    }

def main():
    rows = []
    for arm in ARMS:
        adir = ROOT / 'runs' / arm
        if not adir.exists(): continue
        rounds = sorted([int(p.name[1:]) for p in adir.iterdir() if p.is_dir() and p.name.startswith('r')])
        for r in rounds:
            for case in CASES:
                d = load_stats(arm, r, case)
                if d is not None:
                    rows.append(row_for(arm, r, case, d))
    if rows:
        keys = list(rows[0].keys())
        with open(ROOT / 'summary_all.csv', 'w', newline='') as f:
            w = csv.DictWriter(f, fieldnames=keys)
            w.writeheader(); w.writerows(rows)
    # round totals
    round_totals = []
    grouped = defaultdict(list)
    for row in rows:
        grouped[(row['arm'], row['round'])].append(row)
    for (arm, r), rs in sorted(grouped.items()):
        total = {'arm': arm, 'round': r, 'cases': len(rs)}
        for k in ['routing_total_seconds', 'process_wall_seconds', 'wirelength_um', 'vias', 'hbt',
                  'stage4_seconds', 'stage4_completion_seconds', 'stage4_strict_completion_seconds',
                  'stage4_compute_wall_seconds', 'stage4_commit_wall_seconds', 'stage4_cleanup_seconds',
                  'stage4_maze_thread_seconds', 'stage4_validation_thread_seconds',
                  'stage4_batch_conflicts', 'stage4_reject_hbt', 'stage4_reject_landing',
                  'stage4_reject_wire_via', 'stage4_spread_reordered',
                  'maze_select_thread_seconds', 'maze_setup_thread_seconds', 'maze_seed_thread_seconds',
                  'maze_search_thread_seconds', 'maze_validate_thread_seconds', 'maze_retry_thread_seconds',
                  'maze_thread_seconds_sum', 'maze_active_grow_wall_seconds', 'hbt_lb_build_seconds', 'hbt_lb_query_seconds',
                  'hbt_lb_queries', 'gpu_maze_calls', 'gpu_maze_success', 'gpu_maze_fallback',
                  'gpu_maze_timeout', 'gpu_maze_build_seconds', 'gpu_maze_transfer_seconds',
                  'gpu_maze_compute_seconds', 'gpu_maze_backtrack_seconds']:
            total[k] = sum(float(x.get(k, 0)) for x in rs)
        total['all_success'] = all(x['status'] == 'SUCCESS' for x in rs)
        total['unrouted_nets'] = sum(x['unrouted_nets'] for x in rs)
        total['wire_overflow'] = sum(x['wire_overflow'] for x in rs)
        total['via_capacity_overflow'] = sum(x['via_capacity_overflow'] for x in rs)
        total['hbt_capacity_overflow'] = sum(x['hbt_capacity_overflow'] for x in rs)
        total['validation_failures'] = sum(x['validation_failures'] for x in rs)
        round_totals.append(total)
    if round_totals:
        keys = list(round_totals[0].keys())
        with open(ROOT / 'summary_round_totals.csv', 'w', newline='') as f:
            w = csv.DictWriter(f, fieldnames=keys)
            w.writeheader(); w.writerows(round_totals)
    # arm summary with medians
    arm_summary = {}
    for arm in ARMS:
        arm_rows = [x for x in rows if x['arm'] == arm]
        if not arm_rows: continue
        rounds = sorted(set(x['round'] for x in arm_rows))
        totals = [t for t in round_totals if t['arm'] == arm]
        rec = {'rounds': rounds, 'n_cases': len(set(x['case'] for x in arm_rows)),
               'all_success': all(t['all_success'] for t in totals)}
        for key in ['routing_total_seconds', 'wirelength_um', 'vias', 'hbt', 'stage4_seconds',
                    'stage4_strict_completion_seconds', 'stage4_compute_wall_seconds',
                    'stage4_cleanup_seconds', 'stage4_batch_conflicts', 'stage4_reject_hbt',
                    'stage4_reject_wire_via', 'gpu_maze_calls', 'gpu_maze_success',
                    'gpu_maze_fallback', 'gpu_maze_timeout', 'hbt_lb_queries']:
            vals = [float(t[key]) for t in totals]
            rec[key + '_per_round'] = vals
            rec[key + '_median'] = statistics.median(vals) if vals else 0
            rec[key + '_min'] = min(vals) if vals else 0
            rec[key + '_max'] = max(vals) if vals else 0
        # per-case medians
        cases = {}
        for case in CASES:
            cr = [x for x in arm_rows if x['case'] == case]
            if not cr: continue
            cases[case] = {}
            for key in ['routing_total_seconds', 'wirelength_um', 'vias', 'hbt',
                        'stage4_seconds', 'stage4_cleanup_seconds', 'stage4_batch_conflicts']:
                vals = [float(x[key]) for x in cr]
                cases[case][key + '_median'] = statistics.median(vals)
                cases[case][key + '_values'] = vals
        rec['cases'] = cases
        arm_summary[arm] = rec
    json.dump(arm_summary, open(ROOT / 'summary_arm_stats.json', 'w'), indent=2)
    # replay verification summary
    replay = {}
    for case in ['aes', 'bp', 'ariane', 'jpegencode']:
        p = ROOT / 'replay' / case / 'replay.csv'
        if not p.exists(): continue
        rrows = list(csv.DictReader(open(p)))
        bytask = defaultdict(dict)
        for r in rrows: bytask[r['task']][r['mode']] = r
        modes = ['cpu_astar', 'cpu_astar_lb', 'gpu_full', 'gpu_local', 'dijkstra']
        crec = {'tasks': len(bytask), 'modes': {}}
        for m in modes:
            mrs = [bytask[t][m] for t in bytask if m in bytask[t]]
            if not mrs: continue
            mismatches = 0
            for t, md in bytask.items():
                base = md.get('dijkstra')
                r = md.get(m)
                if not base or not r: mismatches += 1; continue
                if base['reachable'] != r['reachable']: mismatches += 1; continue
                if base['reachable'] == '1':
                    c1, c2 = float(r['cost']), float(base['cost'])
                    if abs(c1 - c2) > 1e-6 * max(1, abs(c2)): mismatches += 1
                if m.startswith('gpu') and r['converged'] != '1': mismatches += 1
            crec['modes'][m] = {
                'tasks': len(mrs),
                'cost_or_reachability_mismatches': mismatches,
                'expanded_total': sum(float(x['expanded']) for x in mrs),
                'seconds_total': sum(float(x['seconds']) for x in mrs),
                'seconds_max': max(float(x['seconds']) for x in mrs),
                'all_reachable_same': all(
                    bytask[t].get('dijkstra', {}).get('reachable') == bytask[t].get(m, {}).get('reachable')
                    for t in bytask) if len(mrs) == len(bytask) else None,
            }
        replay[case] = crec
    json.dump(replay, open(ROOT / 'replay' / 'replay_summary.json', 'w'), indent=2)
    print('wrote summary files to', ROOT)

if __name__ == '__main__':
    main()
