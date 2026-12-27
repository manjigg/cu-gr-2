#!/usr/bin/env python3
"""Sequential F2F-CoRoute experiment campaign (paired repeats + ablations)."""
import json
from pathlib import Path
import subprocess
import sys
import time

ROOT = Path("/home/wanghh/h3d/cu-gr-2/result-3/f2f-coroute-v2")
SCRIPT = Path("/home/wanghh/h3d/cu-gr-2/scripts/coroute/run_benchmark.py")
BINARY = Path("/home/wanghh/h3d/cu-gr-2/build-gpu/route")
WORK = Path("/dev/shm/f2f_campaign_work")
LOG = ROOT / "campaign.log"
STATUS = ROOT / "campaign_status.json"
ALL = ["aes", "tinyRocket", "ethmac", "mor1kx", "jpegencode", "ariane", "bp"]
SUB = ["aes", "mor1kx", "bp"]

plan = [
    ("baseline/repeats/R1", "A0_baseline", ALL),
    ("repeats/A7_R1", "A7_full_no_ml", ALL),
    ("baseline/repeats/R2", "A0_baseline", ALL),
    ("repeats/A7_R2", "A7_full_no_ml", ALL),
    ("baseline/repeats/R3", "A0_baseline", ALL),
    ("repeats/A7_R3", "A7_full_no_ml", ALL),
    ("ablation/A_resource_only", "A_resource_only", ALL),
    ("ablation/A1_dual_forest", "A1_dual_forest", ALL),
    ("ablation/A1_dual_only_no_landing", "A1_dual_only_no_landing", SUB),
    ("ablation/A2_high_order_hbt", "A2_high_order_hbt", ALL),
    ("ablation/A3_die_borrowing", "A3_die_borrowing", ALL),
    ("ablation/A4_joint_assignment", "A4_joint_assignment", ALL),
    ("ablation/A5_rank_dual_pruning", "A5_rank_dual_pruning", ALL),
    ("ablation/A6_subtree_refinement", "A6_subtree_refinement", ALL),
    ("ablation/A8_learned_ranking", "A8_learned_ranking", ALL),
    ("ablation/A9_hgnn", "A9_hgnn", ALL),
    ("ablation/off_dual_forest", "off_dual_forest", SUB),
    ("ablation/off_high_order_hbt", "off_high_order_hbt", SUB),
    ("ablation/off_die_borrowing", "off_die_borrowing", SUB),
    ("ablation/off_joint_assignment", "off_joint_assignment", SUB),
    ("ablation/off_rank_compression", "off_rank_compression", SUB),
    ("ablation/off_dual_pruning", "off_dual_pruning", SUB),
    ("ablation/off_subtree_refinement", "off_subtree_refinement", SUB),
    ("ablation/off_landing_access", "off_landing_access", SUB),
    ("ablation/off_synergy", "off_synergy", SUB),
    ("ablation/off_local_reuse", "off_local_reuse", SUB),
    ("ablation/off_incremental_reconnect", "off_incremental_reconnect", SUB),
    ("ablation/off_failure_expansion", "off_failure_expansion", SUB),
    ("ablation/off_feedback", "off_feedback", SUB),
]

status = {"started": time.strftime("%F %T"), "done": [], "failed": []}
if STATUS.exists():
    try:
        old = json.loads(STATUS.read_text())
        if old.get("started"): status = old
    except Exception:
        pass
STATUS.write_text(json.dumps(status, indent=2) + "\n")

def log(message):
    line = f"[{time.strftime('%F %T')}] {message}"
    print(line, flush=True)
    with LOG.open("a") as f:
        f.write(line + "\n")

with LOG.open("a") as f:
    f.write(f"\n=== campaign start {time.strftime('%F %T')} ===\n")

for record_rel, config_name, cases in plan:
    if record_rel in status["done"]:
        log(f"skip already done {record_rel}")
        continue
    record = ROOT / record_rel
    config = ROOT / "configs" / f"{config_name}.json"
    if not config.exists():
        log(f"MISSING config {config}")
        status["failed"].append({"name": record_rel, "reason": "missing config"})
        STATUS.write_text(json.dumps(status, indent=2) + "\n")
        continue
    if record.exists():
        # keep previous? for fresh campaign, remove summary only to rerun cleanly
        import shutil
        shutil.rmtree(record, ignore_errors=True)
    started = time.monotonic()
    log(f"START {record_rel} config={config_name} cases={','.join(cases)}")
    cmd = [sys.executable, str(SCRIPT), "--binary", str(BINARY), "--config", str(config),
           "--work-root", str(WORK), "--record-root", str(record),
           "--cases", *cases, "--jobs", "7", "--threads", "1"]
    proc = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    elapsed = time.monotonic() - started
    (record / "campaign_run.log").write_text(proc.stdout)
    ok = proc.returncode == 0
    summary = {}
    if (record / "summary.json").exists():
        summary = json.loads((record / "summary.json").read_text())
    entry = {"name": record_rel, "config": config_name, "cases": cases,
             "elapsed": elapsed, "returncode": proc.returncode,
             "all_success": summary.get("all_success"),
             "totals": summary.get("totals"), "wall_seconds": summary.get("wall_seconds")}
    if ok:
        status["done"].append(record_rel)
        log(f"DONE {record_rel} elapsed={elapsed:.1f}s totals={summary.get('totals')} ok={summary.get('all_success')}")
    else:
        status["failed"].append(entry)
        log(f"FAILED {record_rel} rc={proc.returncode} elapsed={elapsed:.1f}s output={proc.stdout[-500:]}")
    STATUS.write_text(json.dumps(status, indent=2) + "\n")

status["finished"] = time.strftime("%F %T")
STATUS.write_text(json.dumps(status, indent=2) + "\n")
log("CAMPAIGN FINISHED")
