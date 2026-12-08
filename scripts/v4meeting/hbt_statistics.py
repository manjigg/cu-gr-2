#!/usr/bin/env python3
"""Stage-2 HBT resource statistics over a global-routing result tree.

Reads <global_root>/<case>/{manifest.json,output/} for the seven benchmarks and
writes hbt_statistics.csv, hbt_distribution.csv, per-case heatmaps and a
markdown report under result-3/v4meeting/hbt_statistics/.

Metrics:
  * net classes (total / cross-die / single-die) and nets that use HBT;
  * legal vs theoretical HBT array positions and global utilization;
  * per-tile local utilization, max and P95;
  * HBT-count distribution and the wirelength/via share of multi-HBT nets;
  * high-fanout Stage-3 time buckets and the slowest nets;
  * HBT candidate pressure counters when the run recorded them.
"""
import argparse
import json
import math
import statistics
from collections import Counter, defaultdict
from pathlib import Path

CASES = ["aes", "tinyRocket", "ethmac", "mor1kx", "jpegencode", "ariane", "bp"]


def pct(values, q):
    if not values:
        return 0.0
    ordered = sorted(values)
    index = int(q * (len(ordered) - 1))
    return ordered[index]


def load_case(root, case, tiles):
    base = root / case
    manifest = json.loads((base / "manifest.json").read_text())
    stats = json.loads((base / "output" / "routing_statistics.json").read_text())
    sites = manifest["bonding"]["sites"]
    pitch = manifest["bonding"]["pitch"]
    origin = manifest["bonding"]["origin"]
    legal = {}
    for site in sites:
        legal[site["id"]] = tuple(site["xy"])
    assignments = []
    hbt_path = base / "output" / "hbt_assignment.tsv"
    if hbt_path.exists():
        rows = hbt_path.read_text().splitlines()
        header = rows[0].split("\t")
        for line in rows[1:]:
            values = line.split("\t")
            assignments.append(dict(zip(header, values)))
    net_hbt = Counter()
    used_sites = set()
    for row in assignments:
        net_hbt[int(row["net_id"])] += 1
        used_sites.add(int(row["site_id"]))
    net_wire = defaultdict(float)
    net_vias = Counter()
    net_edges_hbt = Counter()
    edges_path = base / "output" / "route_edges.tsv"
    if edges_path.exists():
        with edges_path.open() as stream:
            header = stream.readline().rstrip("\n").split("\t")
            for line in stream:
                values = line.rstrip("\n").split("\t")
                if len(values) != len(header):
                    continue
                row = dict(zip(header, values))
                net = int(row["net_id"])
                if row["type"] == "WIRE":
                    net_wire[net] += float(row["wire_um"])
                elif row["type"] == "VIA":
                    net_vias[net] += 1
                elif row["type"] == "HBT":
                    net_edges_hbt[net] += 1
    # Theoretical array: the regular origin+pitch lattice covering the legal
    # sites' extents.  Keepouts remove positions; we report both values.
    xs = sorted({xy[0] for xy in legal.values()})
    ys = sorted({xy[1] for xy in legal.values()})
    nx = len(xs)
    ny = len(ys)
    theoretical = nx * ny
    # Local utilization: divide the array index space into tiles x tiles.
    tile_legal = Counter()
    tile_used = Counter()
    x_index = {x: i for i, x in enumerate(xs)}
    y_index = {y: i for i, y in enumerate(ys)}
    for site_id, xy in legal.items():
        ix = x_index.get(xy[0])
        iy = y_index.get(xy[1])
        if ix is None or iy is None:
            continue
        key = (ix * tiles // max(1, nx), iy * tiles // max(1, ny))
        tile_legal[key] += 1
        if site_id in used_sites:
            tile_used[key] += 1
    tile_util = {key: tile_used.get(key, 0) / tile_legal[key]
                 for key in tile_legal if tile_legal[key]}
    return dict(
        case=case, manifest=manifest, stats=stats, legal=legal,
        assignments=assignments, net_hbt=net_hbt, used_sites=used_sites,
        net_wire=net_wire, net_vias=net_vias, net_edges_hbt=net_edges_hbt,
        xs=xs, ys=ys, theoretical=theoretical, tile_legal=tile_legal,
        tile_used=tile_used, tile_util=tile_util,
        pitch=pitch, origin=origin,
    )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("global_root", type=Path)
    parser.add_argument("--out", type=Path,
                        default=Path("result-3/v4meeting/hbt_statistics"))
    parser.add_argument("--tiles", type=int, default=20)
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    rows = []
    dist_rows = []
    slow_rows = []
    for case in CASES:
        data = load_case(args.global_root, case, args.tiles)
        stats = data["stats"]
        total = int(stats.get("total_nets", 0))
        cross = int(stats.get("cross_die_nets", 0) or 0)
        single = max(0, total - cross)
        hbt_nets = len(data["net_hbt"])
        used = len(data["used_sites"])
        legal = len(data["legal"])
        util = used / legal if legal else 0.0
        tile_values = list(data["tile_util"].values())
        tile_p95 = pct(tile_values, 0.95)
        tile_max = max(tile_values) if tile_values else 0.0
        distribution = Counter(data["net_hbt"].values())
        multi_wire = sum(w for net, w in data["net_wire"].items()
                         if data["net_hbt"].get(net, 0) >= 2)
        multi_vias = sum(v for net, v in data["net_vias"].items()
                         if data["net_hbt"].get(net, 0) >= 2)
        all_wire = sum(data["net_wire"].values())
        all_vias = sum(data["net_vias"].values())
        pressure = stats.get("hbt_stats")
        buckets = stats.get("stage3_pin_buckets") or []
        slow = stats.get("stage3_slowest_nets") or []
        for item in slow[:5]:
            slow_rows.append({"case": case, **item})
        rows.append({
            "case": case,
            "total_nets": total,
            "cross_die_nets": cross,
            "single_die_nets": single,
            "hbt_nets": hbt_nets,
            "legal_sites": legal,
            "theoretical_sites": data["theoretical"],
            "used_sites": used,
            "hbt_assignments": int(stats.get("hbt_assignments", 0) or 0),
            "global_util": util,
            "tile_max_util": tile_max,
            "tile_p95_util": tile_p95,
            "hbt1_nets": distribution.get(1, 0),
            "hbt2_nets": distribution.get(2, 0),
            "hbt3plus_nets": sum(v for k, v in distribution.items() if k >= 3),
            "multi_hbt_wire_um": multi_wire,
            "all_wire_um": all_wire,
            "multi_hbt_wire_share": multi_wire / all_wire if all_wire else 0.0,
            "multi_hbt_vias": multi_vias,
            "all_vias": all_vias,
            "site_checks": (pressure or {}).get("site_checks"),
            "reject_occupied": (pressure or {}).get("reject_occupied"),
            "reject_spacing": (pressure or {}).get("reject_spacing"),
        })
        for k in sorted(distribution):
            nets = [net for net, count in data["net_hbt"].items() if count == k]
            wire = sum(data["net_wire"].get(net, 0.0) for net in nets)
            vias = sum(data["net_vias"].get(net, 0) for net in nets)
            dist_rows.append({"case": case, "hbt_count": k, "nets": len(nets),
                              "wire_um": wire, "vias": vias})
        # Heatmap: one line per tile with legal/used/utilization.
        heat = args.out / f"hbt_heatmap_{case}.tsv"
        with heat.open("w") as stream:
            stream.write("ix\tiy\tlegal\tused\tutil\n")
            for key in sorted(data["tile_legal"]):
                stream.write(f"{key[0]}\t{key[1]}\t{data['tile_legal'][key]}\t"
                             f"{data['tile_used'].get(key, 0)}\t"
                             f"{data['tile_util'].get(key, 0.0):.6f}\n")
        # Pin-count buckets (Stage-3 search cost by fanout).
        for item in buckets:
            item = dict(item)
            item["case"] = case
            # keep as-is; stored in the markdown below
        data["buckets"] = buckets
        rows[-1]["_buckets"] = buckets
    # CSV output
    fieldnames = [key for key in rows[0] if not key.startswith("_")]
    with (args.out / "hbt_statistics.csv").open("w") as stream:
        stream.write(",".join(fieldnames) + "\n")
        for row in rows:
            stream.write(",".join(str(row.get(key, "")) for key in fieldnames) + "\n")
    with (args.out / "hbt_distribution.csv").open("w") as stream:
        stream.write("case,hbt_count,nets,wire_um,vias\n")
        for row in dist_rows:
            stream.write(f"{row['case']},{row['hbt_count']},{row['nets']},"
                         f"{row['wire_um']:.3f},{row['vias']}\n")
    with (args.out / "hbt_slowest_nets.csv").open("w") as stream:
        stream.write("case,net,pins,seconds\n")
        for row in slow_rows:
            stream.write(f"{row['case']},{row.get('net')},{row.get('pins')},"
                         f"{row.get('seconds')}\n")
    # Markdown report
    lines = ["# HBT 资源统计（B0: " + str(args.global_root) + "）", "",
             "全局利用率 = used_sites / legal_sites；局部利用率按 "
             f"{args.tiles}×{args.tiles} 阵列 tile 统计。", "",
             "| case | nets | cross | single | HBT nets | legal | theoretical | used | global util | tile max | tile P95 | HBT1 | HBT2 | HBT3+ |",
             "| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |"]
    for row in rows:
        lines.append("| {case} | {total_nets} | {cross_die_nets} | {single_die_nets} | "
                     "{hbt_nets} | {legal_sites} | {theoretical_sites} | {used_sites} | "
                     "{global_util:.4f} | {tile_max_util:.4f} | {tile_p95_util:.4f} | "
                     "{hbt1_nets} | {hbt2_nets} | {hbt3plus_nets} |".format(**row))
    lines += ["", "多 HBT 线网（≥2 个 HBT）的线长份额：", "",
              "| case | multi-HBT wire (um) | all wire (um) | share | multi-HBT vias | all vias |",
              "| --- | ---: | ---: | ---: | ---: | ---: |"]
    for row in rows:
        lines.append("| {case} | {multi_hbt_wire_um:.1f} | {all_wire_um:.1f} | "
                     "{multi_hbt_wire_share:.4f} | {multi_hbt_vias} | {all_vias} |".format(**row))
    lines += ["", "HBT 候选压力（新运行才记录；B0 为 NA）：", "",
              "| case | site checks | reject occupied | reject spacing |",
              "| --- | ---: | ---: | ---: |"]
    for row in rows:
        lines.append(f"| {row['case']} | {row['site_checks']} | {row['reject_occupied']} | "
                     f"{row['reject_spacing']} |")
    lines += ["", "Stage-3 高扇出时间桶（秒）：", ""]
    for row in rows:
        buckets = row.get("_buckets") or []
        if buckets:
            parts = [f"{b['pins_low']}-{b['pins_high']}: {b['attempts']} 次 / {b['seconds']:.2f}s"
                     for b in buckets if b.get("attempts")]
            if parts:
                lines.append(f"- **{row['case']}**: " + "; ".join(parts))
    lines += ["", "说明：", "",
              "* B0 的 hbt_stats 未记录（旧运行没有该计数器）；H1 新运行会带实际竞争/拒绝计数。",
              "* theoretical_sites 为按阵列 origin/pitch 覆盖 legal 站点范围的理论格点数；keepout 为空时与 legal 相同。",
              "* multi-HBT 份额来自 route_edges.tsv 的逐网线长与 HBT 数。"]
    (args.out / "hbt_statistics.md").write_text("\n".join(lines) + "\n")
    print(json.dumps({"cases": len(rows),
                      "out": str(args.out),
                      "total_used_hbt": sum(r["used_sites"] for r in rows)}, indent=1))


if __name__ == "__main__":
    main()
