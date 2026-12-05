#!/usr/bin/env python3
"""Summarize the second single-thread candidate (dense maze + demand mirror).

The seven runs live directly in `result-3/paper4/singlefast_v2/<case>`; this
script writes `selection.json`, `summary.csv`, `summary.md` and
`stage_runtime.csv` from their routing statistics.  Timing is reported as
router wall (`routing_total_seconds` when present, else
`routing_wall_seconds`, else process wall minus guide output) and as process
wall.  The legacy serial module sum is kept only for reference.
"""
import csv
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / "result-3/paper4/singlefast_v2"
CASES = ["aes", "tinyRocket", "ethmac", "mor1kx", "jpegencode", "ariane", "bp"]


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
        stats = json.loads((OUT / case / "output/routing_statistics.json").read_text())
        manifest = json.loads((OUT / case / "manifest.json").read_text())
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
        }
        rows.append(row)
        selection[case] = {
            "run_root": f"result-3/paper4/singlefast_v2/{case}",
            "threads": 1,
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
        stream.write("# Single-thread candidate v2 (dense maze, demand mirror)\n\n")
        stream.write("All cases `-threads 1`.  `router_wall_s` excludes guide "
                     "output and input import; `module_s` is the legacy serial "
                     "module sum (omits separately timed phase walls).\n\n")
        stream.write("| Benchmark | Status | GR WL (um) | HBT | Overflow | Unrouted | "
                     "Module (s) | Router wall (s) | Process (s) | Stage1 (s) | Stage3 (s) |\n")
        stream.write("| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |\n")
        for row in rows:
            def f(value, digits=1):
                return "" if value is None else f"{value:.{digits}f}"
            stream.write(
                f"| {row['benchmark']} | {row['status']} | {f(row['gr_wl_um'])} | "
                f"{row['new_hbts']} | {f(row['wire_overflow'], 0)} | {row['unrouted']} | "
                f"{f(row['module_s'])} | {f(row['router_wall_s'])} | "
                f"{f(row['process_wall_s'])} | {f(row['stage1_s'])} | {f(row['stage3_s'])} |\n")
        total_wall = sum((row["router_wall_s"] or 0.0) for row in rows)
        total_proc = sum((row["process_wall_s"] or 0.0) for row in rows)
        stream.write(f"| **Total** | | | | | | | **{total_wall:.1f}** | "
                     f"**{total_proc:.1f}** | | |\n")
    with (OUT / "stage_runtime.csv").open("w", newline="") as stream:
        writer = csv.writer(stream)
        writer.writerow(["benchmark", "stage1_s", "stage2_s", "stage3_s",
                         "local_pattern_s", "router_wall_s", "process_wall_s",
                         "maze_expansions"])
        for row in rows:
            writer.writerow([row["benchmark"], row["stage1_s"], row["stage2_s"],
                             row["stage3_s"], row["local_pattern_s"],
                             row["router_wall_s"], row["process_wall_s"],
                             row["maze_expansions"]])
    print(json.dumps(selection, indent=2))
    print(f"total router wall {total_wall:.2f} s, process {total_proc:.2f} s")


if __name__ == "__main__":
    main()
