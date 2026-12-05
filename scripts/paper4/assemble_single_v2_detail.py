#!/usr/bin/env python3
"""Assemble the v2 single-thread detailed reports.

New DRT runs land directly in `result-3/paper4detail/singlefast_v2/<case>`.
aes is reused from the validated fast report because all four guide/component
hashes are identical; this script hardlinks that report into the same root so
one summarize/provenance pass covers all seven cases.
"""
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / "result-3/paper4detail/singlefast_v2"
REUSED = {
    "aes": "result-3/paper4detail/fastfinal/aes",
}
FILES = ("report.json", "guide_provenance.json", "plan.json", "joint_geometry.json")


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    selection = {}
    for case, relative in REUSED.items():
        source = ROOT / relative
        target = OUT / case
        target.mkdir(parents=True, exist_ok=True)
        if not (source / "report.json").exists():
            selection[case] = {"source": relative, "status": "MISSING"}
            continue
        for name in FILES:
            item = source / name
            if not item.exists():
                continue
            destination = target / name
            if destination.exists():
                destination.unlink()
            destination.hardlink_to(item)
        data = json.loads((source / "report.json").read_text())
        selection[case] = {
            "source": relative,
            "reused": True,
            "passed": data.get("passed"),
            "joint_connectivity": data.get("joint_connectivity"),
            "detail_wall_seconds": data.get("detail_wall_seconds"),
        }
    for case in ("tinyRocket", "ethmac", "mor1kx", "jpegencode", "ariane", "bp"):
        report = OUT / case / "report.json"
        if not report.exists():
            selection[case] = {"source": f"result-3/paper4detail/singlefast_v2/{case}",
                               "status": "MISSING"}
            continue
        data = json.loads(report.read_text())
        selection[case] = {
            "source": f"result-3/paper4detail/singlefast_v2/{case}",
            "reused": False,
            "passed": data.get("passed"),
            "joint_connectivity": data.get("joint_connectivity"),
            "detail_wall_seconds": data.get("detail_wall_seconds"),
        }
    (OUT / "selection.json").write_text(json.dumps(selection, indent=2) + "\n")
    print(json.dumps(selection, indent=2))


if __name__ == "__main__":
    main()
