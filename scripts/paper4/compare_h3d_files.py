#!/usr/bin/env python3
"""Compare a candidate against the official H3D result files.

H3D reference values come from
  results_3D/results-3/global_routing_summary.csv (router_reported_seconds)
  results_3D/detail-routing-3/detail-routing_before_identifier_recheck.csv
    (total_wire_length_um, total_via_count, hbt_count, status)

Ours come from
  <global-root>/<case>/output/routing_statistics.json   (routing_total_seconds)
  <detail-root>/<case>/report.json                       (per-die detail reports)

The output mirrors the table layout used for the validated candidates, with a
note when the H3D detailed run itself failed (ariane) and means computed both
over all seven cases and over the six with a passed H3D detailed run.
"""
import argparse
import csv
import json
from pathlib import Path

CASES = ["aes", "tinyRocket", "ethmac", "mor1kx", "jpegencode", "ariane", "bp"]


def ratio(new, ref):
    if new is None or ref in (None, 0):
        return None
    return new / ref


def mean(values):
    values = [v for v in values if v is not None]
    return sum(values) / len(values) if values else None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("global_root", type=Path)
    parser.add_argument("detail_root", type=Path)
    parser.add_argument("--h3d-gr", type=Path,
                        default=Path("results_3D/results-3/global_routing_summary.csv"))
    parser.add_argument("--h3d-detail", type=Path,
                        default=Path("results_3D/detail-routing-3/detail-routing_before_identifier_recheck.csv"))
    parser.add_argument("--title", default="Candidate vs H3D files (results_3D)")
    parser.add_argument("--out", type=Path, default=None,
                        help="directory for summary_h3d_files.{md,json} (default: global_root)")
    args = parser.parse_args()
    out_root = args.out or args.global_root

    h3d_gr = {row["benchmark"]: row for row in csv.DictReader(args.h3d_gr.open())}
    h3d_detail = {row["benchmark"]: row
                  for row in csv.DictReader(args.h3d_detail.open(encoding="utf-8-sig"))}

    rows, missing = [], []
    for case in CASES:
        report_path = args.detail_root / case / "report.json"
        stats_path = args.global_root / case / "output" / "routing_statistics.json"
        if not report_path.exists() or not stats_path.exists():
            missing.append(case)
            continue
        report = json.loads(report_path.read_text())
        stats = json.loads(stats_path.read_text())
        top, bottom = report.get("top", {}), report.get("bottom", {})
        ours = {
            "wl": (top.get("wirelength_um") or 0) + (bottom.get("wirelength_um") or 0),
            "vias": (top.get("via_count") or 0) + (bottom.get("via_count") or 0),
            "hbt": top.get("hbt_endpoints"),
            "passed": bool(report.get("passed")),
            "drc": (top.get("drc") or 0) + (bottom.get("drc") or 0),
        }
        if (bottom.get("hbt_endpoints") is not None
                and ours["hbt"] != bottom.get("hbt_endpoints")):
            ours["hbt"] = None
        ref_gr, ref_dt = h3d_gr.get(case, {}), h3d_detail.get(case, {})
        ref = {
            "wl": float(ref_dt.get("total_wire_length_um") or 0),
            "vias": float(ref_dt.get("total_via_count") or 0),
            "hbt": float(ref_dt.get("hbt_count") or 0),
            "rt": float(ref_gr.get("router_reported_seconds") or 0),
            "status": ref_dt.get("status", "missing"),
        }
        ours["rt"] = stats.get("routing_total_seconds")
        if ours["rt"] is None:
            ours["rt"] = stats.get("routing_wall_seconds")
        if ours["rt"] is None and stats.get("process_wall_seconds") is not None:
            ours["rt"] = stats["process_wall_seconds"] - (stats.get("guide_output_seconds") or 0.0)
        rows.append({
            "case": case, "ours": ours, "ref": ref,
            "wl_ratio": ratio(ours["wl"], ref["wl"]),
            "via_ratio": ratio(ours["vias"], ref["vias"]),
            "hbt_ratio": ratio(ours["hbt"], ref["hbt"]),
            "rt_ratio": ratio(ours["rt"], ref["rt"]),
        })

    def aggregate(selected):
        wl = mean([r["wl_ratio"] for r in selected])
        hbt = mean([r["hbt_ratio"] for r in selected])
        return {
            "cases": len(selected),
            "wl": wl, "vias": mean([r["via_ratio"] for r in selected]),
            "hbt": hbt, "rt": mean([r["rt_ratio"] for r in selected]),
            "q": 0.5 * wl + 0.5 * hbt if wl is not None and hbt is not None else None,
        }

    all_rows = [r for r in rows if r["ours"]["passed"] and r["ref"]["status"] != "missing"]
    ok_rows = [r for r in all_rows if r["ref"]["status"] == "passed"]
    agg_all, agg_ok = aggregate(all_rows), aggregate(ok_rows)

    def fmt(value, digits=3):
        if value is None:
            return "NA"
        if isinstance(value, int):
            return str(value)
        return f"{value:.{digits}f}"

    out = [f"# {args.title}", "",
           "Ours: router wall (`routing_total_seconds`) and TritonRoute detailed results.  "
           "H3D from the official result files; RT is `router_reported_seconds`.", ""]
    out.append("| Benchmark | WL ours | WL H3D | ratio | Vias ours | Vias H3D | ratio | "
               "HBT ours | HBT H3D | ratio | RT ours | RT H3D | ratio | H3D detail |")
    out.append("| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | "
               "---: | ---: | ---: | --- |")
    for r in rows:
        ours, ref = r["ours"], r["ref"]
        out.append(
            f"| {r['case']} | {fmt(ours['wl'], 0)} | {fmt(ref['wl'], 0)} | {fmt(r['wl_ratio'])} | "
            f"{fmt(ours['vias'], 0)} | {fmt(ref['vias'], 0)} | {fmt(r['via_ratio'])} | "
            f"{fmt(ours['hbt'], 0)} | {fmt(ref['hbt'], 0)} | {fmt(r['hbt_ratio'])} | "
            f"{fmt(ours['rt'])} | {fmt(ref['rt'])} | {fmt(r['rt_ratio'])} | {ref['status']} |")
    out.append(f"| **Mean ratio** | | | **{fmt(agg_all['wl'])}** | | | **{fmt(agg_all['vias'])}** | "
               f"| | **{fmt(agg_all['hbt'])}** | | | **{fmt(agg_all['rt'])}** | |")
    out.append("")
    out.append(f"Q_norm = 0.5*mean(WL ratio) + 0.5*mean(HBT ratio) = {fmt(agg_all['q'])} "
               f"over {agg_all['cases']} cases.")
    failed = [r["case"] for r in all_rows if r["ref"]["status"] != "passed"]
    if failed:
        out.append(f"Excluding H3D cases without a passed detailed result "
                   f"({', '.join(failed)}): WL {fmt(agg_ok['wl'])}, vias {fmt(agg_ok['vias'])}, "
                   f"HBT {fmt(agg_ok['hbt'])}, RT {fmt(agg_ok['rt'])}, Q {fmt(agg_ok['q'])} "
                   f"over {agg_ok['cases']} cases.")
    if missing:
        out.append("")
        out.append(f"Missing candidate results: {', '.join(missing)}.")
    out.append("")
    (out_root / "summary_h3d_files.md").write_text("\n".join(out))
    payload = {
        "rows": [{k: r[k] for k in ("case", "ours", "ref", "wl_ratio", "via_ratio",
                                    "hbt_ratio", "rt_ratio")} for r in rows],
        "aggregate_all": agg_all, "aggregate_passed_h3d": agg_ok, "missing": missing,
    }
    (out_root / "summary_h3d_files.json").write_text(
        json.dumps(payload, indent=2) + "\n")
    print(json.dumps({"aggregate_all": agg_all, "missing": missing}, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
