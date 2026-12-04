#!/usr/bin/env python3
"""Aggregate nested C++ module timings for a routing round."""
import argparse
import csv
import json
from pathlib import Path

CASES = ["aes", "tinyRocket", "ethmac", "mor1kx", "jpegencode", "ariane", "bp"]
FIELDS = ["initialization_seconds", "flute_seconds", "dag_build_seconds",
          "joint_dp_seconds", "dp_attach_seconds", "dp_core_seconds",
          "backtrace_seconds", "validation_seconds", "commit_seconds",
          "maze_seconds", "guide_output_seconds", "global_routing_seconds"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path)
    args = parser.parse_args()
    rows = []
    for case in CASES:
        path = args.root / case / "output" / "routing_statistics.json"
        if not path.exists():
            continue
        stats = json.loads(path.read_text())
        row = {"benchmark": case}
        for field in FIELDS:
            row[field] = stats.get(field)
        row["process_wall_seconds"] = stats.get("process_wall_seconds")
        row["dag_nodes"] = stats.get("dag_nodes")
        row["dag_edges"] = stats.get("dag_edges")
        row["dp_calls"] = stats.get("dp_calls")
        row["bs_jdp_nodes"] = stats.get("bs_jdp_nodes")
        row["interval_dp_nodes"] = stats.get("interval_dp_nodes")
        row["single_stream_dp_nodes"] = stats.get("single_stream_dp_nodes")
        rows.append(row)
    fields = list(rows[0].keys()) if rows else []
    with (args.root / "module_runtime.csv").open("w", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=fields)
        writer.writeheader()
        writer.writerows(rows)
    with (args.root / "module_runtime.md").open("w") as stream:
        stream.write("# Module runtime (seconds; nested scopes may overlap)\n\n")
        stream.write("| Benchmark | FLUTE | DAG build | DP attach | DP core | DP total | Backtrace | Validation | Commit | Maze | Guide output | GR total | Wall |\n")
        stream.write("| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |\n")
        for row in rows:
            stream.write("| {benchmark} | {flute_seconds} | {dag_build_seconds} | {dp_attach_seconds} |"
                         " {dp_core_seconds} | {joint_dp_seconds} | {backtrace_seconds} |"
                         " {validation_seconds} | {commit_seconds} | {maze_seconds} |"
                         " {guide_output_seconds} | {global_routing_seconds} | {process_wall_seconds} |\n".format(**row))
    print(json.dumps(rows, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
