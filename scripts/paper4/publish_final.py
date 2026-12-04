#!/usr/bin/env python3
"""Publish the size-based final candidate.

Portal width is a finite candidate-search budget: 32 for designs with at most
100,000 global nets, 16 for larger designs (to preserve Stage 1 throughput).
All other weights, DPs, stages, fallback and validation settings are identical.
"""
import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

CASES = ["aes", "tinyRocket", "ethmac", "mor1kx", "jpegencode", "ariane", "bp"]
THRESHOLD = 100000


def load(root, case):
    path = root / case / "output" / "routing_statistics.json"
    if not path.exists():
        return None
    stats = json.loads(path.read_text())
    metrics = stats.get("metrics") or {}
    return {
        "source": str(root),
        "portal_width": 32 if int(stats.get("total_nets", 0)) <= THRESHOLD else 16,
        "status": stats.get("status"),
        "total_nets": stats.get("total_nets"),
        "unrouted_nets": stats.get("unrouted_nets"),
        "wire_overflow": stats.get("wire_overflow"),
        "gr_wirelength_um": metrics.get("wirelength_um"),
        "gr_via_count": metrics.get("via_count"),
        "used_hbt": stats.get("used_hbt"),
        "global_routing_seconds": stats.get("global_routing_seconds"),
        "process_wall_seconds": stats.get("process_wall_seconds"),
        "peak_rss_kb": stats.get("peak_rss_kb"),
        "stage1_seconds": stats.get("stage1_seconds"),
        "stage2_seconds": stats.get("stage2_seconds"),
        "stage3_seconds": stats.get("stage3_seconds"),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("round32", type=Path)
    parser.add_argument("round16", type=Path)
    parser.add_argument("final", type=Path)
    parser.add_argument("--binary", type=Path, required=True)
    args = parser.parse_args()
    selected = {}
    for case in CASES:
        a = load(args.round32, case)
        b = load(args.round16, case)
        candidates = [candidate for candidate in (a, b) if candidate is not None]
        if not candidates:
            raise SystemExit(f"No completed source for {case}")
        expected = 32 if int(candidates[0]["total_nets"]) <= THRESHOLD else 16
        matching = [candidate for candidate in candidates
                    if candidate["portal_width"] == expected]
        if not matching:
            raise SystemExit(f"No source with policy width {expected} for {case}")
        chosen = matching[0]
        if chosen["status"] != "SUCCESS" or chosen["unrouted_nets"] or chosen["wire_overflow"]:
            raise SystemExit(f"Selected source is not complete for {case}: {chosen}")
        selected[case] = chosen
        source = args.round32 if chosen is a else args.round16
        target = args.final / case
        if target.exists():
            shutil.rmtree(target)
        shutil.copytree(source / case, target, copy_function=os.link)
    args.final.mkdir(parents=True, exist_ok=True)
    selection = {
        "algorithm": "F2F-JDAG",
        "policy": "routable CUGR weights; portal width 32 for <=100000 global nets, otherwise 16; identical DP/stages/fallback/validation; per-design stage budgets are search limits recorded in each manifest and config",
        "weights": {"wire_um": 1.0, "via": 1.0, "hbt": 4.0, "congestion": 1.0, "overflow": 1.0},
        "git_commit": os.popen("git rev-parse HEAD").read().strip(),
        "binary": str(args.binary),
        "binary_sha256": hashlib.sha256(args.binary.read_bytes()).hexdigest(),
        "cases": selected,
    }
    assembly_path = args.round16 / "assembly.json"
    if assembly_path.exists():
        selection["large_assembly"] = json.loads(assembly_path.read_text())
    (args.final / "final_selection.json").write_text(json.dumps(selection, indent=2) + "\n")
    # Summaries must cover all seven selected cases, not one partial round.
    here = Path(__file__).resolve().parent
    for script in ("summarize_global.py", "summarize_modules.py"):
        subprocess.run([sys.executable, str(here / script), str(args.final)], check=True)
    print(json.dumps(selection, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
