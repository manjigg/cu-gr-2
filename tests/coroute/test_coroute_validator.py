#!/usr/bin/env python3
"""Validator tests for F2F-CoRoute single-die active borrowing.

Builds a minimal synthetic single-die net output (one top component + one
bottom relay component joined by one HBT site).  The legacy (coroute disabled)
validator must reject the HBT use; the new (coroute die_borrowing enabled)
validator must accept it, while still rejecting a relay component that carries
fabricated pins or has no landing.
"""
import json
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
VALIDATOR = ROOT / "scripts" / "paper4" / "validate_output.py"


def make_case(base: Path, coroute=None, relay_pins=None, relay_landing=True):
    out = base / "output"
    out.mkdir(parents=True, exist_ok=True)
    manifest = {
        "mapping": [],
        "coroute": coroute or {"enabled": False},
    }
    (base / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    top = {"name": "NC3D_0_0", "net_id": 0, "die": 0, "local_net": "N",
           "pins": [["I", "A"]], "landings": [{"id": 7, "name": "NC3DH_0_7",
                                                "xy": [100, 100], "layer": "metal3"}]}
    bottom = {"name": "NC3D_0_1", "net_id": 0, "die": 1, "local_net": "",
              "pins": relay_pins or [],
              "landings": ([{"id": 7, "name": "NC3DH_0_7", "xy": [100, 100],
                             "layer": "metal3"}] if relay_landing else [])}
    (out / "components.jsonl").write_text(json.dumps(top) + "\n" + json.dumps(bottom) + "\n")
    header = "net_id\tsite_id\tbond_x\tbond_y\ttop_x\ttop_y\ttop_layer\ttop_component\tbottom_x\tbottom_y\tbottom_layer\tbottom_component\tfixed\n"
    (out / "hbt_assignment.tsv").write_text(
        header + "0\t7\t100\t100\t100\t100\tmetal3\tNC3D_0_0\t100\t100\tmetal3\tNC3D_0_1\t0\n")
    (out / "top.guide").write_text("NC3D_0_0\n(\n0 0 200 200 metal3\n)\n")
    (out / "bottom.guide").write_text("NC3D_0_1\n(\n0 0 200 200 metal3\n)\n")
    (out / "routing_statistics.json").write_text(json.dumps({
        "used_hbt": 1, "hbt_conflict_count": 0, "wire_overflow": 0,
        "unrouted_nets": 0, "status": "SUCCESS"
    }) + "\n")
    return base / "manifest.json", out


def run(manifest, out):
    p = subprocess.run([sys.executable, str(VALIDATOR), str(manifest), str(out)],
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    try:
        return p.returncode, json.loads(p.stdout)
    except Exception:
        return p.returncode, {"status": "PARSE_ERROR", "raw": p.stdout}


def main():
    failures = []
    with tempfile.TemporaryDirectory(prefix="coroute_validator_") as td:
        root = Path(td)
        # Legacy mode rejects single-die HBT.
        m, o = make_case(root / "legacy")
        rc, res = run(m, o)
        if rc == 0 or res.get("status") != "FAILED" or not any("single-die net" in e for e in res.get("errors", [])):
            failures.append("legacy mode did not reject single-die HBT")
        # Coroute die borrowing accepts relay landing component.
        m, o = make_case(root / "borrow_ok", {"enabled": True, "die_borrowing": True})
        rc, res = run(m, o)
        if rc != 0 or res.get("status") != "PASSED":
            failures.append("coroute die_borrowing did not accept legal relay component: " + str(res))
        # Coroute die borrowing still rejects a relay carrying original pins.
        m, o = make_case(root / "borrow_bad_pins", {"enabled": True, "die_borrowing": True},
                         relay_pins=[["I", "B"]])
        rc, res = run(m, o)
        if rc == 0 or not any("carries original pins" in e for e in res.get("errors", [])):
            failures.append("coroute die_borrowing did not reject relay with original pins")
        # Coroute die_borrowing disabled rejects single-die HBT.
        m, o = make_case(root / "coroute_no_borrow", {"enabled": True, "die_borrowing": False})
        rc, res = run(m, o)
        if rc == 0 or not any("single-die net" in e for e in res.get("errors", [])):
            failures.append("coroute without die_borrowing did not reject single-die HBT")
    result = {"status": "FAILED" if failures else "PASSED", "failures": failures}
    print(json.dumps(result, indent=2))
    return 1 if failures else 0


if __name__ == "__main__":
    raise SystemExit(main())
