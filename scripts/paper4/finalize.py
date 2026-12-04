#!/usr/bin/env python3
"""Publish the selected global round into result-3/paper4/final."""
import argparse
import json
import os
import shutil
from pathlib import Path

CASES = ["aes", "tinyRocket", "ethmac", "mor1kx", "jpegencode", "ariane", "bp"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("round_root", type=Path)
    parser.add_argument("final_root", type=Path)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--selection-note", required=True)
    args = parser.parse_args()
    rows = {}
    for case in CASES:
        stats_path = args.round_root / case / "output" / "routing_statistics.json"
        if not stats_path.exists():
            raise SystemExit(f"Missing {stats_path}")
        stats = json.loads(stats_path.read_text())
        if stats.get("status") != "SUCCESS" or stats.get("unrouted_nets") or stats.get("wire_overflow"):
            raise SystemExit(f"Selected round is not complete for {case}: {stats.get('status')}")
        rows[case] = {
            "status": stats.get("status"),
            "unrouted": stats.get("unrouted_nets"),
            "wire_overflow": stats.get("wire_overflow"),
            "gr_wirelength_um": (stats.get("metrics") or {}).get("wirelength_um"),
            "gr_via_count": (stats.get("metrics") or {}).get("via_count"),
            "used_hbt": stats.get("used_hbt"),
            "global_routing_seconds": stats.get("global_routing_seconds"),
            "process_wall_seconds": stats.get("process_wall_seconds"),
            "peak_rss_kb": stats.get("peak_rss_kb"),
            "stage1_seconds": stats.get("stage1_seconds"),
            "stage2_seconds": stats.get("stage2_seconds"),
            "stage3_seconds": stats.get("stage3_seconds"),
        }
    args.final_root.mkdir(parents=True, exist_ok=True)
    for case in CASES:
        target = args.final_root / case
        if target.exists():
            shutil.rmtree(target)
        shutil.copytree(args.round_root / case, target, copy_function=os.link)
    selection = {
        "selected_round": str(args.round_root),
        "algorithm": "F2F-JDAG",
        "git_commit": os.popen("git rev-parse HEAD").read().strip(),
        "binary": str(args.binary),
        "binary_sha256": __import__("hashlib").sha256(args.binary.read_bytes()).hexdigest(),
        "note": args.selection_note,
        "cases": rows,
    }
    (args.final_root / "final_selection.json").write_text(json.dumps(selection, indent=2) + "\n")
    shutil.copyfile(args.round_root / "summary.md", args.final_root / "summary.md")
    shutil.copyfile(args.round_root / "summary.csv", args.final_root / "summary.csv")
    shutil.copyfile(args.round_root / "stage_runtime.csv", args.final_root / "stage_runtime.csv")
    print(json.dumps(selection, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
