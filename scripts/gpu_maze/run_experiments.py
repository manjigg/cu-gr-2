#!/usr/bin/env python3
"""Run Stage4 GPU-maze experiment arms sequentially and archive JSON outputs.

Usage examples:
  python3 scripts/gpu_maze/run_experiments.py --arms baseline --cases all --rounds 1
  python3 scripts/gpu_maze/run_experiments.py --arms baseline,cpu_lb,gpu_full,gpu_local,gpu_hybrid,spread \
      --cases all --rounds 1
  python3 scripts/gpu_maze/run_experiments.py --arms gpu_local --cases bp --rounds 1 --force
"""
import argparse, json, os, shutil, subprocess, sys, time, hashlib
from pathlib import Path

REPO = Path('/home/wanghh/h3d/cu-gr-2')
SRC_ROOT = REPO / 'result-3/timeopt-realization-coroute/GR/selected_R10'
RESULT_ROOT = REPO / 'result-3/gpu-maze-coroute'
WORK_ROOT = Path('/dev/shm/gpu_maze_work/exp')
CASES = ['aes', 'tinyRocket', 'ethmac', 'mor1kx', 'jpegencode', 'ariane', 'bp']

# Arm-specific manifest overrides.  New features are all opt-in.
ARMS = {
    # Conflict-aware batch spreading is now ON by default in the router;
    # the baseline/GPU/LB arms explicitly pin it off to isolate each feature.
    'baseline': {'completion_spread_hbt_conflict': False},
    'cpu_lb': {
        'completion_spread_hbt_conflict': False,
        'jdag_maze_hbt_lb': True,
        'jdag_maze_hbt_lb_min_window_nodes': 200000,
        'jdag_maze_hbt_lb_max_queries': 256,
        'jdag_maze_hbt_lb_block': 16,
    },
    'gpu_full': {
        'completion_spread_hbt_conflict': False,
        'jdag_maze_gpu_maze': True,
        'jdag_maze_gpu_mode': 'full',
        'jdag_maze_gpu_tile': 16,
        'jdag_maze_gpu_min_window_nodes': 50000,
        'jdag_maze_gpu_slice_seconds': 0.02,
        'jdag_maze_gpu_max_calls': 64,
        'jdag_maze_gpu_batch_size': 8,
    },
    'gpu_local': {
        'completion_spread_hbt_conflict': False,
        'jdag_maze_gpu_maze': True,
        'jdag_maze_gpu_mode': 'local',
        'jdag_maze_gpu_tile': 16,
        'jdag_maze_gpu_min_window_nodes': 50000,
        'jdag_maze_gpu_slice_seconds': 0.02,
        'jdag_maze_gpu_max_calls': 64,
        'jdag_maze_gpu_batch_size': 8,
    },
    'gpu_hybrid': {
        'completion_spread_hbt_conflict': False,
        'jdag_maze_gpu_maze': True,
        'jdag_maze_gpu_mode': 'local',
        'jdag_maze_gpu_tile': 16,
        'jdag_maze_gpu_min_window_nodes': 50000,
        'jdag_maze_gpu_slice_seconds': 0.02,
        'jdag_maze_gpu_max_calls': 64,
        'jdag_maze_gpu_batch_size': 8,
        'jdag_maze_hbt_lb': True,
        'jdag_maze_hbt_lb_min_window_nodes': 200000,
        'jdag_maze_hbt_lb_max_queries': 256,
        'jdag_maze_hbt_lb_block': 16,
    },
    'spread': {
        'completion_spread_hbt_conflict': True,
    },
}

def sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for chunk in iter(lambda: f.read(1 << 20), b''):
            h.update(chunk)
    return h.hexdigest()

def summarize(stats, process_wall, route_wall, case, arm, round_idx, manifest_path):
    m = stats.get('maze_sections') or {}
    def g(k, default=0):
        v = stats.get(k, default)
        return v if v is not None else default
    row = {
        'arm': arm, 'round': round_idx, 'case': case,
        'status': stats.get('status'),
        'routing_total_seconds': g('routing_total_seconds', 0.0),
        'process_wall_seconds': g('process_wall_seconds', 0.0),
        'timed_wall_seconds': process_wall,
        'route_wrapper_wall_seconds': route_wall,
        'wirelength_um': g('gr_wirelength_um'),
        'vias': g('gr_via_count'),
        'hbt': g('gr_hbt_count'),
        'total_nets': g('total_nets'), 'routed_nets': g('routed_nets'),
        'unrouted_nets': g('unrouted_nets'),
        'wire_overflow': g('wire_overflow'), 'via_capacity_overflow': g('via_capacity_overflow'),
        'hbt_capacity_overflow': g('hbt_capacity_overflow'),
        'validation_failures': g('validation_failures'),
        'stage4_seconds': g('coroute_stage4_seconds', 0.0),
        'stage4_completion_seconds': g('coroute_stage4_completion_seconds', 0.0),
        'stage4_strict_completion_seconds': g('coroute_stage4_strict_completion_seconds', 0.0),
        'stage4_compute_wall_seconds': g('coroute_stage4_completion_compute_wall_seconds', 0.0),
        'stage4_commit_wall_seconds': g('coroute_stage4_completion_commit_wall_seconds', 0.0),
        'stage4_cleanup_seconds': g('coroute_stage4_completion_cleanup_seconds', 0.0),
        'stage4_maze_thread_seconds': g('coroute_stage4_completion_maze_thread_seconds', 0.0),
        'stage4_validation_thread_seconds': g('coroute_stage4_completion_validation_thread_seconds', 0.0),
        'stage4_batch_conflicts': g('coroute_stage4_completion_batch_conflicts', 0),
        'stage4_reject_hbt': g('coroute_stage4_commit_reject_hbt_exclusive', 0),
        'stage4_reject_landing': g('coroute_stage4_commit_reject_landing_resource', 0),
        'stage4_reject_wire_via': g('coroute_stage4_commit_reject_wire_via_capacity', 0),
        'stage4_reject_other': g('coroute_stage4_commit_reject_other', 0),
        'stage4_spread_reordered_passes': g('coroute_stage4_spread_hbt_conflict_reordered_passes', 0),
        'maze_select_thread_seconds': m.get('select_seconds', 0.0),
        'maze_setup_thread_seconds': m.get('setup_seconds', 0.0),
        'maze_seed_thread_seconds': m.get('seed_seconds', 0.0),
        'maze_search_thread_seconds': m.get('search_seconds', 0.0),
        'maze_validate_thread_seconds': m.get('validate_seconds', 0.0),
        'maze_retry_thread_seconds': m.get('retry_seconds', 0.0),
        'maze_active_grow_wall_seconds': m.get('active_grow_wall_seconds', 0.0),
        'maze_thread_seconds_sum': m.get('thread_seconds_sum', 0.0),
        'maze_passes': m.get('passes', 0),
        'maze_grow_calls': m.get('grow_calls', 0),
        'maze_validate_failures': m.get('validate_failures', 0),
        'hbt_lb_builds': m.get('hbt_lb_builds', 0),
        'hbt_lb_queries': m.get('hbt_lb_queries', 0),
        'hbt_lb_build_seconds': m.get('hbt_lb_build_seconds', 0.0),
        'hbt_lb_query_seconds': m.get('hbt_lb_query_seconds', 0.0),
        'gpu_maze_calls': m.get('gpu_maze_calls', 0),
        'gpu_maze_success': m.get('gpu_maze_success', 0),
        'gpu_maze_fallback': m.get('gpu_maze_fallback', 0),
        'gpu_maze_timeout': m.get('gpu_maze_timeout', 0),
        'gpu_maze_oom': m.get('gpu_maze_oom', 0),
        'gpu_maze_build_seconds': m.get('gpu_maze_build_seconds', 0.0),
        'gpu_maze_transfer_seconds': m.get('gpu_maze_transfer_seconds', 0.0),
        'gpu_maze_compute_seconds': m.get('gpu_maze_compute_seconds', 0.0),
        'gpu_maze_backtrack_seconds': m.get('gpu_maze_backtrack_seconds', 0.0),
        'gpu_maze_rounds': m.get('gpu_maze_rounds', 0),
        'window_buckets': m.get('window_buckets'),
        'max_window_nodes': m.get('max_window_nodes', 0),
        'manifest_sha256': sha256(manifest_path),
    }
    return row

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--arms', default='baseline')
    ap.add_argument('--cases', default='all')
    ap.add_argument('--rounds', type=int, default=1)
    ap.add_argument('--binary', default=str(REPO / 'build-gpu-maze/route'))
    ap.add_argument('--workdir', default=str(REPO / 'run-paper4'))
    ap.add_argument('--threads', type=int, default=1)
    ap.add_argument('--force', action='store_true')
    ap.add_argument('--workroot', default=str(WORK_ROOT))
    args = ap.parse_args()
    work_root = Path(args.workroot)
    arms = [a.strip() for a in args.arms.split(',') if a.strip()]
    cases = CASES if args.cases == 'all' else [c.strip() for c in args.cases.split(',') if c.strip()]
    for arm in arms:
        if arm not in ARMS:
            raise SystemExit(f'unknown arm {arm}')
    (RESULT_ROOT / 'configs').mkdir(parents=True, exist_ok=True)
    with open(RESULT_ROOT / 'configs/arm_overrides.json', 'w') as f:
        json.dump(ARMS, f, indent=2)
    rows = []
    for arm in arms:
        for r in range(1, args.rounds + 1):
            for case in cases:
                tag = f'{arm}/r{r}/{case}'
                rdir = RESULT_ROOT / 'runs' / tag
                wdir = work_root / tag
                if (rdir / 'routing_statistics.json').exists() and not args.force:
                    print(f'SKIP existing {tag}')
                    stats = json.load(open(rdir / 'routing_statistics.json'))
                    rows.append(summarize(stats, 0, 0, case, arm, r, rdir / 'manifest.json'))
                    continue
                rdir.mkdir(parents=True, exist_ok=True)
                if wdir.exists() and args.force:
                    shutil.rmtree(wdir)
                wdir.mkdir(parents=True, exist_ok=True)
                outdir = wdir / 'output'
                if outdir.exists():
                    raise SystemExit(f'work output exists: {outdir} (use new --workroot or remove); refusing overwrite')
                manifest = json.load(open(SRC_ROOT / case / 'manifest.json'))
                manifest.update(ARMS[arm])
                mpath = rdir / 'manifest.json'
                json.dump(manifest, open(mpath, 'w'), indent=2)
                command = [args.binary, '-native', str(mpath), '-output', str(outdir),
                           '-threads', str(args.threads)]
                t0 = time.monotonic()
                logpath = rdir / 'route.log'
                with open(logpath, 'w') as log:
                    proc = subprocess.run(command, cwd=args.workdir, stdout=log,
                                          stderr=subprocess.STDOUT)
                route_wall = time.monotonic() - t0
                stats_src = outdir / 'routing_statistics.json'
                if not stats_src.exists():
                    print(f'FAILED {tag} rc={proc.returncode} (no stats)', flush=True)
                    rows.append({'arm': arm, 'round': r, 'case': case,
                                 'status': 'PROCESS_ERROR', 'routing_total_seconds': 0.0,
                                 'process_wall_seconds': route_wall,
                                 'route_wrapper_wall_seconds': route_wall,
                                 'returncode': proc.returncode})
                    continue
                shutil.copyfile(stats_src, rdir / 'routing_statistics.json')
                if (outdir / 'config.json').exists():
                    shutil.copyfile(outdir / 'config.json', rdir / 'config.json')
                stats = json.load(open(stats_src))
                row = summarize(stats, route_wall, route_wall, case, arm, r, mpath)
                row['returncode'] = proc.returncode
                rows.append(row)
                print(f"DONE {tag} status={row['status']} RT={row['routing_total_seconds']:.3f} "
                      f"WL={row['wirelength_um']} via={row['vias']} hbt={row['hbt']} "
                      f"gpu_calls={row['gpu_maze_calls']} lb_q={row['hbt_lb_queries']} "
                      f"wall={row['route_wrapper_wall_seconds']:.2f}", flush=True)
                # Persist incremental summary.
                with open(RESULT_ROOT / 'summary.jsonl', 'a') as f:
                    f.write(json.dumps(row) + '\n')
    # Write full CSV summary for this invocation.
    import csv
    if rows:
        keys = []
        for row in rows:
            for k in row:
                if k not in keys: keys.append(k)
        outcsv = RESULT_ROOT / f'summary_{"_".join(arms)}_r{args.rounds}.csv'
        with open(outcsv, 'w', newline='') as f:
            w = csv.DictWriter(f, fieldnames=keys)
            w.writeheader()
            for row in rows: w.writerow(row)
        print('wrote', outcsv)

if __name__ == '__main__':
    main()
