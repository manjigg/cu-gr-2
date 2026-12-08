#!/usr/bin/env python3
"""Ledger-level resource-model tests for the native F2F-JDAG router.

These tests complement tests/paper4/test_resources.py (black-box fixture
checks).  They enable the router's `resource_probe` diagnostics and verify

  * the ledger equals the sum of the per-net prepared demands (commit/release
    accounting, including rollback after a failed HBT commit),
  * HBT exclusivity/capacity and the spacing check,
  * the Via landing-footprint formula: with a synthetic LEF that carries a
    metal min-area rule the four adjacent planar edges are charged; with the
    provided Nangate LEF (no AREA) the footprint is identically zero,
  * the explicit JDAG rejection of coupled HBT landing footprints,
  * the optional HBT access model does not break legality or accounting.

The synthetic min-area LEF is a *sensitivity fixture*, not a process model.
"""
import json
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
FIXTURES = ROOT / "tests" / "paper4" / "fixtures"
SYNTH = ROOT / "tests" / "v4meeting" / "fixtures"
GENERATED = ROOT / "tests" / "v4meeting" / "generated"
OUTPUT = ROOT / "result-3" / "v4meeting" / "resource_model" / "ledger_cases"
BINARY = ROOT / "build-paper4" / "route"
WORKDIR = ROOT / "run-paper4"

BASE_OPTIONS = {
    "routing_mode": "f2f_jdag",
    "seed_seconds": 20.0,
    "stage_seconds": 10.0,
    "jdag_net_seconds": 2.0,
    "jdag_stage2_rounds": 2,
    "jdag_stage3_rounds": 2,
    "jdag_portal_width": 4,
    "sparse_stride": 2,
    "resource_probe": True,
    "resource_probe_nets": True,
}


def resolve(data):
    for die in data["dies"]:
        for key in ("lef", "def"):
            path = Path(die[key])
            if not path.is_absolute():
                die[key] = str((FIXTURES / path).resolve())
    return data


def write_manifest(name, base, mapping, sites, options=None):
    data = json.loads((FIXTURES / base).read_text())
    resolve(data)
    data.update(BASE_OPTIONS)
    if options:
        data.update(options)
    data["mapping"] = mapping
    data["bonding"]["sites"] = sites
    data["bonding"]["keepouts"] = []
    data["weights"]["overflow"] = data["weights"].get("congestion", 1.0)
    path = GENERATED / (name + ".json")
    path.write_text(json.dumps(data, indent=2) + "\n")
    return path


def run(name, manifest, expect_rc=0):
    out = OUTPUT / name
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    command = [str(BINARY), "-native", str(manifest), "-output", str(out),
               "-threads", "1"]
    proc = subprocess.run(command, cwd=WORKDIR, stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT, text=True)
    stats_path = out / "routing_statistics.json"
    stats = json.loads(stats_path.read_text()) if stats_path.exists() else {}
    ledger = []
    if (out / "resource_ledger.tsv").exists():
        rows = (out / "resource_ledger.tsv").read_text().splitlines()
        header = rows[0].split("\t")
        for line in rows[1:]:
            values = line.split("\t")
            ledger.append(dict(zip(header, values)))
    nets = []
    if (out / "net_resources.jsonl").exists():
        nets = [json.loads(line) for line in
                (out / "net_resources.jsonl").read_text().splitlines()]
    return dict(name=name, proc=proc, stats=stats, ledger=ledger, nets=nets,
                out=out)


def fail(results, name, message):
    results.append({"case": name, "status": "FAILED", "detail": message})
    raise SystemExit(f"FAILED {name}: {message}")


def expect(results, name, condition, message):
    if not condition:
        fail(results, name, message)
    results.append({"case": name, "status": "PASSED", "detail": message})


def main():
    GENERATED.mkdir(parents=True, exist_ok=True)
    OUTPUT.mkdir(parents=True, exist_ok=True)
    results = []
    report = {"cases": [], "checks": results}

    dual = json.loads((FIXTURES / "dual.json").read_text())
    interleaved = json.loads((FIXTURES / "interleaved.json").read_text())
    three_metal = str((FIXTURES / "three-metal.lef").resolve())
    minarea = str((SYNTH / "three-metal-minarea.lef").resolve())

    def dual_sites(count, spacing=None):
        sites = []
        for site in dual["bonding"]["sites"][:count]:
            sites.append({"id": site["id"], "xy": site["xy"],
                          "layers": [["metal3", "metal3"]], "capacity": 1})
        return sites

    # 1. Single-die nets: wire-only routes, zero HBT, zero via.
    single = write_manifest("ledger_single_die", "interleaved.json", [],
                            interleaved["bonding"]["sites"])
    r = run("ledger_single_die", single)
    audit = r["stats"].get("resource_audit", {})
    expect(results, "single_die_status", r["stats"].get("status") == "SUCCESS",
           "single-die routing succeeded")
    expect(results, "single_die_no_hbt", r["stats"].get("used_hbt") == 0,
           "single-die run uses no HBT")
    expect(results, "single_die_ledger_invariant",
           audit.get("ledger_vs_net_sum", {}).get("mismatches") == 0,
           "ledger equals sum of prepared demands")
    expect(results, "single_die_wire_positive",
           audit.get("wire", {}).get("demand", 0) > 0,
           "wire demand is positive")
    expect(results, "single_die_via_zero",
           audit.get("via", {}).get("demand", 0) == 0,
           "no via demand in a wire-only fixture")
    report["cases"].append({"case": "single_die", "audit": audit,
                            "nets": r["nets"]})

    # 2. Two cross-die nets, two sites in one GCell: distinct exclusive sites.
    mapping = [{"top": {"net": "A"}, "bottom": {"net": "A"}},
               {"top": {"net": "B"}, "bottom": {"net": "B"}}]
    two = write_manifest("ledger_two_nets", "dual.json", mapping,
                         dual_sites(2))
    data = json.loads(two.read_text())
    for die in data["dies"]:
        die["lef"] = three_metal
    two.write_text(json.dumps(data, indent=2) + "\n")
    r = run("ledger_two_nets", two)
    audit = r["stats"].get("resource_audit", {})
    hbt = [row for row in r["ledger"] if row["type"] == "HBT"]
    vias = [row for row in r["ledger"] if row["type"] == "VIA"]
    expect(results, "two_nets_distinct_sites",
           r["stats"].get("used_hbt") == 2 and len({row["id"] for row in hbt}) == 2,
           "two nets use two distinct HBT sites")
    expect(results, "two_nets_site_exclusive",
           all(float(row["demand"]) == 1 and len(row["owners"].split(",")) == 1
               for row in hbt), "each HBT site has demand 1 and one owner")
    expect(results, "two_nets_via_shared",
           len(vias) == 2 and all(float(row["demand"]) == 2 and
                                  row["owners"] == "0,1" for row in vias),
           "both nets share the two via resources (capacity 2)")
    expect(results, "two_nets_ledger_invariant",
           audit.get("ledger_vs_net_sum", {}).get("mismatches") == 0,
           "ledger equals sum of prepared demands")
    expect(results, "nangate_no_via_footprint",
           audit.get("wire", {}).get("demand", 0) == 0,
           "Nangate LEF has no AREA => via landing footprint is zero")
    report["cases"].append({"case": "two_nets", "audit": audit,
                            "nets": r["nets"]})

    # 3. Spacing conflict: two sites 1000 DBU apart, min_spacing 3000.
    spacing = write_manifest("ledger_spacing", "dual.json", mapping,
                             dual_sites(2))
    data = json.loads(spacing.read_text())
    for die in data["dies"]:
        die["lef"] = three_metal
    data["bonding"]["min_spacing"] = 3000
    spacing.write_text(json.dumps(data, indent=2) + "\n")
    r = run("ledger_spacing", spacing, expect_rc=None)
    audit = r["stats"].get("resource_audit", {})
    expect(results, "spacing_one_hbt",
           r["stats"].get("used_hbt") == 1 and r["stats"].get("unrouted_nets") == 1,
           "spacing conflict admits exactly one of two nets")
    expect(results, "spacing_ledger_invariant",
           audit.get("ledger_vs_net_sum", {}).get("mismatches") == 0,
           "failed commit leaves no ledger residue")
    report["cases"].append({"case": "spacing", "audit": audit,
                            "nets": r["nets"]})

    # 4. HBT exhaustion: one site for two nets, full rollback of the loser.
    exhaust = write_manifest("ledger_exhaustion", "dual.json", mapping,
                             dual_sites(1))
    data = json.loads(exhaust.read_text())
    for die in data["dies"]:
        die["lef"] = three_metal
    exhaust.write_text(json.dumps(data, indent=2) + "\n")
    r = run("ledger_exhaustion", exhaust, expect_rc=None)
    audit = r["stats"].get("resource_audit", {})
    expect(results, "exhaustion_no_double",
           r["stats"].get("used_hbt") == 1 and
           len([row for row in r["ledger"] if row["type"] == "HBT"]) == 1,
           "exhausted site is assigned at most once")
    expect(results, "exhaustion_rollback",
           r["stats"].get("unrouted_nets") == 1 and
           audit.get("ledger_vs_net_sum", {}).get("mismatches") == 0,
           "loser rolled back completely (ledger invariant holds)")
    report["cases"].append({"case": "exhaustion", "audit": audit,
                            "nets": r["nets"]})

    # 5. Via landing footprint activates when the LEF carries a min-area rule.
    minarea_manifest = write_manifest("ledger_via_minarea", "dual.json", mapping,
                                      dual_sites(2))
    data = json.loads(minarea_manifest.read_text())
    for die in data["dies"]:
        die["lef"] = minarea
    minarea_manifest.write_text(json.dumps(data, indent=2) + "\n")
    r = run("ledger_via_minarea", minarea_manifest)
    audit = r["stats"].get("resource_audit", {})
    wire_rows = [row for row in r["ledger"] if row["type"] == "WIRE"]
    expect(results, "via_footprint_active",
           len(wire_rows) >= 4 and
           all(float(row["demand"]) > 0 for row in wire_rows),
           "min-area LEF charges the four adjacent planar resources")
    expect(results, "via_footprint_shared",
           all(row["owners"] == "0,1" for row in wire_rows) and
           audit.get("wire", {}).get("demand", 0) > 0,
           "both nets share the via landing footprint resources")
    expect(results, "via_footprint_invariant",
           audit.get("ledger_vs_net_sum", {}).get("mismatches") == 0,
           "footprint demand is released/committed exactly")
    report["cases"].append({"case": "via_minarea", "audit": audit,
                            "nets": r["nets"]})

    # 6. Coupled HBT landing footprints are rejected by the JDAG flow.
    coupled = write_manifest("ledger_footprint_rejected", "dual.json", mapping,
                             dual_sites(2), {"enable_hbt_footprint": True})
    data = json.loads(coupled.read_text())
    for die in data["dies"]:
        die["lef"] = three_metal
    data["bonding"]["transition_footprints"] = {
        "source": "synthetic-sensitivity-model (NOT real process data)",
        "rules": [{"layers": ["metal3", "metal3"], "reservations": [
            {"die": 0, "layer_offset": 0, "offset": [0, 0],
             "kind": "WIRE", "demand": 0.5}]}]}
    coupled.write_text(json.dumps(data, indent=2) + "\n")
    out = OUTPUT / "ledger_footprint_rejected"
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    proc = subprocess.run([str(BINARY), "-native", str(coupled), "-output",
                           str(out), "-threads", "1"], cwd=WORKDIR,
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          text=True)
    expect(results, "coupled_footprint_rejected",
           proc.returncode != 0 and
           "does not enable coupled landing footprints" in proc.stdout,
           "JDAG explicitly rejects coupled HBT landing footprints")
    report["cases"].append({"case": "footprint_rejected",
                            "returncode": proc.returncode})

    # 7. Optional HBT access model: legal, accounting clean.
    access = write_manifest("ledger_access_model", "dual.json", mapping,
                            dual_sites(2),
                                     {"enable_hbt_access_model": True,
                                      "hbt_access_weight": 1.0})
    data = json.loads(access.read_text())
    for die in data["dies"]:
        die["lef"] = three_metal
    access.write_text(json.dumps(data, indent=2) + "\n")
    r = run("ledger_access_model", access)
    audit = r["stats"].get("resource_audit", {})
    expect(results, "access_model_status",
           r["stats"].get("status") == "SUCCESS",
           "access model run is legal")
    expect(results, "access_model_invariant",
           audit.get("ledger_vs_net_sum", {}).get("mismatches") == 0,
           "access model does not perturb the ledger")
    report["cases"].append({"case": "access_model", "audit": audit,
                            "nets": r["nets"]})

    report["summary"] = {
        "checks": len(results),
        "failed": sum(1 for item in results if item["status"] != "PASSED"),
    }
    (OUTPUT.parent / "ledger_tests.json").write_text(
        json.dumps(report, indent=2) + "\n")
    print(json.dumps(report["summary"], indent=1))
    return 0


if __name__ == "__main__":
    sys.exit(main())
