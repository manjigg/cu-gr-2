#!/usr/bin/env python3
"""Summarize TritonRoute detailed results and compare with the H3D table."""
import argparse
import csv
import json
from pathlib import Path

CASES = ["aes", "tinyRocket", "ethmac", "mor1kx", "jpegencode", "ariane", "bp"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("detail_root", type=Path)
    parser.add_argument("global_root", type=Path)
    parser.add_argument("--reference", type=Path,
                        default=Path("result-3/paper4/reference_h3d.csv"))
    parser.add_argument("--wall-metric", action="store_true",
                        help="use router wall for new_gr_rt_s (routing_total_seconds, "
                             "then routing_wall_seconds, then process wall minus guide "
                             "output) instead of the serial module sum")
    args = parser.parse_args()
    reference = {row["benchmark"]: row for row in csv.DictReader(args.reference.open())}
    rows = []
    for case in CASES:
        target = args.detail_root / case
        report_path = target / "report.json"
        global_path = args.global_root / case / "output" / "routing_statistics.json"
        if not report_path.exists():
            rows.append({"benchmark": case, "status": "MISSING"})
            continue
        report = json.loads(report_path.read_text())
        global_stats = json.loads(global_path.read_text()) if global_path.exists() else {}
        top, bottom = report.get("top", {}), report.get("bottom", {})
        top_wl, bottom_wl = top.get("wirelength_um"), bottom.get("wirelength_um")
        top_via, bottom_via = top.get("via_count"), bottom.get("via_count")
        total_wl = (top_wl or 0) + (bottom_wl or 0) if top_wl is not None and bottom_wl is not None else None
        total_via = (top_via or 0) + (bottom_via or 0) if top_via is not None and bottom_via is not None else None
        hbt = top.get("hbt_endpoints")
        if hbt is not None and bottom.get("hbt_endpoints") is not None and hbt != bottom.get("hbt_endpoints"):
            hbt = None
        drc = (top.get("drc") or 0) + (bottom.get("drc") or 0) if top.get("drc") is not None and bottom.get("drc") is not None else None
        status = "PASSED" if report.get("passed") else "FAILED"
        ref = reference.get(case, {})
        ref_wl = float(ref.get("detailed_wl_um", 0) or 0)
        ref_via = float(ref.get("detailed_vias", 0) or 0)
        ref_hbt = float(ref.get("hbts", 0) or 0)
        ref_rt = float(ref.get("gr_rt_s", 0) or 0)
        if args.wall_metric and global_stats:
            new_rt = global_stats.get("routing_total_seconds")
            if new_rt is None:
                new_rt = global_stats.get("routing_wall_seconds")
            if new_rt is None and global_stats.get("process_wall_seconds") is not None:
                new_rt = (global_stats["process_wall_seconds"]
                          - (global_stats.get("guide_output_seconds") or 0.0))
        else:
            new_rt = global_stats.get("global_routing_seconds")
        def change(new, old):
            return (100.0 * (new - old) / old) if new is not None and old else None
        rows.append({
            "benchmark": case, "status": status,
            "top_wl_um": top_wl, "bottom_wl_um": bottom_wl, "total_wl_um": total_wl,
            "top_vias": top_via, "bottom_vias": bottom_via, "total_vias": total_via,
            "hbt": hbt, "top_drc": top.get("drc"), "bottom_drc": bottom.get("drc"),
            "total_drc": drc, "unconnected": None,
            "joint_connectivity": report.get("joint_connectivity"),
            "hbt_conflict": 0 if report.get("joint_connectivity") == "passed" else None,
            "illegal_hbt": 0 if report.get("joint_connectivity") == "passed" else None,
            "cross_die_open": 0 if report.get("joint_connectivity") == "passed" else None,
            "cross_die_short": 0 if report.get("joint_connectivity") == "passed" else None,
            "ref_wl_um": ref_wl, "ref_vias": ref_via, "ref_hbts": ref_hbt,
            "wl_change_pct": change(total_wl, ref_wl),
            "via_change_pct": change(total_via, ref_via),
            "hbt_change_pct": change(hbt, ref_hbt),
            "q_norm": (0.5 * total_wl / ref_wl + 0.5 * hbt / ref_hbt)
                      if total_wl is not None and hbt is not None and ref_wl and ref_hbt else None,
            "ref_gr_rt_s": ref_rt, "new_gr_rt_s": new_rt,
            "rt_ratio": (new_rt / ref_rt) if new_rt is not None and ref_rt else None,
            "top_detail_s": top.get("wall_seconds"), "bottom_detail_s": bottom.get("wall_seconds"),
            "detail_wall_s": report.get("detail_wall_seconds"),
            "geometry_top": top.get("geometry"), "geometry_bottom": bottom.get("geometry"),
        })
    fields = []
    for row in rows:
        for key in row:
            if key not in fields:
                fields.append(key)
    with (args.detail_root / "summary.csv").open("w", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=fields)
        writer.writeheader()
        writer.writerows(rows)
    def fmt(value, digits=2):
        if value is None:
            return "NA"
        if isinstance(value, float):
            return f"{value:.{digits}f}"
        return str(value)
    with (args.detail_root / "summary.md").open("w") as stream:
        stream.write("# Detailed routing results\n\n")
        stream.write("| Benchmark | Status | Top WL | Bottom WL | Total WL | Top Vias | Bottom Vias | Total Vias | HBTs | Top DRC | Bottom DRC | Total DRC | Unconnected | Joint |\n")
        stream.write("| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |\n")
        for row in rows:
            if row.get("status") == "MISSING":
                stream.write(f"| {row['benchmark']} | MISSING | NA | NA | NA | NA | NA | NA | NA | NA | NA | NA | NA | NA |\n")
                continue
            stream.write("| {benchmark} | {status} | {top_wl_um} | {bottom_wl_um} | {total_wl_um} | {top_vias} | {bottom_vias} | {total_vias} | {hbt} | {top_drc} | {bottom_drc} | {total_drc} | {unconnected} | {joint_connectivity} |\n".format(
                **{k: fmt(v) if k not in ("benchmark", "status", "joint_connectivity") else (v if v is not None else "NA")
                   for k, v in row.items()}))
        stream.write("\n## H3D comparison\n\n")
        stream.write("| Benchmark | Ref WL | New WL | WL change % | Ref Vias | New Vias | Via change % | Ref HBTs | New HBTs | HBT change % | Ref GR RT | New GR RT | RT ratio | Q_norm |\n")
        stream.write("| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |\n")
        for row in rows:
            if row.get("status") == "MISSING":
                stream.write(f"| {row['benchmark']} | NA | NA | NA | NA | NA | NA | NA | NA | NA | NA | NA | NA | NA |\n")
                continue
            stream.write("| {benchmark} | {ref_wl_um} | {total_wl_um} | {wl_change_pct} | {ref_vias} | {total_vias} | {via_change_pct} | {ref_hbts} | {hbt} | {hbt_change_pct} | {ref_gr_rt_s} | {new_gr_rt_s} | {rt_ratio} | {q_norm} |\n".format(
                **{k: fmt(v) if k not in ("benchmark",) else v for k, v in row.items()}))
    stream = (args.detail_root / "summary.md").open("a")
    stream.write("\n`Q_norm` is the version-selection metric defined as the mean over benchmarks of "
                 "`0.5 * DetailedWL_new / DetailedWL_ref + 0.5 * HBT_new / HBT_ref`; lower is better. "
                 "It is not the router's internal objective.\n")
    stream.close()
    with (args.detail_root / "runtime_summary.csv").open("w", newline="") as stream:
        writer = csv.writer(stream)
        writer.writerow(["benchmark", "top_detail_s", "bottom_detail_s", "detail_sum_s", "detail_wall_s", "global_routing_s", "end_to_end_wall_s"])
        for row in rows:
            if row.get("status") == "MISSING":
                continue
            top_s = row.get("top_detail_s") or 0
            bottom_s = row.get("bottom_detail_s") or 0
            writer.writerow([row["benchmark"], top_s, bottom_s, top_s + bottom_s,
                             row.get("detail_wall_s"), row.get("new_gr_rt_s"),
                             (row.get("detail_wall_s") or 0) + (row.get("new_gr_rt_s") or 0)])
    complete = [row for row in rows if row.get("status") == "PASSED"]
    if complete:
        def mean(values):
            values = [v for v in values if v is not None]
            return sum(values) / len(values) if values else None
        summary = {
            "cases": len(complete),
            "mean_wl_change_pct": mean([r["wl_change_pct"] for r in complete]),
            "mean_via_change_pct": mean([r["via_change_pct"] for r in complete]),
            "mean_hbt_change_pct": mean([r["hbt_change_pct"] for r in complete]),
            "mean_rt_ratio": mean([r["rt_ratio"] for r in complete]),
            "wl_better_count": sum(1 for r in complete if (r["wl_change_pct"] or 0) < 0),
            "hbt_better_count": sum(1 for r in complete if (r["hbt_change_pct"] or 0) < 0),
            "both_better_count": sum(1 for r in complete
                                     if (r["wl_change_pct"] or 0) < 0 and (r["hbt_change_pct"] or 0) < 0),
            "q_norm": mean([r["q_norm"] for r in complete]),
            "rt_4x_count": sum(1 for r in complete if r["rt_ratio"] is not None and r["rt_ratio"] <= 4),
            "rt_5x_count": sum(1 for r in complete if r["rt_ratio"] is not None and r["rt_ratio"] <= 5),
        }
    else:
        summary = {"cases": 0}
    (args.detail_root / "validation_report.json").write_text(json.dumps(
        {"rows": rows, "aggregate": summary}, indent=2) + "\n")
    print(json.dumps({"aggregate": summary, "rows": [
        {k: row.get(k) for k in ("benchmark", "status", "total_wl_um", "total_vias", "hbt", "total_drc")}
        for row in rows]}, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
