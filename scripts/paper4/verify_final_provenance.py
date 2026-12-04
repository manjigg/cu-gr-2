#!/usr/bin/env python3
"""Verify final global stats and the guide hashes used by detailed routing."""
import argparse
import csv
import hashlib
import json
from pathlib import Path

CASES = ["aes", "tinyRocket", "ethmac", "mor1kx", "jpegencode", "ariane", "bp"]


def sha256(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("global_root", type=Path)
    parser.add_argument("detail_root", type=Path)
    parser.add_argument("--reference", type=Path,
                        default=Path("result-3/paper4/reference_h3d.csv"))
    args = parser.parse_args()
    reference = {row["benchmark"]: row for row in csv.DictReader(args.reference.open())}
    rows = {}
    errors = []
    for case in CASES:
        stats_path = args.global_root / case / "output" / "routing_statistics.json"
        detail_dir = args.detail_root / case
        report_path = detail_dir / "report.json"
        prov_path = detail_dir / "guide_provenance.json"
        if not stats_path.exists():
            rows[case] = {"status": "MISSING"}
            errors.append(case + ": global statistics missing")
            continue
        stats = json.loads(stats_path.read_text())
        row = {
            "status": stats.get("status"),
            "unrouted_nets": stats.get("unrouted_nets"),
            "wire_overflow": stats.get("wire_overflow"),
            "used_hbt": stats.get("used_hbt"),
            "ref_hbts": int(reference[case]["hbts"]),
        }
        if row["status"] != "SUCCESS" or row["unrouted_nets"] or row["wire_overflow"]:
            errors.append(case + ": selected global source is not complete")
        if row["used_hbt"] is None or row["used_hbt"] >= row["ref_hbts"]:
            errors.append(case + ": HBT count is not below the reference")
        if report_path.exists() and prov_path.exists():
            report = json.loads(report_path.read_text())
            prov = json.loads(prov_path.read_text())
            row["detail_passed"] = report.get("passed")
            row["joint_connectivity"] = report.get("joint_connectivity")
            row["detail_wl_um"] = ((report.get("top", {}).get("wirelength_um") or 0)
                                   + (report.get("bottom", {}).get("wirelength_um") or 0))
            row["detail_vias"] = ((report.get("top", {}).get("via_count") or 0)
                                  + (report.get("bottom", {}).get("via_count") or 0))
            row["detail_drc"] = ((report.get("top", {}).get("drc") or 0)
                                 + (report.get("bottom", {}).get("drc") or 0))
            row["provenance_match"] = {}
            for name, expected in prov.get("sha256", {}).items():
                final_file = args.global_root / case / "output" / name
                source_file = Path(prov.get("source", "")) / name
                match = (final_file.exists() and source_file.exists()
                         and sha256(final_file) == expected == sha256(source_file))
                row["provenance_match"][name] = match
                if not match:
                    errors.append(f"{case}: provenance mismatch for {name}")
            if not report.get("passed"):
                errors.append(case + ": detailed routing did not pass")
        else:
            row["detail_passed"] = None
            errors.append(case + ": detailed report missing")
        rows[case] = row
    result = {"status": "PASSED" if not errors else "FAILED", "errors": errors, "cases": rows}
    (args.detail_root / "final_provenance_check.json").write_text(json.dumps(result, indent=2) + "\n")
    print(json.dumps(result, indent=2))
    return 0 if not errors else 1


if __name__ == "__main__":
    raise SystemExit(main())
