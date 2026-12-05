#!/usr/bin/env python3
"""Assemble the seven-case single-thread detailed reports for summary/provenance.

Sources are the per-case detail runs that validate the exact guides selected
by `result-3/paper4/singlebest`: five serial-fast cases from the fast detail
root, ariane from the seed-1 retry, bp from the bp_lp6 run.
"""
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / "result-3/paper4detail/singlebest"
SOURCES = {
    "aes": "result-3/paper4detail/fastfinal/aes",
    "tinyRocket": "result-3/paper4detail/fastfinal/tinyRocket",
    "ethmac": "result-3/paper4detail/fastfinal/ethmac",
    "mor1kx": "result-3/paper4detail/fastfinal/mor1kx",
    "jpegencode": "result-3/paper4detail/fastfinal/jpegencode",
    "ariane": "result-3/paper4detail/fast2b_large/ariane_seed1",
    "bp": "result-3/paper4detail/bp_lp6/bp",
}
FILES = ("report.json", "guide_provenance.json", "plan.json", "joint_geometry.json")


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    selection = {}
    for case, relative in SOURCES.items():
        source = ROOT / relative
        report = source / "report.json"
        target = OUT / case
        target.mkdir(parents=True, exist_ok=True)
        if not report.exists():
            selection[case] = {"source": relative, "status": "MISSING"}
            continue
        for name in FILES:
            item = source / name
            if item.exists():
                destination = target / name
                if destination.exists():
                    destination.unlink()
                destination.hardlink_to(item)
        data = json.loads(report.read_text())
        selection[case] = {
            "source": relative,
            "passed": data.get("passed"),
            "joint_connectivity": data.get("joint_connectivity"),
            "detail_wall_seconds": data.get("detail_wall_seconds"),
        }
    (OUT / "selection.json").write_text(json.dumps(selection, indent=2) + "\n")
    print(json.dumps(selection, indent=2))


if __name__ == "__main__":
    main()
