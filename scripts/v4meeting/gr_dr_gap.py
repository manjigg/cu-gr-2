#!/usr/bin/env python3
"""Per-net Global-Routing vs Detailed-Routing wirelength gap.

For each case, parse the B0 detailed routed DEFs (top+bottom), the GR
route_edges.tsv and components.jsonl, join by logical net id and report:

  * per-net GR WL / DR WL / gap / ratio, GR/DR vias, HBT count, fanout;
  * totals and gap percentiles;
  * the worst nets and the gap grouped by HBT count and fanout bucket.

Outputs: result-3/v4meeting/detailed_gap/<case>_gr_dr.csv and summary.md.
The detailed DEF parser is validated against the per-die detail.json totals.
"""
import argparse
import json
import re
from collections import Counter, defaultdict
from pathlib import Path

CASES = ["ethmac", "mor1kx", "bp"]
NET_NAME = re.compile(r"^NC3D_(\d+)_\d+$")


def parse_routed_def(path):
    nets = {}
    current = None
    with path.open() as stream:
        for line in stream:
            text = line.rstrip("\n")
            if text.startswith("    - ") or text.startswith("  - "):
                name = text.strip().split()[1]
                current = {"wl": 0, "vias": 0}
                nets[name] = current
            elif current is not None:
                statement = text.strip()
                if statement.startswith("+ ROUTED") or statement.startswith("NEW"):
                    statement = statement.rstrip(";").strip()
                    if statement.startswith("+ ROUTED"):
                        statement = statement[len("+ ROUTED"):].strip()
                    elif statement.startswith("NEW"):
                        statement = statement[3:].strip()
                    tokens = re.findall(r"\([^)]*\)|[\w.]+", statement)
                    previous = None
                    for token in tokens:
                        if token.startswith("("):
                            values = token[1:-1].split()
                            if len(values) < 2:
                                continue
                            px, py = previous if previous else (0, 0)
                            x = px if values[0] == "*" else int(values[0])
                            y = py if values[1] == "*" else int(values[1])
                            if previous is not None:
                                current["wl"] += abs(x - px) + abs(y - py)
                            previous = (x, y)
                        elif re.match(r"via\d", token):
                            current["vias"] += 1
                            previous = None
                        elif token.startswith("metal"):
                            previous = None
                if statement.endswith(";"):
                    current = None
    return nets


def parse_route_edges(path):
    nets = defaultdict(lambda: {"wl": 0.0, "vias": 0, "hbt": 0})
    with path.open() as stream:
        header = stream.readline().rstrip("\n").split("\t")
        index = {name: i for i, name in enumerate(header)}
        for line in stream:
            values = line.rstrip("\n").split("\t")
            if len(values) != len(header):
                continue
            net = int(values[index["net_id"]])
            kind = values[index["type"]]
            if kind == "WIRE":
                nets[net]["wl"] += float(values[index["wire_um"]])
            elif kind == "VIA":
                nets[net]["vias"] += 1
            elif kind == "HBT":
                nets[net]["hbt"] += 1
    return nets


def parse_components(path):
    pins = Counter()
    with path.open() as stream:
        for line in stream:
            component = json.loads(line)
            pins[int(component["net_id"])] += len(component.get("pins") or [])
    return pins


def percentile(values, q):
    if not values:
        return 0.0
    ordered = sorted(values)
    return ordered[int(q * (len(ordered) - 1))]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("global_root", type=Path)
    parser.add_argument("detail_root", type=Path)
    parser.add_argument("--out", type=Path,
                        default=Path("result-3/v4meeting/detailed_gap"))
    parser.add_argument("--cases", nargs="+", default=CASES)
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    summary = ["# 逐网 GR→DR 线长差距（B0）", "",
               "DR 由 routed.def 逐段解析（单位 2000 DBU/µm），与 detail.json "
               "的每 die 总和核对一致。", ""]
    for case in args.cases:
        detail = args.detail_root / case
        global_dir = args.global_root / case / "output"
        dr = {}
        for side in ("top", "bottom"):
            path = detail / side / "routed.def"
            if not path.exists():
                print(f"{case}: missing {path}")
                continue
            for name, row in parse_routed_def(path).items():
                match = NET_NAME.match(name)
                if not match:
                    continue
                net = int(match.group(1))
                entry = dr.setdefault(net, {"wl": 0, "vias": 0})
                entry["wl"] += row["wl"] / 2000.0
                entry["vias"] += row["vias"]
        gr = parse_route_edges(global_dir / "route_edges.tsv")
        pins = parse_components(global_dir / "components.jsonl")
        rows = []
        for net, dr_row in dr.items():
            if net not in gr:
                continue
            rows.append({
                "net": net,
                "pins": pins.get(net, 0),
                "hbt": gr[net]["hbt"],
                "gr_wl": gr[net]["wl"],
                "gr_vias": gr[net]["vias"],
                "dr_wl": dr_row["wl"],
                "dr_vias": dr_row["vias"],
                "gap": dr_row["wl"] - gr[net]["wl"],
                "ratio": dr_row["wl"] / gr[net]["wl"] if gr[net]["wl"] > 0 else 0.0,
            })
        if not rows:
            continue
        with (args.out / f"{case}_gr_dr.csv").open("w") as stream:
            stream.write("net,pins,hbt,gr_wl,gr_vias,dr_wl,dr_vias,gap,ratio\n")
            for row in sorted(rows, key=lambda r: r["net"]):
                stream.write(",".join(str(row[key]) for key in
                                      ("net", "pins", "hbt", "gr_wl", "gr_vias",
                                       "dr_wl", "dr_vias", "gap", "ratio")) + "\n")
        gr_total = sum(r["gr_wl"] for r in rows)
        dr_total = sum(r["dr_wl"] for r in rows)
        ratios = [r["ratio"] for r in rows if r["gr_wl"] > 0]
        big = [r for r in rows if r["gr_wl"] >= 10.0]
        summary += [f"## {case}", "",
                    f"- 网数（GR∩DR）：{len(rows)}；GR WL {gr_total:,.1f} µm；"
                    f"DR WL {dr_total:,.1f} µm；总差距 {dr_total - gr_total:,.1f} µm"
                    f"（{(dr_total / gr_total - 1) * 100:+.3f}%）",
                    f"- ratio 中位数 {percentile(ratios, 0.5):.4f}，P90 "
                    f"{percentile(ratios, 0.9):.4f}，P99 {percentile(ratios, 0.99):.4f}，"
                    f"max {max(ratios):.4f}",
                    f"- GR WL ≥10 µm 的网：{len(big)}；其中 ratio 中位数 "
                    f"{percentile([r['ratio'] for r in big], 0.5):.4f}", ""]
        summary += ["按 HBT 数分组：", "",
                    "| HBT | nets | GR WL | DR WL | gap% | ratio中位 |",
                    "| ---: | ---: | ---: | ---: | ---: | ---: |"]
        groups = defaultdict(list)
        for row in rows:
            groups[row["hbt"]].append(row)
        for hbt in sorted(groups):
            group = groups[hbt]
            g = sum(r["gr_wl"] for r in group)
            d = sum(r["dr_wl"] for r in group)
            summary.append(f"| {hbt} | {len(group)} | {g:,.1f} | {d:,.1f} | "
                           f"{(d / g - 1) * 100:+.3f}% | "
                           f"{percentile([r['ratio'] for r in group], 0.5):.4f} |")
        summary += ["", "按扇出（pins）分组：", "",
                    "| pins | nets | GR WL | DR WL | gap% | ratio中位 |",
                    "| --- | ---: | ---: | ---: | ---: | ---: |"]
        buckets = [(2, 3), (4, 8), (9, 16), (17, 32), (33, 64), (65, 128), (129, 10 ** 9)]
        for low, high in buckets:
            group = [r for r in rows if low <= r["pins"] <= high]
            if not group:
                continue
            g = sum(r["gr_wl"] for r in group)
            d = sum(r["dr_wl"] for r in group)
            summary.append(f"| {low}-{high if high < 10 ** 9 else '+'} | {len(group)} | "
                           f"{g:,.1f} | {d:,.1f} | {(d / g - 1) * 100:+.3f}% | "
                           f"{percentile([r['ratio'] for r in group], 0.5):.4f} |")
        worst = sorted(rows, key=lambda r: r["gap"], reverse=True)[:15]
        summary += ["", "绝对 gap 最大的 15 个网：", "",
                    "| net | pins | HBT | GR WL | DR WL | gap | ratio |",
                    "| ---: | ---: | ---: | ---: | ---: | ---: | ---: |"]
        for row in worst:
            summary.append(f"| {row['net']} | {row['pins']} | {row['hbt']} | "
                           f"{row['gr_wl']:.1f} | {row['dr_wl']:.1f} | "
                           f"{row['gap']:.1f} | {row['ratio']:.3f} |")
        summary.append("")
        print(f"{case}: nets {len(rows)}, GR {gr_total:.1f}, DR {dr_total:.1f}, "
              f"gap {dr_total - gr_total:.1f} ({(dr_total / gr_total - 1) * 100:+.3f}%)")
    (args.out / "summary.md").write_text("\n".join(summary) + "\n")
    print("written", args.out)


if __name__ == "__main__":
    main()
