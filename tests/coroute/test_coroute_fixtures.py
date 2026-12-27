#!/usr/bin/env python3
"""Physical-legality fixture tests for F2F-CoRoute.

1) A manifest whose HBT sites each expose two legal landing layer pairs is
   rejected by the legacy JDAG invariant and accepted by the CoRoute resource
   analysis mode, with the physical site still a single capacity-1 resource.
2) The interleaved cross-die fixture and portal-choice fixture route legally
   with all CoRoute modules enabled; the independent validator accepts the
   output and the resource ledger matches the sum of prepared demands.
"""
import json
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
FIXTURES = ROOT / "tests/paper4/fixtures"
BIN = ROOT / "build-gpu/route"
VALIDATOR = ROOT / "scripts/paper4/validate_output.py"
OUT = Path("/home/wanghh/h3d/cu-gr-2/result-3/f2f-coroute-v2/tests/fixtures_out")


def prepare_fixture(base_name, out_name, coroute=True, extra_coroute=None, mapping_override=None,
                    top_def=None, bottom_def=None):
    data = json.loads((FIXTURES / base_name).read_text())
    for die in data["dies"]:
        lef = Path(die["lef"]).name
        candidates = [ROOT / "benchmarks" / lef,
                      ROOT / "tests/v4meeting/fixtures" / lef,
                      FIXTURES / lef]
        lef_path = next((p for p in candidates if p.exists()), candidates[0])
        die["lef"] = str(lef_path.resolve())
        die["def"] = str((FIXTURES / Path(die["def"]).name).resolve())
    data.update({
        "routing_mode": "f2f_jdag", "seed_seconds": 2.0, "stage_seconds": 1.0,
        "jdag_net_seconds": 0.5, "jdag_stage2_rounds": 0, "jdag_stage3_rounds": 2,
        "jdag_portal_width": 4, "sparse_stride": 2, "resource_probe": True,
        "resource_probe_nets": True, "enable_route_edges_log": False,
    })
    if top_def is not None:
        data["dies"][0]["def"] = str(Path(top_def).resolve())
    if bottom_def is not None:
        data["dies"][1]["def"] = str(Path(bottom_def).resolve())
    if mapping_override is not None:
        data["mapping"] = mapping_override
    if coroute:
        data["coroute"] = {
            "enabled": True, "resource_analysis": True, "landing_access": True,
            "dual_forest": True, "die_borrowing": True, "high_order_hbt": True,
            "rank_compression": True, "joint_assignment": True,
            "opportunity_cost": True, "dynamic_pricing": True, "dual_pruning": True,
            "subtree_refinement": True, "parallel_execution": False,
            "learned_ranking": False, "hgnn": False,
            "dual_seconds": 0.5, "joint_seconds": 0.3, "subtree_seconds": 0.5,
            "dual_max_nets": 10, "joint_max_nets": 10, "subtree_max_nets": 10,
            "dual_net_seconds": 0.1, "joint_net_seconds": 0.05,
            "failure_expansion": True, "failure_expansion_levels": 2,
            "local_path_reuse": True, "incremental_reconnect": True,
            "feedback_loop": True, "feedback_retries": 2,
        }
        if extra_coroute:
            data["coroute"].update(extra_coroute)
    out = OUT / out_name
    shutil.rmtree(out, ignore_errors=True)
    out.mkdir(parents=True, exist_ok=True)
    manifest = out / "manifest.json"
    manifest.write_text(json.dumps(data, indent=2) + "\n")
    return manifest, out / "output"


def run(binary, manifest, output):
    shutil.rmtree(output, ignore_errors=True)
    output.mkdir(parents=True, exist_ok=True)
    p = subprocess.run([str(binary), "-native", str(manifest), "-output", str(output),
                        "-threads", "1"], cwd=str(ROOT / "run-paper4"),
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    return p


def validate(manifest, output):
    p = subprocess.run([sys.executable, str(VALIDATOR), str(manifest), str(output)],
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    try:
        return p.returncode, json.loads(p.stdout)
    except Exception:
        return p.returncode, {"status": "PARSE_ERROR", "raw": p.stdout}


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    failures = []
    checks = []

    def check(name, condition, detail=""):
        checks.append({"name": name, "status": "PASSED" if condition else "FAILED", "detail": detail})
        if not condition:
            failures.append(name + (": " + detail if detail else ""))

    # 1. Multi-access HBT physical site model.
    m, o = prepare_fixture("dual.json", "multi_access_hbt", True,
                           extra_coroute={"training_path": str(OUT / "multi_access_hbt/samples.jsonl")})
    p = run(BIN, m, o)
    check("multi_access_route_success", p.returncode == 0, p.stdout[-400:])
    stats = json.loads((o / "routing_statistics.json").read_text()) if (o / "routing_statistics.json").exists() else {}
    check("multi_access_status", stats.get("status") == "SUCCESS" and stats.get("unrouted_nets") == 0,
          str(stats.get("status")))
    check("multi_access_hbt_capacity",
          stats.get("hbt_capacity_overflow", 0) == 0 and stats.get("used_hbt", 99) <= 3)
    audit = stats.get("resource_audit", {})
    check("multi_access_ledger_invariant",
          audit.get("ledger_vs_net_sum", {}).get("mismatches") == 0,
          str(audit.get("ledger_vs_net_sum")))
    rc, v = validate(m, o)
    check("multi_access_validator_passed", rc == 0 and v.get("status") == "PASSED", str(v))
    stage2 = stats.get("coroute_stage2", {})
    check("multi_access_dual_forest_ran",
          stage2.get("dual_sets", 0) > 0 and stage2.get("dual_local_built", 0) > 0 and
          bool(stage2.get("candidate_types_generated")),
          str({k: stage2.get(k) for k in ("dual_sets", "dual_local_built", "dual_cache_hits")}))
    # Training sample JSONL: 32-dim node features and 12-dim real hyperedges.
    samples_path = o.parent / "samples.jsonl"
    sample_ok = samples_path.exists() and samples_path.stat().st_size > 0
    sample_rows = 0
    if sample_ok:
        for line in samples_path.read_text().splitlines():
            if not line.strip():
                continue
            row = json.loads(line)
            sample_rows += 1
            feats = row.get("features", [])
            hedges = row.get("hyperedge_features", [])
            if len(feats) != 32 or any(not isinstance(x, (int, float)) or x != x or abs(x) == float("inf") for x in feats):
                sample_ok = False
            if not hedges or any(len(e) != 12 for e in hedges):
                sample_ok = False
            if any(not isinstance(x, (int, float)) or x != x or abs(x) == float("inf") for e in hedges for x in e):
                sample_ok = False
    check("training_samples_have_32_features_and_12d_hyperedges",
          sample_ok and sample_rows > 0, f"rows={sample_rows}")
    # Train both linear and HGNN models in pure C++ on the real samples.
    train_bin = ROOT / "build-gpu/coroute_train"
    if sample_ok:
        lin_model = o.parent / "model_linear.txt"
        lin_proc = subprocess.run([str(train_bin), "--model-type", "linear",
                                   "--output", str(lin_model), "--ridge", "1e-3",
                                   str(samples_path)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        hg_model = o.parent / "model_hgnn.hgnn"
        hg_report = o.parent / "model_hgnn_report.json"
        hg_proc = subprocess.run([str(train_bin), "--model-type", "hgnn",
                                  "--output", str(hg_model), "--report", str(hg_report),
                                  "--epochs", "30", "--lr", "0.02", "--l2", "1e-4",
                                  str(samples_path)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        check("coroute_train_linear_runs", lin_proc.returncode == 0 and lin_model.exists(),
              lin_proc.stdout[-300:])
        hg_json = json.loads(hg_report.read_text()) if hg_report.exists() else {}
        check("coroute_train_hgnn_runs",
              hg_proc.returncode == 0 and hg_model.exists() and
              hg_json.get("samples_used", 0) > 0 and "train_fit_metrics" in hg_json,
              hg_proc.stdout[-300:])
        # Run the fixture with HGNN inference enabled and loaded model.
        m_hg, o_hg = prepare_fixture("dual.json", "multi_access_hgnn", True,
            extra_coroute={"learned_ranking": True, "hgnn": True,
                           "learned_weight": 1.0, "hgnn_model": str(hg_model)})
        if hg_model.exists():
            p_hg = run(BIN, m_hg, o_hg)
            check("hgnn_route_success", p_hg.returncode == 0, p_hg.stdout[-300:])
            st_hg = json.loads((o_hg / "routing_statistics.json").read_text()) if (o_hg / "routing_statistics.json").exists() else {}
            check("hgnn_model_loaded_and_inferred",
                  st_hg.get("coroute_model_loaded") is True and
                  st_hg.get("coroute_model_kind") == "hgnn" and
                  st_hg.get("coroute_model_calls", 0) > 0 and
                  st_hg.get("status") == "SUCCESS",
                  str({k: st_hg.get(k) for k in ("coroute_model_loaded", "coroute_model_kind", "coroute_model_calls", "status")}))
            rc_hg, v_hg = validate(m_hg, o_hg)
            check("hgnn_route_validator_passed", rc_hg == 0 and v_hg.get("status") == "PASSED", str(v_hg))
    ledger_lines = (o / "resource_ledger.tsv").read_text().splitlines()
    header = ledger_lines[0].split("\t")
    hbt_rows = [dict(zip(header, line.split("\t"))) for line in ledger_lines[1:]
                if line.split("\t")[1] == "HBT"]
    check("multi_access_physical_site_exclusive",
          all(float(row["demand"]) <= 1.0 + 1e-9 and len(row["owners"].split(",")) == 1
              for row in hbt_rows), str(hbt_rows))
    # Legacy invariant still rejects multi-layer-pair physical sites.
    baseline = Path("/home/wanghh/h3d/cu-gr-2/result-3/f2f-coroute-v2/baseline/route_time3")
    m2, o2 = prepare_fixture("dual.json", "multi_access_hbt_legacy", False)
    if baseline.exists():
        p2 = run(baseline, m2, o2)
        check("legacy_rejects_multi_layer_pair",
              p2.returncode != 0 and "one HBT landing layer pair" in p2.stdout,
              p2.stdout[-300:])

    # 2. Full CoRoute fixture legality and validator.
    for base_name, out_name in [("interleaved.json", "interleaved_coroute"),
                                ("portal-choice.json", "portal_choice_coroute")]:
        m, o = prepare_fixture(base_name, out_name, True)
        p = run(BIN, m, o)
        check(out_name + "_route_success", p.returncode == 0, p.stdout[-400:])
        stats_path = o / "routing_statistics.json"
        stats = json.loads(stats_path.read_text()) if stats_path.exists() else {}
        check(out_name + "_no_overflow",
              stats.get("status") == "SUCCESS" and stats.get("unrouted_nets") == 0 and
              stats.get("wire_overflow", 0) == 0 and stats.get("via_capacity_overflow", 0) == 0 and
              stats.get("hbt_capacity_overflow", 0) == 0)
        audit = stats.get("resource_audit", {})
        check(out_name + "_ledger_invariant",
              audit.get("ledger_vs_net_sum", {}).get("mismatches") == 0)
        rc, v = validate(m, o)
        check(out_name + "_validator_passed", rc == 0 and v.get("status") == "PASSED", str(v))

    # 3. Actual single-die die-borrowing route fixture (unmapped local nets).
    base = json.loads((FIXTURES / "manifest.json").read_text())
    m_sd, o_sd = prepare_fixture(
        "manifest.json", "single_die_borrow", True, mapping_override=[],
        top_def=ROOT / "tests/coroute/fixtures/borrow_top.def",
        bottom_def=FIXTURES / "bottom.def")
    # The base fixture uses three-metal.lef with two same-die two-pin nets.
    p_sd = run(BIN, m_sd, o_sd)
    check("single_die_route_success", p_sd.returncode == 0, p_sd.stdout[-400:])
    st_sd = json.loads((o_sd / "routing_statistics.json").read_text()) if (o_sd / "routing_statistics.json").exists() else {}
    sd2 = st_sd.get("coroute_stage2", {})
    # Single-die borrowing may be accepted directly in Stage 2 or through the
    # demand-driven cross-net exchange in Stage 3/4 (where releasing the other
    # net's route makes the opposite-die borrow feasible).  Either path must
    # produce a legal borrowed HBT route with zero conflict.
    fb_active = st_sd.get("coroute_feedback_exchange_active_groups", 0) >= 1 or \
                st_sd.get("coroute_exchange_committed_groups", 0) >= 1
    borrow_logged = False
    exch_path = o_sd.parent / "coroute_exchange_instances.jsonl"
    if exch_path.exists():
        for line in exch_path.read_text().splitlines():
            try:
                ev = json.loads(line)
            except Exception:
                continue
            if any(n.get("method") == "exchange_borrow" or n.get("exchange_desire")
                   for n in ev.get("nets", [])):
                borrow_logged = True
    borrow_ok = (sd2.get("die_borrow_attempted", 0) >= 1 and
                 (sd2.get("die_borrow_accepted", 0) >= 1 or
                  (fb_active and borrow_logged)))
    check("single_die_borrow_attempted_accepted_and_legal",
          st_sd.get("status") == "SUCCESS" and st_sd.get("unrouted_nets") == 0 and
          borrow_ok and
          st_sd.get("used_hbt", 0) >= 1 and
          st_sd.get("hbt_capacity_overflow", 0) == 0 and
          st_sd.get("hbt_conflict_count", 0) == 0,
          str({k: sd2.get(k) for k in ("die_borrow_attempted", "die_borrow_accepted")}))
    if (o_sd / "routing_statistics.json").exists():
        rc_sd, v_sd = validate(m_sd, o_sd)
        check("single_die_borrow_validator_passed", rc_sd == 0 and v_sd.get("status") == "PASSED", str(v_sd))

    result = {"status": "FAILED" if failures else "PASSED",
              "checks": len(checks), "failures": failures, "details": checks}
    (OUT / "fixture_tests.json").write_text(json.dumps(result, indent=2) + "\n")
    print(json.dumps({k: result[k] for k in ("status", "checks", "failures")}, indent=2))
    return 1 if failures else 0


if __name__ == "__main__":
    raise SystemExit(main())
