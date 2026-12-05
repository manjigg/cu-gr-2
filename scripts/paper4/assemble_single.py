#!/usr/bin/env python3
"""Assemble the single-thread fast candidate from preserved run directories.

All seven cases are `-threads 1`.  Six use the serial fast schedule already
validated in `paper4detail/fastfinal`; bp uses the local PatternRoute pass
with the 2048-site fallback (bp_lp6).  Each case is hardlinked from the run
that produced its result; the selection record captures the source root so no
result is silently substituted.

Timing is reported on one metric: `router_wall_s` is
`routing_total_seconds` when the run records it, otherwise
`routing_wall_seconds`, otherwise `process_wall_seconds - guide_output_seconds`.
The older serial `global_routing_seconds` module sum is kept in `module_s`
for reference but is not used for comparisons because it omits the walls of
phases that are timed separately (local PatternRoute pass, pre-Stage-3
fallback).
"""
import json
import os
import shutil
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / "result-3/paper4/singlebest"
CASES = ["aes", "tinyRocket", "ethmac", "mor1kx", "jpegencode", "ariane", "bp"]
SOURCES = {
    "aes": ("result-3/paper4/fast2_small/aes", "serial fast, Stage 1 2.5 s"),
    "tinyRocket": ("result-3/paper4/fast2_small/tinyRocket", "serial fast, Stage 1 4.5 s"),
    "ethmac": ("result-3/paper4/fast2_small/ethmac", "serial fast, Stage 1 4.0 s"),
    "mor1kx": ("result-3/paper4/fast2_small/mor1kx", "serial fast, Stage 1 12.5 s"),
    "jpegencode": ("result-3/paper4/fast2_large/jpegencode", "serial fast, Stage 1 40.0 s"),
    "ariane": ("result-3/paper4/fast2b_large/ariane", "serial fast, Stage 1 30.0 s"),
    "bp": ("result-3/paper4/prefb/bp_lp6",
           "local PatternRoute pass + 60 s cross-die Stage 1 + 250 s Stage 3, "
           "2048-site 16-pin fallback and 90 s repair"),
}


def link(source, target):
    target.mkdir(parents=True, exist_ok=True)
    for item in source.iterdir():
        destination = target / item.name
        if destination.exists():
            continue
        if item.is_dir():
            shutil.copytree(item, destination, copy_function=os.link)
        else:
            destination.hardlink_to(item)


def router_wall(stats):
    for key in ("routing_total_seconds", "routing_wall_seconds"):
        if stats.get(key) is not None:
            return stats[key]
    if stats.get("process_wall_seconds") is not None:
        return stats["process_wall_seconds"] - (stats.get("guide_output_seconds") or 0.0)
    return None


def main():
    if OUT.exists() and any(OUT.iterdir()):
        raise SystemExit(f"Refusing to overwrite nonempty {OUT}")
    selection = {}
    rows = []
    for case in CASES:
        root, note = SOURCES[case]
        source = ROOT / root
        stats_path = source / "output/routing_statistics.json"
        if not stats_path.exists():
            raise SystemExit(f"Missing fast global result for {case}: {stats_path}")
        link(source, OUT / case)
        stats = json.loads(stats_path.read_text())
        metrics = stats.get("metrics") or {}
        wall = router_wall(stats)
        stage1 = stats.get("stage1_seconds") or 0.0
        stage2 = stats.get("stage2_seconds") or 0.0
        stage3 = stats.get("stage3_seconds") or 0.0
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
            "stage1_s": stage1,
            "stage2_s": stage2,
            "stage3_s": stage3,
            "local_pattern_s": stats.get("local_pattern_seconds"),
            "pre_stage3_fallback_s": stats.get("pre_stage3_fallback_seconds"),
            "peak_rss_kb": stats.get("peak_rss_kb"),
        }
        rows.append(row)
        selection[case] = {
            "source_root": root,
            "threads": 1,
            "note": note,
            "status": stats.get("status"),
            "router_wall_seconds": wall,
            "module_seconds": stats.get("global_routing_seconds"),
            "process_wall_seconds": stats.get("process_wall_seconds"),
            "unrouted_nets": stats.get("unrouted_nets"),
            "wire_overflow": stats.get("wire_overflow"),
            "used_hbt": stats.get("used_hbt"),
            "wirelength_um": metrics.get("wirelength_um"),
        }
    (OUT / "selection.json").write_text(json.dumps(selection, indent=2) + "\n")

    fields = ["benchmark", "status", "gr_wl_um", "gr_vias", "new_hbts",
              "wire_overflow", "unrouted", "hbt_conflict", "module_s",
              "router_wall_s", "process_wall_s", "stage1_s", "stage2_s",
              "stage3_s", "local_pattern_s", "pre_stage3_fallback_s",
              "peak_rss_kb"]
    import csv
    with (OUT / "summary.csv").open("w", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=fields)
        writer.writeheader()
        writer.writerows(rows)
    with (OUT / "summary.md").open("w") as stream:
        stream.write("# Single-thread fast candidate\n\n")
        stream.write("All cases `-threads 1`.  `router_wall_s` excludes guide "
                     "output and input import; `module_s` is the legacy serial "
                     "module sum (omits separately timed phase walls).\n\n")
        stream.write("| Benchmark | Status | GR WL (um) | HBT | Overflow | Unrouted | "
                     "Module (s) | Router wall (s) | Process (s) |\n")
        stream.write("| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |\n")
        for row in rows:
            def f(value, digits=1):
                return "" if value is None else f"{value:.{digits}f}"
            stream.write(
                f"| {row['benchmark']} | {row['status']} | {f(row['gr_wl_um'])} | "
                f"{row['new_hbts']} | {f(row['wire_overflow'], 0)} | {row['unrouted']} | "
                f"{f(row['module_s'])} | {f(row['router_wall_s'])} | "
                f"{f(row['process_wall_s'])} |\n")
        total_wall = sum((row["router_wall_s"] or 0.0) for row in rows)
        total_proc = sum((row["process_wall_s"] or 0.0) for row in rows)
        stream.write(f"| **Total** | | | | | | | **{total_wall:.1f}** | "
                     f"**{total_proc:.1f}** |\n")
    with (OUT / "stage_runtime.csv").open("w", newline="") as stream:
        writer = csv.writer(stream)
        writer.writerow(["benchmark", "stage1_s", "stage2_s", "stage3_s",
                         "local_pattern_s", "pre_stage3_fallback_s",
                         "router_wall_s", "process_wall_s"])
        for row in rows:
            writer.writerow([row["benchmark"], row["stage1_s"], row["stage2_s"],
                             row["stage3_s"], row["local_pattern_s"],
                             row["pre_stage3_fallback_s"], row["router_wall_s"],
                             row["process_wall_s"]])
    print(json.dumps(selection, indent=2))
    print(f"total router wall {total_wall:.2f} s, process {total_proc:.2f} s")


if __name__ == "__main__":
    main()
