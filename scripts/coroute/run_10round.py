#!/usr/bin/env python3
"""Run 10 global-routing rounds of the final F2F-CoRoute (A7) configuration.

Each round runs the seven benchmarks in parallel with one thread per benchmark
(same fair-B manifests/config as the formal campaign).  Per-round compact
records are written under result-3/f2f-coroute-v2/10run/runs/; the complete output
of the fastest valid round is kept in /dev/shm/f2f_10run_best and its small
artifacts under 10run/selected/.
"""
import json
import pathlib
import shutil
import subprocess
import sys
import time

ROOT = pathlib.Path("/home/wanghh/h3d/cu-gr-2/result-3/f2f-coroute-v2")
WORKTREE = pathlib.Path("/home/wanghh/h3d/cu-gr-2")
RUNNER = WORKTREE / "scripts/coroute/run_benchmark.py"
BINARY = WORKTREE / "build-gpu/route"
CONFIG = ROOT / "configs/A7_full_no_ml.json"
OUT = ROOT / "10run"
RUNS = OUT / "runs"
WORK = pathlib.Path("/dev/shm/f2f_10run_round")
BEST = pathlib.Path("/dev/shm/f2f_10run_best")
CASES = ["aes", "tinyRocket", "ethmac", "mor1kx", "jpegencode", "ariane", "bp"]


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    shutil.rmtree(RUNS, ignore_errors=True)
    RUNS.mkdir(parents=True, exist_ok=True)
    shutil.rmtree(WORK, ignore_errors=True)
    shutil.rmtree(BEST, ignore_errors=True)
    rows = []
    best = None
    log_path = OUT / "run_10round.log"
    def log(msg):
        line = f"[{time.strftime('%F %T')}] {msg}"
        print(line, flush=True)
        with log_path.open("a") as f:
            f.write(line + "\n")
    log("START 10-round F2F-CoRoute A7 global routing")
    for r in range(1, 11):
        record = RUNS / f"R_r{r}"
        shutil.rmtree(WORK, ignore_errors=True)
        cmd = [sys.executable, str(RUNNER), "--binary", str(BINARY),
               "--config", str(CONFIG), "--work-root", str(WORK),
               "--record-root", str(record), "--jobs", "7", "--threads", "1"]
        started = time.monotonic()
        proc = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        elapsed = time.monotonic() - started
        (record / "runner.log").write_text(proc.stdout)
        summary = {}
        sp = record / "summary.json"
        if sp.exists():
            summary = json.loads(sp.read_text())
        totals = summary.get("totals", {})
        rt_sum = totals.get("routing_total_seconds")
        ok = bool(summary.get("all_success")) and proc.returncode == 0
        row = {"round": f"R_r{r}", "round_no": r, "ok": ok,
               "wall_seconds": summary.get("wall_seconds"),
               "rt_sum": rt_sum,
               "wl_sum": totals.get("gr_wirelength_um"),
               "via_sum": totals.get("gr_via_count"),
               "hbt_sum": totals.get("used_hbt"),
               "stage1_s": totals.get("coroute_stage1_seconds"),
               "stage2_s": totals.get("coroute_stage2_seconds"),
               "stage3_s": totals.get("coroute_stage3_seconds"),
               "stage4_s": totals.get("coroute_stage4_subtree_seconds"),
               "runner_rc": proc.returncode}
        rows.append(row)
        log(f"R_r{r} ok={ok} rt_sum={rt_sum} wall={summary.get('wall_seconds')} "
            f"wl={row['wl_sum']} via={row['via_sum']} hbt={row['hbt_sum']}")
        if ok and rt_sum is not None and (best is None or rt_sum < best["rt_sum"]):
            shutil.rmtree(BEST, ignore_errors=True)
            # Move the complete per-case output tree to the best-round store.
            shutil.move(str(WORK), str(BEST))
            best = dict(row)
            log(f"NEW_BEST R_r{r} rt_sum={rt_sum}")
        # Ensure work is removed before the next round (runner also removes).
        shutil.rmtree(WORK, ignore_errors=True)
    # Persist selected round small artifacts.
    selected = OUT / "selected"
    shutil.rmtree(selected, ignore_errors=True)
    selected.mkdir(parents=True, exist_ok=True)
    if best:
        best_record = RUNS / best["round"]
        for c in CASES:
            dst = selected / c
            (dst).mkdir(parents=True, exist_ok=True)
            src_out = BEST / c / "output"
            for name in ["routing_statistics.json", "config.json", "unrouted_nets.tsv"]:
                p = src_out / name
                if p.exists():
                    shutil.copyfile(p, dst / name)
            # copy compact records
            for name in ["process.json", "audit.json", "validation.json"]:
                p = best_record / c / name
                if p.exists():
                    shutil.copyfile(p, dst / name)
            p = BEST / c / "manifest.json"
            if p.exists():
                shutil.copyfile(p, dst / "manifest.json")
        (selected / "selected_round.json").write_text(json.dumps(best, indent=2) + "\n")
    # Summary JSON/MD.
    (OUT / "10run_summary.json").write_text(json.dumps({"rounds": rows, "best": best}, indent=2) + "\n")
    rt_vals = sorted(r["rt_sum"] for r in rows if r["ok"] and r["rt_sum"] is not None)
    md = ["# F2F-CoRoute (A7 final) 10 轮总体布线", "",
          "- 配置：`configs/A7_full_no_ml.json`；二进制：`build-gpu/route`；公平 B 阵列；每轮 7 case 并行、每 case `-threads 1`。",
          "- 每轮统计来自 `routing_statistics.json`；`RT` 为 7 case `routing_total_seconds` 之和；所有轮次保留，不挑最快轮作为唯一结果。",
          "", "| 轮次 | 合计 RT (s) | wall (s) | WL (µm) | vias | HBT | stage2 (s) | stage3 (s) | stage4 (s) | 状态 |",
          "|---|---:|---:|---:|---:|---:|---:|---:|---:|---|"]
    for r in rows:
        md.append(f"| {r['round']}{'（最快）' if best and r['round']==best['round'] else ''} | "
                  f"{r['rt_sum']:.3f} | {r['wall_seconds']:.2f} | {r['wl_sum']:.1f} | {r['via_sum']} | {r['hbt_sum']} | "
                  f"{r['stage2_s']:.2f} | {r['stage3_s']:.2f} | {r['stage4_s']:.2f} | {'OK' if r['ok'] else 'FAIL'} |")
    if rt_vals:
        md += ["", f"min / median / mean / max = **{rt_vals[0]:.3f} / {rt_vals[len(rt_vals)//2]:.3f} / {sum(rt_vals)/len(rt_vals):.3f} / {rt_vals[-1]:.3f} s**"]
    if best:
        md += ["", f"- 最快轮：**{best['round']}**，合计 RT **{best['rt_sum']:.3f} s**（wall {best['wall_seconds']:.2f} s）；完整输出保存在 `/dev/shm/f2f_10run_best/`，小文件在 `10run/selected/`。",
               "- 详细布线未自动启动（按用户之前的规则等待指令）。"]
    (OUT / "10run_summary.md").write_text("\n".join(md) + "\n")
    log("DONE")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
