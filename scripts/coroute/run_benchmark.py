#!/usr/bin/env python3
"""Run one F2F-CoRoute configuration on the seven fair-B benchmarks.

The script is orchestration only: it generates per-case manifests, launches the
C++ router, runs the independent output validator, records process/metrics and
writes compact summaries.  Large routing outputs can live in a temporary work
root; selected/final runs can be copied to a persistent record root.
"""
import argparse
import concurrent.futures
import csv
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import time

CASES = ["aes", "tinyRocket", "ethmac", "mor1kx", "jpegencode", "ariane", "bp"]
ROOT = Path("/home/wanghh/h3d/cu-gr-2")
WORKTREE = Path("/home/wanghh/h3d/cu-gr-2")
FAIR = ROOT / "result-3/finaltry_experiment/02_fairness/manifests_h3d_array"
VALIDATOR = WORKTREE / "scripts/paper4/validate_output.py"
SMALL_FILES = [
    "routing_statistics.json", "unrouted_nets.tsv", "process.json", "audit.json",
    "validation.json", "run.log", "time.log", "coroute_exchange_instances.jsonl"
]


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def summarize_case(case, out_dir, stats, validation):
    top = {}
    stats = stats or {}
    top["case"] = case
    top["status"] = stats.get("status", "PROCESS_ERROR")
    top["exit_code"] = validation.get("exit_code") if validation else None
    top["gr_wirelength_um"] = stats.get("gr_wirelength_um")
    top["gr_via_count"] = stats.get("gr_via_count")
    top["used_hbt"] = stats.get("used_hbt")
    top["routing_total_seconds"] = stats.get("routing_total_seconds")
    top["routing_wall_seconds"] = stats.get("routing_wall_seconds")
    top["process_wall_seconds"] = stats.get("process_wall_seconds")
    top["peak_rss_kb"] = stats.get("peak_rss_kb")
    top["unrouted_nets"] = stats.get("unrouted_nets")
    top["wire_overflow"] = stats.get("wire_overflow")
    top["via_capacity_overflow"] = stats.get("via_capacity_overflow")
    top["hbt_capacity_overflow"] = stats.get("hbt_capacity_overflow")
    top["coroute_stage1_seconds"] = stats.get("coroute_stage1_seconds")
    top["coroute_stage2_seconds"] = stats.get("coroute_stage2_seconds")
    top["coroute_stage3_seconds"] = stats.get("coroute_stage3_seconds")
    top["coroute_stage4_subtree_seconds"] = stats.get("coroute_stage4_subtree_seconds")
    top["coroute_stage2"] = stats.get("coroute_stage2")
    top["coroute_stage3"] = stats.get("coroute_stage3")
    top["fst_accepted"] = stats.get("fst_accepted")
    top["fst_attempted"] = stats.get("fst_attempted")
    top["fst_wire_saved"] = stats.get("fst_wire_saved")
    top["fst_cost_saved"] = stats.get("fst_cost_saved")
    top["fst_window_expansions"] = stats.get("fst_window_expansions")
    top["fst_unbounded_fallbacks"] = stats.get("fst_unbounded_fallbacks")
    top["fst_failure_bounds_used"] = stats.get("fst_failure_bounds_used")
    top["reconnect_attempted"] = stats.get("reconnect_attempted")
    top["reconnect_accepted"] = stats.get("reconnect_accepted")
    top["reconnect_reused_base_edges"] = stats.get("reconnect_reused_base_edges")
    top["reconnect_maze_expansions"] = stats.get("reconnect_maze_expansions")
    top["reconnect_feedback_retries"] = stats.get("reconnect_feedback_retries")
    top["reconnect_window_expansions"] = stats.get("reconnect_window_expansions")
    top["reconnect_unbounded_fallbacks"] = stats.get("reconnect_unbounded_fallbacks")
    top["reconnect_failure_bounds_used"] = stats.get("reconnect_failure_bounds_used")
    top["reconnect_wire_saved"] = stats.get("reconnect_wire_saved")
    top["coroute_feedback_events"] = stats.get("coroute_feedback_events")
    top["coroute_model_loaded"] = stats.get("coroute_model_loaded")
    top["coroute_model_active"] = stats.get("coroute_model_active")
    top["coroute_model_kind"] = stats.get("coroute_model_kind")
    top["coroute_model_calls"] = stats.get("coroute_model_calls")
    top["coroute_model_seconds"] = stats.get("coroute_model_seconds")
    top["final_topology_retention_rate"] = stats.get("final_topology_retention_rate")
    top["coroute_final_methods"] = stats.get("coroute_final_methods")
    top["validation"] = validation
    return top


def run_case(case, binary, manifest_path, out_dir, record_dir, threads, workdir, keep_full,
             extra_env):
    if out_dir.exists():
        shutil.rmtree(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    record_dir.mkdir(parents=True, exist_ok=True)
    cmd = [str(binary), "-native", str(manifest_path), "-output", str(out_dir),
           "-threads", str(threads)]
    env = dict(os.environ)
    env.update(extra_env or {})
    started = time.monotonic()
    time_log = record_dir / "time.log"
    with open(record_dir / "run.log", "w") as log:
        proc = subprocess.run(["/usr/bin/time", "-f", "%e %M", "-o", str(time_log), *cmd],
                              cwd=str(workdir), stdout=log, stderr=subprocess.STDOUT, env=env)
    wall = time.monotonic() - started
    stats_path = out_dir / "routing_statistics.json"
    stats = json.loads(stats_path.read_text()) if stats_path.exists() else {}
    # Independent structural/resource validation.
    val_path = record_dir / "validation.json"
    validation = {"exit_code": proc.returncode, "status": "PROCESS_ERROR", "errors": []}
    if stats_path.exists():
        vproc = subprocess.run([sys.executable, str(VALIDATOR), str(manifest_path), str(out_dir)],
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        try:
            vjson = json.loads(vproc.stdout)
            validation = {
                "exit_code": vproc.returncode,
                "status": vjson.get("status", "UNKNOWN"),
                "errors": vjson.get("errors", []),
                "components": vjson.get("components"),
                "nets": vjson.get("nets"),
                "hbt_sites": vjson.get("hbt_sites"),
            }
        except Exception:
            validation = {"exit_code": vproc.returncode, "status": "VALIDATION_PARSE_ERROR",
                          "errors": [vproc.stdout[-2000:]]}
        val_path.write_text(json.dumps(validation, indent=2) + "\n")
    process = {
        "case": case, "status": stats.get("status", "PROCESS_ERROR"),
        "exit_code": proc.returncode, "wall_seconds": wall,
        "routing_total_seconds": stats.get("routing_total_seconds"),
        "command": cmd, "threads": threads, "workdir": str(workdir),
        "binary_sha256": sha256(binary), "manifest_sha256": sha256(manifest_path),
        "keep_full": keep_full,
    }
    (record_dir / "process.json").write_text(json.dumps(process, indent=2) + "\n")
    audit = summarize_case(case, out_dir, stats, validation)
    audit["validation_stderr_tail"] = ""
    (record_dir / "audit.json").write_text(json.dumps(audit, indent=2) + "\n")
    # Copy small artifacts.  Large manifests/guides are copied only for
    # full-output (final) runs; every run records the manifest SHA256.
    for name in SMALL_FILES:
        src = out_dir / name if name in ("routing_statistics.json",
                                         "unrouted_nets.tsv",
                                         "coroute_exchange_instances.jsonl") else record_dir / name
        if src.exists() and src.resolve() != (record_dir / name).resolve():
            shutil.copyfile(src, record_dir / name)
    if keep_full:
        shutil.copyfile(manifest_path, record_dir / "manifest.json")
        for name in ["config.json", "top.guide", "bottom.guide", "hbt_assignment.tsv",
                     "components.jsonl", "route_edges.tsv", "net_methods.tsv"]:
            src = out_dir / name
            if src.exists():
                shutil.copyfile(src, record_dir / name)
    return audit


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--config", type=Path, required=True,
                        help="JSON file with optional coroute and manifest_overrides objects")
    parser.add_argument("--work-root", type=Path, required=True)
    parser.add_argument("--record-root", type=Path, required=True)
    parser.add_argument("--cases", nargs="+", default=CASES, choices=CASES)
    parser.add_argument("--jobs", type=int, default=7)
    parser.add_argument("--threads", type=int, default=1)
    parser.add_argument("--workdir", type=Path, default=Path("/home/wanghh/h3d/cu-gr-2/run-paper4"))
    parser.add_argument("--keep-full", action="store_true")
    parser.add_argument("--training-dir", type=Path, default=None,
                        help="If set, attach per-case training_path under this directory")
    parser.add_argument("--binary-label", default="")
    args = parser.parse_args()
    args.work_root = args.work_root.resolve()
    args.record_root = args.record_root.resolve()
    args.config = args.config.resolve()
    if args.training_dir is not None:
        args.training_dir = args.training_dir.resolve()
    cfg = json.loads(args.config.read_text())
    coroute = cfg.get("coroute")
    coroute_by_case = cfg.get("coroute_by_case", {})
    overrides = cfg.get("manifest_overrides", {})
    if args.work_root.exists():
        shutil.rmtree(args.work_root)
    args.work_root.mkdir(parents=True)
    args.record_root.mkdir(parents=True, exist_ok=True)
    # Reuse manifests and outputs already present in record root only if
    # explicitly selected? Always rebuild deterministic per-case manifest.
    jobs = []
    for case in args.cases:
        manifest = json.loads((FAIR / case / "manifest.json").read_text())
        manifest.update(overrides)
        if coroute is not None:
            co = dict(coroute)
            if case in coroute_by_case:
                co.update(coroute_by_case[case])
            if args.training_dir is not None and co.get("training_path"):
                args.training_dir.mkdir(parents=True, exist_ok=True)
                co["training_path"] = str(args.training_dir / f"{case}.jsonl")
            elif co.get("training_path") == "auto":
                co.pop("training_path", None)
            manifest["coroute"] = co
        elif "coroute" in manifest:
            del manifest["coroute"]
        case_rec = args.record_root / case
        case_rec.mkdir(parents=True, exist_ok=True)
        case_work = args.work_root / case
        case_work.mkdir(parents=True, exist_ok=True)
        manifest_path = case_work / "manifest.json"
        manifest_path.write_text(json.dumps(manifest, indent=2) + "\n")
        out_dir = case_work / "output"
        out_dir.mkdir(parents=True, exist_ok=True)
        jobs.append((case, manifest_path, out_dir, case_rec))
    rows = []
    started = time.monotonic()
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as pool:
        futs = {}
        for case, manifest_path, out_dir, case_rec in jobs:
            futs[pool.submit(run_case, case, args.binary.resolve(), manifest_path, out_dir,
                             case_rec, args.threads, args.workdir, args.keep_full, {})] = case
        for fut in concurrent.futures.as_completed(futs):
            case = futs[fut]
            try:
                rows.append(fut.result())
            except Exception as exc:
                rows.append({"case": case, "status": "ORCHESTRATION_ERROR",
                             "error": str(exc)})
    wall = time.monotonic() - started
    rows.sort(key=lambda r: CASES.index(r["case"]))
    def total(key):
        vals = [r.get(key) for r in rows if isinstance(r.get(key), (int, float))]
        return sum(vals)
    summary = {
        "binary": str(args.binary.resolve()),
        "binary_sha256": sha256(args.binary.resolve()),
        "config_path": str(args.config.resolve()),
        "config": cfg,
        "binary_label": args.binary_label,
        "threads": args.threads,
        "jobs": args.jobs,
        "wall_seconds": wall,
        "cases": rows,
        "totals": {
            "gr_wirelength_um": total("gr_wirelength_um"),
            "gr_via_count": total("gr_via_count"),
            "used_hbt": total("used_hbt"),
            "routing_total_seconds": total("routing_total_seconds"),
            "process_wall_seconds": total("process_wall_seconds"),
            "coroute_stage1_seconds": total("coroute_stage1_seconds"),
            "coroute_stage2_seconds": total("coroute_stage2_seconds"),
            "coroute_stage3_seconds": total("coroute_stage3_seconds"),
            "coroute_stage4_subtree_seconds": total("coroute_stage4_subtree_seconds"),
        },
        "all_success": all(r.get("status") == "SUCCESS" and
                           (r.get("validation") or {}).get("status") == "PASSED" and
                           r.get("unrouted_nets") == 0 and
                           r.get("wire_overflow") == 0 and
                           r.get("via_capacity_overflow") == 0 and
                           r.get("hbt_capacity_overflow") == 0 for r in rows),
    }
    (args.record_root / "summary.json").write_text(json.dumps(summary, indent=2) + "\n")
    with (args.record_root / "summary.csv").open("w", newline="") as f:
        fields = ["case", "status", "gr_wirelength_um", "gr_via_count", "used_hbt",
                  "routing_total_seconds", "process_wall_seconds",
                  "coroute_stage2_seconds", "coroute_stage3_seconds",
                  "coroute_stage4_subtree_seconds", "unrouted_nets",
                  "wire_overflow", "via_capacity_overflow", "hbt_capacity_overflow"]
        w = csv.DictWriter(f, fieldnames=fields)
        w.writeheader()
        for r in rows:
            w.writerow({k: r.get(k) for k in fields})
    md = ["# F2F-CoRoute benchmark summary", "",
          f"- binary: `{summary['binary']}`",
          f"- config: `{summary['config_path']}`",
          f"- threads={args.threads}, jobs={args.jobs}, wall={wall:.3f}s, all_success={summary['all_success']}", "",
          "| case | status | WL (um) | vias | HBT | GR RT (s) | proc wall (s) | stage2 (s) | stage3 (s) | stage4 (s) | validation |",
          "|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---|"]
    for r in rows:
        v = (r.get("validation") or {}).get("status", "NA")
        md.append(f"| {r['case']} | {r.get('status')} | {r.get('gr_wirelength_um')} | {r.get('gr_via_count')} | {r.get('used_hbt')} | {r.get('routing_total_seconds')} | {r.get('process_wall_seconds')} | {r.get('coroute_stage2_seconds')} | {r.get('coroute_stage3_seconds')} | {r.get('coroute_stage4_subtree_seconds')} | {v} |")
    t = summary["totals"]
    md += ["", f"- totals: WL={t['gr_wirelength_um']}, vias={t['gr_via_count']}, HBT={t['used_hbt']}, GR RT={t['routing_total_seconds']} s, proc wall={t['process_wall_seconds']} s"]
    (args.record_root / "summary.md").write_text("\n".join(md) + "\n")
    print(json.dumps({"all_success": summary["all_success"], "totals": t,
                      "wall_seconds": wall}, indent=2))
    return 0 if summary["all_success"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
