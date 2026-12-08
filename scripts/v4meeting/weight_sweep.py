#!/usr/bin/env python3
"""H1: uniform HBT/Via weight sweep on the B0 configuration.

For mor1kx, ethmac and bp, patch only weights.hbt (0,0.5,1,2,4,8,16) and
weights.via (0.5,1.5,2 with hbt=4), rerun the B0 manifest with the same
binary/threads, and record GR WL, vias, HBT, status, overflow and time.
Outputs go to result-3/v4meeting/hbt_weight/<case>/<tag>/ and the summary
CSV result-3/v4meeting/hbt_weight/hbt_weight_sweep.csv.

Note: the sweep runs while the v4trynext detailed batch occupies most cores;
quality metrics are the primary result, wall times are indicative.
"""
import json
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CASES = ["mor1kx", "ethmac", "bp"]
HBT_WEIGHTS = [0.0, 0.5, 1.0, 2.0, 4.0, 8.0, 16.0]
VIA_WEIGHTS = [0.5, 1.5, 2.0]
BINARY = ROOT / "build-gpu" / "route"
WORKDIR = ROOT / "run-paper4"
GLOBAL = ROOT / "result-3" / "paper4soon" / "gpu_final_half"
OUT = ROOT / "result-3" / "v4meeting" / "hbt_weight"


def run_one(case, tag, weights):
    base = json.loads((GLOBAL / case / "manifest.json").read_text())
    base["weights"].update(weights)
    target = OUT / case / tag
    if target.exists():
        import shutil
        shutil.rmtree(target)
    target.mkdir(parents=True)
    manifest = target / "manifest.json"
    manifest.write_text(json.dumps(base, indent=1) + "\n")
    started = time.monotonic()
    with (target / "run.log").open("w") as log:
        proc = subprocess.run([str(BINARY), "-native", str(manifest),
                               "-output", str(target / "output"),
                               "-threads", "1"],
                              cwd=WORKDIR, stdout=log, stderr=subprocess.STDOUT)
    wall = time.monotonic() - started
    stats_path = target / "output" / "routing_statistics.json"
    stats = json.loads(stats_path.read_text()) if stats_path.exists() else {}
    metrics = stats.get("metrics") or {}
    row = {
        "case": case,
        "tag": tag,
        "hbt_weight": weights.get("hbt", 4.0),
        "via_weight": weights.get("via", 1.0),
        "status": stats.get("status", "PROCESS_ERROR" if proc.returncode else ""),
        "exit_code": proc.returncode,
        "wirelength_um": metrics.get("wirelength_um"),
        "via_count": metrics.get("via_count"),
        "hbt": stats.get("used_hbt"),
        "hbt_assignments": stats.get("hbt_assignments"),
        "unrouted": stats.get("unrouted_nets"),
        "wire_overflow": stats.get("wire_overflow"),
        "via_overflow": stats.get("via_capacity_overflow"),
        "hbt_overflow": stats.get("hbt_capacity_overflow"),
        "routing_total_seconds": stats.get("routing_total_seconds"),
        "maze_seconds": stats.get("maze_seconds"),
        "site_checks": (stats.get("hbt_stats") or {}).get("site_checks"),
        "reject_occupied": (stats.get("hbt_stats") or {}).get("reject_occupied"),
        "reject_spacing": (stats.get("hbt_stats") or {}).get("reject_spacing"),
        "wall_seconds": wall,
        "git_commit": stats.get("git_commit"),
    }
    (target / "process.json").write_text(json.dumps(row, indent=2) + "\n")
    return row


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    rows = []
    for case in CASES:
        for weight in HBT_WEIGHTS:
            tag = f"hbt_{weight:g}"
            rows.append(run_one(case, tag, {"hbt": weight}))
            print(json.dumps(rows[-1])[:160], flush=True)
        for weight in VIA_WEIGHTS:
            tag = f"via_{weight:g}"
            rows.append(run_one(case, tag, {"hbt": 4.0, "via": weight}))
            print(json.dumps(rows[-1])[:160], flush=True)
    fields = list(rows[0])
    with (OUT / "hbt_weight_sweep.csv").open("w") as stream:
        stream.write(",".join(fields) + "\n")
        for row in rows:
            stream.write(",".join("" if row.get(k) is None else str(row.get(k))
                                  for k in fields) + "\n")
    print("SWEEP_DONE", len(rows), "runs")


if __name__ == "__main__":
    sys.exit(main())
