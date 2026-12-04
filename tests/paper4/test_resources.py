#!/usr/bin/env python3
"""Resource-level correctness tests on small dual-die fixtures.

These are algorithm unit tests, not benchmark experiments.  They exercise
single-die routing, cross-die HBT use, movable cut ports, coincident XY pins,
same-GCell distinct HBT sites, HBT competition, terminal preservation, via
switching, and rollback behaviour.
"""
import csv
import json
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
FIXTURES = Path(__file__).resolve().parent / "fixtures"
GENERATED = Path(__file__).resolve().parent / "generated"
OUTPUT = ROOT / "result-3" / "paper4" / "correctness_tests" / "resource_fixtures"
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
}


def absolute_paths(manifest):
    for die in manifest["dies"]:
        for key in ("lef", "def"):
            path = Path(die[key])
            if not path.is_absolute():
                die[key] = str((FIXTURES / path).resolve())
    return manifest


def make_manifest(name, base, mapping, sites, options=None):
    data = json.loads((FIXTURES / base).read_text())
    absolute_paths(data)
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


def run_case(name, manifest_path, expect_success=True):
    out = OUTPUT / name
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    command = [str(BINARY), "-native", str(manifest_path), "-output", str(out), "-threads", "1"]
    proc = subprocess.run(command, cwd=WORKDIR, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    stats_path = out / "routing_statistics.json"
    stats = json.loads(stats_path.read_text()) if stats_path.exists() else {}
    assignments = []
    if (out / "hbt_assignment.tsv").exists():
        assignments = list(csv.DictReader((out / "hbt_assignment.tsv").open(), delimiter="\t"))
    edges = []
    if (out / "route_edges.tsv").exists():
        edges = list(csv.DictReader((out / "route_edges.tsv").open(), delimiter="\t"))
    return dict(name=name, proc=proc, stats=stats, assignments=assignments, edges=edges, out=out)


def check(condition, message, errors):
    if not condition:
        errors.append(message)


def scenario(scenarios, name, condition, message, errors):
    scenarios.append({"scenario": name, "status": "PASSED" if condition else "FAILED"})
    check(condition, message, errors)


def main():
    GENERATED.mkdir(parents=True, exist_ok=True)
    OUTPUT.mkdir(parents=True, exist_ok=True)
    errors = []
    reports = []
    scenarios = []

    # 1. One cross-die net with one real pin per die.
    portal = json.loads((FIXTURES / "portal-choice.json").read_text())
    portal_manifest = make_manifest("portal_choice", "portal-choice.json",
                                    portal["mapping"], portal["bonding"]["sites"])
    result = run_case("portal_choice", portal_manifest)
    scenario(scenarios, "portal_success",
             result["proc"].returncode == 0 and result["stats"].get("unrouted_nets") == 0,
             "portal_choice did not succeed", errors)
    scenario(scenarios, "portal_single_hbt", len(result["assignments"]) == 1,
             "portal_choice should use one HBT", errors)
    scenario(scenarios, "portal_hbt_edge",
             any(e["type"] == "HBT" for e in result["edges"]),
             "portal_choice has no HBT edge", errors)
    check(result["stats"].get("unrouted_nets") == 0, "portal_choice has unrouted nets", errors)
    reports.append({"case": "portal_choice", "hbt": len(result["assignments"]),
                    "status": result["stats"].get("status")})

    # 2. Cut port L is movable; real pins R on both dies remain.
    mapping = [{"top": {"net": "N", "cut_port": "L"}, "bottom": {"net": "N", "cut_port": "L"}}]
    interleaved = json.loads((FIXTURES / "interleaved.json").read_text())
    cut_manifest = make_manifest("interleaved_cut", "interleaved.json", mapping,
                                 interleaved["bonding"]["sites"])
    result = run_case("interleaved_cut", cut_manifest)
    scenario(scenarios, "cut_port_movable",
             result["proc"].returncode == 0 and len(result["assignments"]) >= 1
             and result["stats"].get("unrouted_nets") == 0,
             "interleaved_cut did not route through a movable cut port", errors)
    check(len(result["assignments"]) >= 1, "interleaved_cut used no HBT", errors)
    check(result["stats"].get("unrouted_nets") == 0, "interleaved_cut has unrouted nets", errors)
    reports.append({"case": "interleaved_cut", "hbt": len(result["assignments"]),
                    "status": result["stats"].get("status")})

    # 3. Four real terminals, two of which project to different dies.
    all_manifest = make_manifest("interleaved_all", "interleaved.json",
                                 interleaved["mapping"], interleaved["bonding"]["sites"])
    result = run_case("interleaved_all", all_manifest)
    scenario(scenarios, "coincident_xy_terminals",
             result["proc"].returncode == 0 and len(result["assignments"]) >= 1
             and result["stats"].get("unrouted_nets") == 0,
             "interleaved_all did not preserve coincident-XY terminals", errors)
    check(len(result["assignments"]) >= 1, "interleaved_all used no HBT", errors)
    check(result["stats"].get("unrouted_nets") == 0, "interleaved_all has unrouted nets", errors)
    reports.append({"case": "interleaved_all", "hbt": len(result["assignments"]),
                    "status": result["stats"].get("status")})

    # 4. No mapping: the same local net on each die is single-die and must not
    #    use any HBT.  Two-pin single-die nets exercise ordinary via/wire routing.
    single_manifest = make_manifest("single_die", "interleaved.json", [],
                                    interleaved["bonding"]["sites"])
    result = run_case("single_die", single_manifest)
    check(result["proc"].returncode == 0, "single_die did not succeed", errors)
    scenario(scenarios, "single_die_no_hbt", len(result["assignments"]) == 0,
             "single_die used an HBT", errors)
    scenario(scenarios, "single_die_no_crossing",
             all(e["d0"] == e["d1"] for e in result["edges"]), "single_die crossed dies", errors)
    check(result["stats"].get("unrouted_nets") == 0, "single_die has unrouted nets", errors)
    reports.append({"case": "single_die", "hbt": 0, "status": result["stats"].get("status")})

    # 5. Two cross-die nets compete for three HBT sites.  Both must be routed
    #    with distinct physical sites.
    dual = json.loads((FIXTURES / "dual.json").read_text())
    # The three-metal fixture is not used here; use the full LEF with metal7.
    dual["dies"][0]["lef"] = str((FIXTURES / "three-metal.lef").resolve())
    dual["dies"][1]["lef"] = str((FIXTURES / "three-metal.lef").resolve())
    absolute_paths(dual)
    sites = dual["bonding"]["sites"]
    for site in sites:
        site["layers"] = [["metal3", "metal3"]]
    dual_mapping = [{"top": {"net": "A"}, "bottom": {"net": "A"}},
                    {"top": {"net": "B"}, "bottom": {"net": "B"}}]
    competition = make_manifest("two_nets_compete", "dual.json", dual_mapping, sites[:2])
    # make_manifest re-reads dual.json; overwrite the LEF paths and layers.
    data = json.loads(competition.read_text())
    data["dies"][0]["lef"] = dual["dies"][0]["lef"]
    data["dies"][1]["lef"] = dual["dies"][1]["lef"]
    for site in data["bonding"]["sites"]:
        site["layers"] = [["metal3", "metal3"]]
    competition.write_text(json.dumps(data, indent=2) + "\n")
    result = run_case("two_nets_compete", competition)
    check(result["proc"].returncode == 0, "two_nets_compete did not succeed", errors)
    scenario(scenarios, "competition_two_sites",
             len(result["assignments"]) == 2
             and len({row["site_id"] for row in result["assignments"]}) == 2
             and len({row["net_id"] for row in result["assignments"]}) == 2,
             "two_nets_compete did not use two distinct sites" , errors)
    # Sites 0 and 1 are both in the first 4200-DBU GCell.
    scenario(scenarios, "competition_same_gcell",
             len({int(row["bond_x"]) // 4200 for row in result["assignments"]}) == 1,
             "same-GCell fixture is not exercising one GCell", errors)
    scenario(scenarios, "competition_via",
             any(e["type"] == "VIA" for e in result["edges"]),
             "competition fixture used no via", errors)
    reports.append({"case": "two_nets_compete", "hbt": len(result["assignments"]),
                    "same_gcell": True, "status": result["stats"].get("status")})

    # 6. Only one HBT site for two nets: exactly one may commit; the other must
    #    remain unrouted without duplicate ownership or a crash.
    one_site = make_manifest("hbt_exhaustion", "dual.json", dual_mapping, sites[:1])
    data = json.loads(one_site.read_text())
    data["dies"][0]["lef"] = dual["dies"][0]["lef"]
    data["dies"][1]["lef"] = dual["dies"][1]["lef"]
    for site in data["bonding"]["sites"]:
        site["layers"] = [["metal3", "metal3"]]
    one_site.write_text(json.dumps(data, indent=2) + "\n")
    result = run_case("hbt_exhaustion", one_site, expect_success=False)
    check(result["proc"].returncode in (0, 2), "hbt_exhaustion crashed", errors)
    scenario(scenarios, "exhaustion_no_double",
             len(result["assignments"]) <= 1,
             "hbt_exhaustion double-assigned the site", errors)
    scenario(scenarios, "exhaustion_rollback",
             result["stats"].get("unrouted_nets", 0) >= 1,
             "hbt_exhaustion unexpectedly routed all nets", errors)
    reports.append({"case": "hbt_exhaustion", "hbt": len(result["assignments"]),
                    "unrouted": result["stats"].get("unrouted_nets"),
                    "status": result["stats"].get("status")})

    # 7. High-fanout fallback: force the DAG to fail, disable Stage 3, and let
    #    the per-die FLUTE/pattern candidate constructor route the net.
    portal_data = json.loads(portal_manifest.read_text())
    portal_data.update({
        "jdag_max_nodes": 1, "jdag_stage3_rounds": 0, "jdag_repair_seconds": 0.0,
        "jdag_huge_fallback_pins": 1, "jdag_huge_fallback_seconds": 10.0,
        "jdag_huge_fallback_net_seconds": 5.0,
    })
    fallback_manifest = GENERATED / "high_fanout_fallback.json"
    fallback_manifest.write_text(json.dumps(portal_data, indent=2) + "\n")
    result = run_case("high_fanout_fallback", fallback_manifest)
    check(result["proc"].returncode == 0, "high_fanout_fallback did not succeed", errors)
    check(len(result["assignments"]) == 1, "high_fanout_fallback should use one HBT", errors)
    methods = {}
    if (result["out"] / "net_methods.tsv").exists():
        methods = {row["method"] for row in
                   csv.DictReader((result["out"] / "net_methods.tsv").open(), delimiter="\t")}
    scenario(scenarios, "high_fanout_method",
             "high_fanout_pattern_fallback" in methods,
             "high_fanout_fallback did not take the fallback path", errors)
    reports.append({"case": "high_fanout_fallback", "hbt": len(result["assignments"]),
                    "status": result["stats"].get("status")})

    # 8. Terminal coverage, no duplicate physical edges, and HBT assignment
    #    endpoints in all successful fixtures.
    coverage_ok = True
    unique_ok = True
    endpoints_ok = True
    for report in reports:
        if report.get("status") != "SUCCESS":
            continue
        out = OUTPUT / report["case"]
        stats = json.loads((out / "routing_statistics.json").read_text())
        components = [json.loads(line) for line in (out / "components.jsonl").read_text().splitlines()]
        by_name = {c["name"]: c for c in components}
        real_pins = sum(len(c["pins"]) for c in components)
        if stats.get("inventory", {}).get("real_pins") is not None:
            coverage_ok = coverage_ok and real_pins == stats["inventory"]["real_pins"]
            check(real_pins == stats["inventory"]["real_pins"],
                  report["case"] + " lost a real terminal", errors)
        edges = list(csv.DictReader((out / "route_edges.tsv").open(), delimiter="\t"))
        keys = [(e["net_id"], e["d0"], e["l0"], e["x0"], e["y0"], e["d1"], e["l1"], e["x1"], e["y1"], e["type"], e["site_id"])
                for e in edges]
        unique_ok = unique_ok and len(keys) == len(set(keys))
        check(len(keys) == len(set(keys)), report["case"] + " emitted duplicate physical edges", errors)
        assignment_path = out / "hbt_assignment.tsv"
        assignments = (list(csv.DictReader(assignment_path.open(), delimiter="\t"))
                       if assignment_path.exists() else [])
        for row in assignments:
            top = by_name.get(row["top_component"])
            bottom = by_name.get(row["bottom_component"])
            ok = (top is not None and bottom is not None
                  and top["die"] == 0 and bottom["die"] == 1)
            endpoints_ok = endpoints_ok and ok
            check(ok, report["case"] + " HBT endpoint component is missing or on the wrong die", errors)
    scenario(scenarios, "terminal_coverage", coverage_ok,
             "a successful fixture lost a real terminal", errors)
    scenario(scenarios, "no_duplicate_edges", unique_ok,
             "a successful fixture emitted duplicate physical edges", errors)
    scenario(scenarios, "hbt_endpoint_components", endpoints_ok,
             "an HBT assignment endpoint is missing or on the wrong die", errors)

    report = {"status": "PASSED" if not errors else "FAILED", "errors": errors,
              "scenario_count": len(scenarios), "scenarios": scenarios, "cases": reports}
    (OUTPUT / "report.json").write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps(report, indent=2))
    return 0 if not errors else 1


if __name__ == "__main__":
    raise SystemExit(main())
