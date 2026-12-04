#!/usr/bin/env python3
"""Compare two F2F-JDAG global-routing rounds and emit iteration_comparison."""
import argparse
import csv
import json
from pathlib import Path

CASES = ["aes", "tinyRocket", "ethmac", "mor1kx", "jpegencode", "ariane", "bp"]


def load(root, case):
    path = root / case / "output" / "routing_statistics.json"
    if not path.exists():
        return None
    stats = json.loads(path.read_text())
    metrics = stats.get("metrics") or {}
    return {
        "status": stats.get("status"),
        "wl": metrics.get("wirelength_um"),
        "vias": metrics.get("via_count"),
        "hbt": stats.get("used_hbt"),
        "overflow": stats.get("wire_overflow"),
        "unrouted": stats.get("unrouted_nets"),
        "gr_s": stats.get("global_routing_seconds"),
        "wall_s": stats.get("process_wall_seconds"),
    }


def pct(new, old):
    if new is None or not old:
        return None
    return 100.0 * (new - old) / old


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("round_a", type=Path)
    parser.add_argument("round_b", type=Path)
    parser.add_argument("--label-a", default="round_a")
    parser.add_argument("--label-b", default="round_b")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    rows = []
    for case in CASES:
        a, b = load(args.round_a, case), load(args.round_b, case)
        if a is None and b is None:
            continue
        a = a or {}
        b = b or {}
        rows.append({
            "benchmark": case,
            "status_a": a.get("status"), "status_b": b.get("status"),
            "wl_a": a.get("wl"), "wl_b": b.get("wl"), "wl_change_pct": pct(b.get("wl"), a.get("wl")),
            "vias_a": a.get("vias"), "vias_b": b.get("vias"), "vias_change_pct": pct(b.get("vias"), a.get("vias")),
            "hbt_a": a.get("hbt"), "hbt_b": b.get("hbt"), "hbt_change_pct": pct(b.get("hbt"), a.get("hbt")),
            "overflow_a": a.get("overflow"), "overflow_b": b.get("overflow"),
            "unrouted_a": a.get("unrouted"), "unrouted_b": b.get("unrouted"),
            "gr_s_a": a.get("gr_s"), "gr_s_b": b.get("gr_s"), "gr_change_pct": pct(b.get("gr_s"), a.get("gr_s")),
            "wall_s_a": a.get("wall_s"), "wall_s_b": b.get("wall_s"),
        })
    args.output.parent.mkdir(parents=True, exist_ok=True)
    fields = list(rows[0].keys()) if rows else []
    with args.output.open("w", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=fields)
        writer.writeheader()
        writer.writerows(rows)
    print(json.dumps(rows, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
