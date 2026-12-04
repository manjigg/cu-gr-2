#!/usr/bin/env python3
"""Assemble the seven-case fast candidate from preserved run directories.

The fast table keeps the published final untouched.  Each case is hardlinked
from the run that produced its validated global result; the selection record
captures the thread count and the source root so no result is silently
substituted.
"""
import json
import os
from pathlib import Path
import shutil

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / "result-3/paper4/fastfinal"
SOURCES = {
    "aes": ("result-3/paper4/fast2_small", 1, "serial fast, Stage 1 2.5 s"),
    "tinyRocket": ("result-3/paper4/fast2_small", 1, "serial fast, Stage 1 4.5 s"),
    "ethmac": ("result-3/paper4/fast2_small", 1, "serial fast, Stage 1 4.0 s"),
    "mor1kx": ("result-3/paper4/fast2_small", 1, "serial fast, Stage 1 12.5 s"),
    "jpegencode": ("result-3/paper4/fast2_large", 1, "serial fast, Stage 1 40.0 s"),
    "ariane": ("result-3/paper4/fast2b_large", 1, "serial fast, Stage 1 30.0 s"),
    "bp": ("result-3/paper4/parallel8/bp_t8_s3serial", 8,
           "parallel Stage 1 120 s, serial Stage 3 250 s"),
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


def main():
    if OUT.exists() and any(OUT.iterdir()):
        raise SystemExit(f"Refusing to overwrite nonempty {OUT}")
    selection = {}
    for case, (root, threads, note) in SOURCES.items():
        source = ROOT / root / case
        if not source.exists():
            # The parallel bp run was launched directly into a single-case root.
            source = ROOT / root
        stats_path = source / "output/routing_statistics.json"
        if not stats_path.exists():
            raise SystemExit(f"Missing fast global result for {case}: {stats_path}")
        target = OUT / case
        link(source, target)
        stats = json.loads(stats_path.read_text())
        selection[case] = {
            "source_root": root,
            "threads": threads,
            "note": note,
            "status": stats.get("status"),
            "gr_seconds": stats.get("global_routing_seconds"),
            "unrouted_nets": stats.get("unrouted_nets"),
            "wire_overflow": stats.get("wire_overflow"),
            "used_hbt": stats.get("used_hbt"),
            "wirelength_um": (stats.get("metrics") or {}).get("wirelength_um"),
        }
    (OUT / "selection.json").write_text(json.dumps(selection, indent=2) + "\n")
    print(json.dumps(selection, indent=2))


if __name__ == "__main__":
    main()
