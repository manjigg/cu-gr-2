#!/usr/bin/env python3
"""Aggregate F2F-CoRoute campaign results into tables and a report."""
import csv
import json
import statistics
from pathlib import Path

ROOT = Path("/home/wanghh/h3d/cu-gr-2/result-3/f2f-coroute-v2")
CASES = ["aes", "tinyRocket", "ethmac", "mor1kx", "jpegencode", "ariane", "bp"]
SUB = ["aes", "mor1kx", "bp"]
BASE_TOTAL = {"wl": 11648719.4, "via": 3830503, "hbt": 61175, "rt": 62.657}


def load_summary(path):
    p = Path(path) / "summary.json"
    if not p.exists():
        return None
    return json.loads(p.read_text())


def row_total(summary):
    return summary.get("totals", {}) if summary else {}


def base_cost(totals):
    return (totals.get("gr_wirelength_um") or 0) + (totals.get("gr_via_count") or 0) + \
           4.0 * (totals.get("used_hbt") or 0)


def pct(new, old):
    if new is None or old in (None, 0):
        return None
    return 100.0 * (new - old) / old


def main():
    tables = ROOT / "tables"
    tables.mkdir(parents=True, exist_ok=True)
    # Paired repeats.
    base_reps = [load_summary(ROOT / f"baseline/repeats/R{i}") for i in (1, 2, 3)]
    final_reps = [load_summary(ROOT / f"repeats/A7_R{i}") for i in (1, 2, 3)]
    base_reps = [s for s in base_reps if s]
    final_reps = [s for s in final_reps if s]
    repeat_rows = []
    for label, reps in [("baseline_A0", base_reps), ("final_A7", final_reps)]:
        for i, s in enumerate(reps, 1):
            t = row_total(s)
            repeat_rows.append({"config": label, "round": i,
                                "wall_seconds": s.get("wall_seconds"),
                                "all_success": s.get("all_success"),
                                "gr_wirelength_um": t.get("gr_wirelength_um"),
                                "gr_via_count": t.get("gr_via_count"),
                                "used_hbt": t.get("used_hbt"),
                                "routing_total_seconds": t.get("routing_total_seconds"),
                                "process_wall_seconds": t.get("process_wall_seconds"),
                                "base_cost": base_cost(t)})
    with (tables / "repeats.csv").open("w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=list(repeat_rows[0].keys()) if repeat_rows else [])
        w.writeheader(); w.writerows(repeat_rows)
    def med(rows, key):
        vals = [r[key] for r in rows if isinstance(r.get(key), (int, float))]
        return statistics.median(vals) if vals else None
    base_med = {k: med([r for r in repeat_rows if r["config"] == "baseline_A0"], k)
                for k in ["gr_wirelength_um", "gr_via_count", "used_hbt",
                          "routing_total_seconds", "process_wall_seconds", "base_cost"]}
    final_med = {k: med([r for r in repeat_rows if r["config"] == "final_A7"], k)
                 for k in base_med}
    # Per-case final table (use median of repeats per case; metrics deterministic
    # so pick median-time repeat's case values; timing median computed here).
    def per_case_med(reps):
        out = {}
        for c in CASES:
            rows = [next((x for x in s["cases"] if x["case"] == c), None) for s in reps]
            rows = [x for x in rows if x]
            if not rows:
                out[c] = {}
                continue
            keys = ["gr_wirelength_um", "gr_via_count", "used_hbt",
                    "routing_total_seconds", "process_wall_seconds",
                    "coroute_stage1_seconds", "coroute_stage2_seconds",
                    "coroute_stage3_seconds", "coroute_stage4_subtree_seconds"]
            out[c] = {k: med(rows, k) for k in keys}
            out[c]["status"] = rows[0].get("status")
            out[c]["validation"] = (rows[0].get("validation") or {}).get("status")
            out[c]["unit_gain"] = base_cost({
                "gr_wirelength_um": out[c]["gr_wirelength_um"],
                "gr_via_count": out[c]["gr_via_count"],
                "used_hbt": out[c]["used_hbt"]})
        return out
    base_case = per_case_med(base_reps)
    final_case = per_case_med(final_reps)
    pc_rows = []
    for c in CASES:
        b = base_case.get(c, {}); f = final_case.get(c, {})
        pc_rows.append({
            "case": c, "base_wl": b.get("gr_wirelength_um"), "final_wl": f.get("gr_wirelength_um"),
            "wl_pct": pct(f.get("gr_wirelength_um"), b.get("gr_wirelength_um")),
            "base_vias": b.get("gr_via_count"), "final_vias": f.get("gr_via_count"),
            "via_pct": pct(f.get("gr_via_count"), b.get("gr_via_count")),
            "base_hbt": b.get("used_hbt"), "final_hbt": f.get("used_hbt"),
            "hbt_delta": (f.get("used_hbt") or 0) - (b.get("used_hbt") or 0),
            "base_rt": b.get("routing_total_seconds"), "final_rt": f.get("routing_total_seconds"),
            "rt_pct": pct(f.get("routing_total_seconds"), b.get("routing_total_seconds")),
            "base_unit": b.get("unit_gain"), "final_unit": f.get("unit_gain"),
            "unit_pct": pct(f.get("unit_gain"), b.get("unit_gain")),
            "final_validation": f.get("validation"),
            "stage2_s": f.get("coroute_stage2_seconds"),
            "stage3_s": f.get("coroute_stage3_seconds"),
            "stage4_s": f.get("coroute_stage4_subtree_seconds"),
        })
    with (tables / "final_vs_baseline_per_case.csv").open("w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=list(pc_rows[0].keys()))
        w.writeheader(); w.writerows(pc_rows)
    totals_table = {
        "base_median": base_med, "final_median": final_med,
        "wl_pct": pct(final_med["gr_wirelength_um"], base_med["gr_wirelength_um"]),
        "via_pct": pct(final_med["gr_via_count"], base_med["gr_via_count"]),
        "hbt_delta": (final_med["used_hbt"] or 0) - (base_med["used_hbt"] or 0),
        "rt_pct": pct(final_med["routing_total_seconds"], base_med["routing_total_seconds"]),
        "unit_pct": pct(final_med["base_cost"], base_med["base_cost"]),
    }
    (ROOT / "final_summary.json").write_text(json.dumps({
        "paired_repeats": repeat_rows,
        "baseline_median": base_med, "final_median": final_med,
        "totals": totals_table, "per_case": pc_rows,
    }, indent=2) + "\n")
    # Ablation configs.
    ablation_names = [
        "A_resource_only", "A1_dual_forest", "A1_dual_only_no_landing",
        "A2_high_order_hbt", "A3_die_borrowing", "A4_joint_assignment",
        "A5_rank_dual_pruning", "A6_subtree_refinement",
        "A8_learned_ranking", "A9_hgnn",
        "off_dual_forest", "off_high_order_hbt", "off_die_borrowing",
        "off_joint_assignment", "off_rank_compression", "off_dual_pruning",
        "off_subtree_refinement", "off_landing_access",
        "off_synergy", "off_local_reuse", "off_incremental_reconnect",
        "off_failure_expansion", "off_feedback",
    ]
    ablation_rows = []
    for name in ablation_names:
        s = load_summary(ROOT / "ablation" / name)
        if not s:
            continue
        t = row_total(s)
        case_names = [r.get("case") for r in s.get("cases", [])]
        def subset_totals(case_map, names):
            if not names or not all(n in case_map and case_map[n] for n in names):
                return {}
            wl = sum(case_map[n].get("gr_wirelength_um") or 0 for n in names)
            via = sum(case_map[n].get("gr_via_count") or 0 for n in names)
            hbt = sum(case_map[n].get("used_hbt") or 0 for n in names)
            rt = sum(case_map[n].get("routing_total_seconds") or 0 for n in names)
            u = {"gr_wirelength_um": wl, "gr_via_count": via,
                 "used_hbt": hbt, "routing_total_seconds": rt}
            u["base_cost"] = base_cost(u)
            return u
        base_sub = subset_totals(base_case, case_names)
        final_sub = subset_totals(final_case, case_names)
        row = {"config": name, "cases": len(case_names),
               "case_list": ",".join(case_names),
               "wall_seconds": s.get("wall_seconds"),
               "all_success": s.get("all_success"),
               "WL": t.get("gr_wirelength_um"), "vias": t.get("gr_via_count"),
               "HBT": t.get("used_hbt"),
               "GR_RT": t.get("routing_total_seconds"),
               "stage2_s": t.get("coroute_stage2_seconds"),
               "stage3_s": t.get("coroute_stage3_seconds"),
               "stage4_s": t.get("coroute_stage4_subtree_seconds"),
               "unit_cost": base_cost(t),
               "subset_base_WL": base_sub.get("gr_wirelength_um"),
               "subset_base_vias": base_sub.get("gr_via_count"),
               "subset_base_HBT": base_sub.get("used_hbt"),
               "subset_base_unit": base_sub.get("base_cost"),
               "subset_A7_WL": final_sub.get("gr_wirelength_um"),
               "subset_A7_unit": final_sub.get("base_cost"),
               "WL_vs_base_pct": pct(t.get("gr_wirelength_um"), base_sub.get("gr_wirelength_um") if base_sub else base_med.get("gr_wirelength_um")),
               "via_vs_base_pct": pct(t.get("gr_via_count"), base_sub.get("gr_via_count") if base_sub else base_med.get("gr_via_count")),
               "unit_vs_base_pct": pct(base_cost(t), base_sub.get("base_cost") if base_sub else base_med.get("base_cost")),
               "WL_vs_A7_subset_pct": pct(t.get("gr_wirelength_um"), final_sub.get("gr_wirelength_um") if final_sub else None),
               "unit_vs_A7_subset_pct": pct(base_cost(t), final_sub.get("base_cost") if final_sub else None)}
        # Aggregate coroute stats.
        for key in ["accepted", "high_order_accepted", "high_order_synergy_positive",
                    "high_order_synergy_checked", "high_order_synergy_max",
                    "high_order_synergy_best", "high_order_synergy_best_order",
                    "high_order_synergy_guided_evaluations",
                    "die_borrow_attempted", "die_borrow_accepted",
                    "dual_sets", "dual_local_candidates", "dual_cache_hits",
                    "dual_pairs_before_rank", "dual_pairs_after_rank",
                    "multi_net_exchanges", "pruned_candidates", "nets_changed",
                    "rank_compression_events", "dual_calls",
                    "conflict_hyperedge_hbt", "conflict_hyperedge_wire",
                    "conflict_hyperedge_via"]:
            if key in ["multi_net_exchanges", "pruned_candidates", "nets_changed",
                       "dual_calls", "conflict_hyperedge_hbt",
                       "conflict_hyperedge_wire", "conflict_hyperedge_via"]:
                row[key] = sum(((r.get("coroute_stage3") or {}).get(key, 0) or 0) for r in s["cases"])
            elif key in ("high_order_synergy_max", "high_order_synergy_best",
                         "high_order_synergy_best_order"):
                vals = [((r.get("coroute_stage2") or {}).get(key, 0) or 0) for r in s["cases"]]
                row[key] = max(vals) if vals else 0.0
            else:
                row[key] = sum(((r.get("coroute_stage2") or {}).get(key, 0) or 0) for r in s["cases"])
        for key in ["fst_attempted", "fst_accepted", "reconnect_attempted",
                    "reconnect_accepted", "reconnect_reused_base_edges",
                    "reconnect_feedback_retries", "coroute_model_calls",
                    "fst_window_expansions", "reconnect_window_expansions",
                    "fst_failure_bounds_used", "reconnect_failure_bounds_used",
                    "coroute_feedback_events"]:
            row[key] = sum((r.get(key, 0) or 0) for r in s["cases"] if isinstance(r.get(key), (int, float)))
        ablation_rows.append(row)
    if ablation_rows:
        fields = []
        for r in ablation_rows:
            for k in r:
                if k not in fields: fields.append(k)
        with (tables / "ablation.csv").open("w", newline="") as f:
            w = csv.DictWriter(f, fieldnames=fields)
            w.writeheader(); w.writerows(ablation_rows)
    (ROOT / "ablation_summary.json").write_text(json.dumps(ablation_rows, indent=2) + "\n")
    # Optional 10-round and multithread tables.
    ten = load_json(ROOT / "10run/10run_summary.json", {})
    if ten and ten.get("rounds"):
        with (tables / "10run.csv").open("w", newline="") as f:
            fields = ["round", "ok", "rt_sum", "wall_seconds", "wl_sum", "via_sum",
                      "hbt_sum", "stage1_s", "stage2_s", "stage3_s", "stage4_s"]
            w = csv.DictWriter(f, fieldnames=fields)
            w.writeheader()
            for r in ten["rounds"]:
                w.writerow({k: r.get(k) for k in fields})
    mt_rows = []
    for tag in ["baseline", "A7", "A7_parallel"]:
        p = ROOT / "repeats/multithread" / tag / "summary.json"
        if p.exists():
            s = json.loads(p.read_text())
            t = s.get("totals", {})
            mt_rows.append({"config": tag, "threads": s.get("threads"),
                            "jobs": s.get("jobs"), "all_success": s.get("all_success"),
                            "wall_seconds": s.get("wall_seconds"),
                            "wl": t.get("gr_wirelength_um"),
                            "vias": t.get("gr_via_count"),
                            "hbt": t.get("used_hbt"),
                            "routing_total_seconds": t.get("routing_total_seconds")})
    if mt_rows:
        with (tables / "multithread.csv").open("w", newline="") as f:
            fields = list(mt_rows[0].keys())
            w = csv.DictWriter(f, fieldnames=fields)
            w.writeheader(); w.writerows(mt_rows)
    print(json.dumps({
        "baseline_median": base_med, "final_median": final_med,
        "totals_table": totals_table, "ablations_loaded": len(ablation_rows)
    }, indent=2))


if __name__ == "__main__":
    main()
