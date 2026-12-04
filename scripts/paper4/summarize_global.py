#!/usr/bin/env python3
"""Summarize one F2F-JDAG round from the structured routing statistics."""
import argparse
import csv
import json
from pathlib import Path

CASES = ["aes", "tinyRocket", "ethmac", "mor1kx", "jpegencode", "ariane", "bp"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path)
    parser.add_argument("--reference", type=Path,
                        default=Path("result-3/paper4/reference_h3d.csv"))
    args = parser.parse_args()
    reference = {row["benchmark"]: row for row in csv.DictReader(args.reference.open())}
    rows = []
    for case in CASES:
        stats_path = args.root / case / "output" / "routing_statistics.json"
        process_path = args.root / case / "process.json"
        if not stats_path.exists():
            rows.append({"benchmark": case, "status": "MISSING"})
            continue
        stats = json.loads(stats_path.read_text())
        process = json.loads(process_path.read_text()) if process_path.exists() else {}
        metrics = stats.get("metrics") or {}
        ref = reference.get(case, {})
        hbt = stats.get("used_hbt")
        ref_hbt = float(ref.get("hbts", 0) or 0)
        ref_rt = float(ref.get("gr_rt_s", 0) or 0)
        wall = process.get("process_wall_seconds") or stats.get("process_wall_seconds")
        rows.append({
            "benchmark": case, "status": stats.get("status"),
            "gr_wl_um": metrics.get("wirelength_um"), "gr_vias": metrics.get("via_count"),
            "ref_hbts": ref.get("hbts"), "new_hbts": hbt,
            "hbt_change_pct": (100.0 * (hbt - ref_hbt) / ref_hbt) if hbt is not None and ref_hbt else None,
            "wire_overflow": stats.get("wire_overflow"), "unrouted": stats.get("unrouted_nets"),
            "hbt_conflict": stats.get("hbt_conflict_count"),
            "ref_gr_rt_s": ref_rt, "new_gr_rt_s": stats.get("global_routing_seconds"),
            "rt_ratio": (stats.get("global_routing_seconds") / ref_rt) if ref_rt else None,
            "peak_rss_kb": stats.get("peak_rss_kb") or process.get("max_rss_kb"),
            "stage1_s": stats.get("stage1_seconds"), "stage2_s": stats.get("stage2_seconds"),
            "stage3_s": stats.get("stage3_seconds"), "wall_s": wall,
            "total_objective": stats.get("total_objective"),
        })
    fields = []
    for row in rows:
        for key in row:
            if key not in fields:
                fields.append(key)
    with (args.root / "summary.csv").open("w", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=fields)
        writer.writeheader()
        writer.writerows(rows)
    with (args.root / "summary.md").open("w") as stream:
        stream.write("# F2F-JDAG global routing summary\n\n")
        stream.write("| Benchmark | Status | GR WL (um) | GR Vias | Ref HBTs | New HBTs | HBT change % | Overflow | Unrouted | HBT conflict | Ref GR RT (s) | New GR RT (s) | RT ratio | Peak RSS (KB) |\n")
        stream.write("| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |\n")
        def fmt(value, digits=2):
            if value is None:
                return "NA"
            if isinstance(value, float):
                return f"{value:.{digits}f}"
            return str(value)
        for row in rows:
            if row.get("status") == "MISSING":
                stream.write(f"| {row['benchmark']} | MISSING | NA | NA | NA | NA | NA |"
                             " NA | NA | NA | NA | NA | NA | NA |\n")
                continue
            stream.write("| {benchmark} | {status} | {gr_wl_um} | {gr_vias} | {ref_hbts} | {new_hbts} |"
                         " {hbt_change_pct} | {wire_overflow} | {unrouted} | {hbt_conflict} |"
                         " {ref_gr_rt_s} | {new_gr_rt_s} | {rt_ratio} | {peak_rss_kb} |\n".format(
                             **{k: fmt(v, 2) if k not in ("benchmark", "status") else (v if v is not None else "NA")
                                for k, v in row.items()}))
    with (args.root / "stage_runtime.csv").open("w", newline="") as stream:
        writer = csv.writer(stream)
        writer.writerow(["benchmark", "stage1_s", "stage2_s", "stage3_s", "other_s", "total_gr_s", "wall_s"])
        for row in rows:
            s1 = row.get("stage1_s") or 0
            s2 = row.get("stage2_s") or 0
            s3 = row.get("stage3_s") or 0
            total = row.get("new_gr_rt_s") or 0
            writer.writerow([row["benchmark"], s1, s2, s3, max(0, total - s1 - s2 - s3), total, row.get("wall_s")])
    print(json.dumps(rows, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
