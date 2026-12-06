#!/usr/bin/env python3
"""Assemble the Stage-1 10 s cap single-thread candidate.

The four designs whose validated Stage-1 budgets are already below 10 s are
reused unchanged from the spare-aware candidate; jpegencode, ariane and bp
use the 10 s replay runs.  This script builds
`result-3/paper4/singlefast_cap10` with hard links to the selected manifests
and output files (no data is copied) and writes the selection and runtime
summaries from the router statistics.

Timing is router wall (`routing_total_seconds` when present, else
`routing_wall_seconds`, else process wall minus guide output).  The legacy
serial module sum is kept for reference only.
"""
import csv
import json
import os
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / "result-3/paper4/singlefast_cap10"
CASES = ["aes", "tinyRocket", "ethmac", "mor1kx", "jpegencode", "ariane", "bp"]
SOURCES = {
    "aes": ROOT / "result-3/paper4/singlefast_spare/aes",
    "tinyRocket": ROOT / "result-3/paper4/singlefast_spare/tinyRocket",
    "ethmac": ROOT / "result-3/paper4/singlefast_spare/ethmac",
    "mor1kx": ROOT / "result-3/paper4/singlefast_spare/mor1kx",
    "jpegencode": ROOT / "result-3/paper4/seedtune/jpegencode_s10",
    "ariane": ROOT / "result-3/paper4/seedtune/ariane_s10",
    "bp": ROOT / "result-3/paper4/seedtune/bp_s10c",
}


def link_file(src, dst):
    dst.parent.mkdir(parents=True, exist_ok=True)
    if dst.exists():
        if dst.stat().st_ino == src.stat().st_ino:
            return
        raise SystemExit(f"Refusing to replace existing {dst}")
    os.link(src, dst)


def router_wall(stats):
    for key in ("routing_total_seconds", "routing_wall_seconds"):
        if stats.get(key) is not None:
            return stats[key]
    if stats.get("process_wall_seconds") is not None:
        return stats["process_wall_seconds"] - (stats.get("guide_output_seconds") or 0.0)
    return None


def main():
    selection = {}
    rows = []
    for case in CASES:
        src = SOURCES[case]
        dst = OUT / case
        link_file(src / "manifest.json", dst / "manifest.json")
        for path in sorted((src / "output").iterdir()):
            if path.is_file():
                link_file(path, dst / "output" / path.name)
        stats = json.loads((src / "output/routing_statistics.json").read_text())
        manifest = json.loads((src / "manifest.json").read_text())
        metrics = stats.get("metrics") or {}
        wall = router_wall(stats)
        row = {
            "benchmark": case,
            "status": stats.get("status"),
            "gr_wl_um": metrics.get("wirelength_um"),
            "gr_vias": metrics.get("via_count"),
            "new_hbts": stats.get("used_hbt"),
            "wire_overflow": stats.get("wire_overflow"),
            "unrouted": stats.get("unrouted_nets"),
            "hbt_conflict": stats.get("hbt_conflict_count"),
            "module_s": stats.get("global_routing_seconds"),
            "router_wall_s": wall,
            "process_wall_s": stats.get("process_wall_seconds"),
            "stage1_s": stats.get("stage1_seconds"),
            "stage2_s": stats.get("stage2_seconds"),
            "stage3_s": stats.get("stage3_seconds"),
            "local_pattern_s": stats.get("local_pattern_seconds"),
            "maze_expansions": stats.get("maze_expansions"),
            "mirror_mismatches": stats.get("used_mirror_mismatches"),
            "stage1_budget_s": manifest.get("seed_seconds"),
            "stage3_budget_s": manifest.get("jdag_stage3_seconds"),
            "source": str(src.relative_to(ROOT)),
        }
        rows.append(row)
        selection[case] = {
            "run_root": str(src.relative_to(ROOT)),
            "threads": stats.get("thread_count"),
            "stage1_budget_s": manifest.get("seed_seconds"),
            "stage3_budget_s": manifest.get("jdag_stage3_seconds"),
            "status": stats.get("status"),
            "router_wall_seconds": wall,
            "process_wall_seconds": stats.get("process_wall_seconds"),
            "module_seconds": stats.get("global_routing_seconds"),
            "unrouted_nets": stats.get("unrouted_nets"),
            "wire_overflow": stats.get("wire_overflow"),
            "used_hbt": stats.get("used_hbt"),
            "wirelength_um": metrics.get("wirelength_um"),
        }
    (OUT / "selection.json").write_text(json.dumps(selection, indent=2) + "\n")
    fields = list(rows[0].keys())
    with (OUT / "summary.csv").open("w", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=fields)
        writer.writeheader()
        writer.writerows(rows)
    with (OUT / "summary.md").open("w") as stream:
        stream.write("# Single-thread candidate (Stage-1 10 s cap)\n\n")
        stream.write("All cases `-threads 1`.  `router_wall_s` excludes guide "
                     "output and input import; `module_s` is the legacy serial "
                     "module sum (omits separately timed phase walls).  The "
                     "four smaller designs keep their validated budgets.\n\n")
        stream.write("| Benchmark | Status | Stage1 budget (s) | GR WL (um) | HBT | "
                     "Overflow | Unrouted | Module (s) | Router wall (s) | Process (s) | "
                     "Stage1 (s) | Stage3 (s) |\n")
        stream.write("| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | "
                     "---: | ---: | ---: |\n")
        for row in rows:
            def f(value, digits=1):
                return "" if value is None else f"{value:.{digits}f}"
            stream.write(
                f"| {row['benchmark']} | {row['status']} | {f(row['stage1_budget_s'])} | "
                f"{f(row['gr_wl_um'])} | {row['new_hbts']} | {f(row['wire_overflow'], 0)} | "
                f"{row['unrouted']} | {f(row['module_s'])} | {f(row['router_wall_s'])} | "
                f"{f(row['process_wall_s'])} | {f(row['stage1_s'])} | {f(row['stage3_s'])} |\n")
        total_wall = sum((row["router_wall_s"] or 0.0) for row in rows)
        total_proc = sum((row["process_wall_s"] or 0.0) for row in rows)
        stream.write(f"| **Total** | | | | | | | | **{total_wall:.1f}** | "
                     f"**{total_proc:.1f}** | | |\n")
    with (OUT / "stage_runtime.csv").open("w", newline="") as stream:
        writer = csv.writer(stream)
        writer.writerow(["benchmark", "stage1_s", "stage2_s", "stage3_s",
                         "local_pattern_s", "router_wall_s", "process_wall_s",
                         "maze_expansions", "stage1_budget_s", "source"])
        for row in rows:
            writer.writerow([row["benchmark"], row["stage1_s"], row["stage2_s"],
                             row["stage3_s"], row["local_pattern_s"],
                             row["router_wall_s"], row["process_wall_s"],
                             row["maze_expansions"], row["stage1_budget_s"],
                             row["source"]])
    print(json.dumps(selection, indent=2))
    print(f"total router wall {total_wall:.2f} s, process {total_proc:.2f} s")


if __name__ == "__main__":
    main()
