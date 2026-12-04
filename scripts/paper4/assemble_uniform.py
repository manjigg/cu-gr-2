#!/usr/bin/env python3
"""Assemble the uniform 8-thread global candidate.

Stage 1 uses 8 threads with a budget one quarter of the serial fast run;
Stage 3 is the unchanged serial path.  The six new runs were launched from
the preserved final manifests through the fast probe helper; this script
hardlinks them into the summary/provenance root.
"""
import json
import os
from pathlib import Path
import shutil

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / "result-3/paper4/uniform8"
SOURCES = {
    "aes": "aes_fast_t8_scaled",
    "tinyRocket": "tiny_fast_t8_scaled",
    "ethmac": "ethmac_fast_t8_scaled",
    "mor1kx": "mor_fast_t8_scaled",
    "jpegencode": "jpeg_fast_t8_scaled",
    "ariane": "ariane_fast_t8_scaled",
    "bp": "bp_t8_s3serial",
}


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    selection = {}
    for case, name in SOURCES.items():
        source = ROOT / "result-3/paper4/parallel8" / name
        stats_path = source / "output/routing_statistics.json"
        if not stats_path.exists():
            raise SystemExit(f"Missing uniform global result for {case}")
        target = OUT / case
        target.mkdir(parents=True, exist_ok=True)
        for item in source.iterdir():
            destination = target / item.name
            if destination.exists():
                continue
            if item.is_dir():
                shutil.copytree(item, destination, copy_function=os.link)
            else:
                destination.hardlink_to(item)
        stats = json.loads(stats_path.read_text())
        selection[case] = {
            "source": f"result-3/paper4/parallel8/{name}",
            "threads": stats.get("thread_count"),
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
