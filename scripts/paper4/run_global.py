#!/usr/bin/env python3
"""Run F2F-JDAG global routing on the seven paired F2F benchmarks.

Every benchmark owns a fresh output directory.  Input DEFs are never modified;
the manifest records SHA-256 fingerprints for the original LEF/DEF files.
"""
import argparse
import csv
import json
import os
from pathlib import Path
import subprocess
import sys
import time
import concurrent.futures

sys.path.insert(0, str(Path(__file__).resolve().parent))
from generate_manifest import CASES, manifest  # noqa: E402


DEFAULT_BUDGETS = {
    "aes": (30.0, 20.0),
    "tinyRocket": (60.0, 30.0),
    "ethmac": (60.0, 30.0),
    "mor1kx": (120.0, 60.0),
    "jpegencode": (300.0, 120.0),
    "ariane": (240.0, 120.0),
    "bp": (400.0, 180.0),
}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--cases", nargs="+", choices=CASES, default=CASES)
    parser.add_argument("--jobs", type=int, default=1)
    parser.add_argument("--workdir", type=Path, required=True,
                        help="Directory containing POWV9.dat/POST9.dat and the binary")
    parser.add_argument("--options", type=Path)
    parser.add_argument("--budgets", type=Path)
    parser.add_argument("--threads", type=int, default=1)
    parser.add_argument("--overwrite", action="store_true")
    args = parser.parse_args()
    binary = args.binary.resolve()
    workdir = args.workdir.resolve()
    output = args.output.resolve()
    options = json.loads(args.options.read_text()) if args.options else {}
    budgets = dict(DEFAULT_BUDGETS)
    if args.budgets:
        budgets.update({k: tuple(v) for k, v in json.loads(args.budgets.read_text()).items()})
    output.mkdir(parents=True, exist_ok=True)

    def run(case):
        budget = budgets[case]
        seed_seconds, stage_seconds = budget[0], budget[1]
        stage3_override = budget[2] if len(budget) > 2 else None
        job = output / case
        if job.exists() and any(job.iterdir()) and not args.overwrite:
            raise SystemExit(f"Refusing to overwrite nonempty {job}")
        job.mkdir(parents=True, exist_ok=True)
        case_options = dict(options)
        if stage3_override is not None:
            case_options["jdag_stage3_seconds"] = stage3_override
        data = manifest(case, stage_seconds, seed_seconds, case_options)
        (job / "manifest.json").write_text(json.dumps(data, indent=2) + "\n")
        (job / "config.json").write_text(json.dumps(data, indent=2) + "\n")
        (job / "input_manifest.json").write_text(json.dumps({
            "case": case, "files": data["provenance"]["files"],
            "cut_ports": data["provenance"]["cut_ports"],
            "hbt_sites": data["provenance"]["hbt_sites"],
        }, indent=2) + "\n")
        outdir = job / "output"
        if outdir.exists():
            if args.overwrite:
                import shutil
                shutil.rmtree(outdir)
            else:
                raise SystemExit(f"Refusing to overwrite {outdir}")
        command = [str(binary), "-native", str(job / "manifest.json"),
                   "-output", str(outdir), "-threads", str(args.threads)]
        started = time.monotonic()
        with (job / "run.log").open("w") as log:
            with (job / "time.log").open("w") as timing:
                proc = subprocess.run(
                    ["/usr/bin/time", "-f", "%e %M", "-o", str(job / "time.log"),
                     *command],
                    cwd=workdir, stdout=log, stderr=subprocess.STDOUT)
        wall = time.monotonic() - started
        stats_path = outdir / "routing_statistics.json"
        stats = json.loads(stats_path.read_text()) if stats_path.exists() else {}
        timed_wall, timed_rss = wall, None
        for line in (job / "time.log").read_text().splitlines():
            parts = line.split()
            if len(parts) >= 2:
                try:
                    timed_wall, timed_rss = float(parts[0]), int(parts[1])
                except ValueError:
                    pass
        process = {
            "case": case, "status": stats.get("status", "PROCESS_ERROR"),
            "exit_code": proc.returncode, "wall_seconds": wall,
            "process_wall_seconds": timed_wall,
            "max_rss_kb": timed_rss,
            "command": command, "workdir": str(workdir),
            "seed_seconds": seed_seconds, "stage_seconds": stage_seconds,
            "threads": args.threads,
        }
        (job / "process.json").write_text(json.dumps(process, indent=2) + "\n")
        metrics = stats.get("metrics") or {}
        return {
            "benchmark": case, "status": process["status"], "exit_code": proc.returncode,
            "total_nets": stats.get("total_nets"), "cross_die_nets": stats.get("cross_die_nets"),
            "routed_nets": stats.get("routed_nets"), "unrouted_nets": stats.get("unrouted_nets"),
            "gr_wl_um": metrics.get("wirelength_um"), "gr_vias": metrics.get("via_count"),
            "gr_hbt": stats.get("used_hbt"), "wire_overflow": stats.get("wire_overflow"),
            "hbt_conflict": stats.get("hbt_conflict_count"),
            "stage1_s": stats.get("stage1_seconds"), "stage2_s": stats.get("stage2_seconds"),
            "stage3_s": stats.get("stage3_seconds"),
            "gr_seconds": stats.get("global_routing_seconds"),
            "wall_s": process["process_wall_seconds"], "peak_rss_kb": process["max_rss_kb"],
            "log": str(job / "run.log"),
        }

    rows = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as pool:
        futures = {pool.submit(run, case): case for case in args.cases}
        for future in concurrent.futures.as_completed(futures):
            rows.append(future.result())
    rows.sort(key=lambda row: CASES.index(row["benchmark"]))
    fields = list(rows[0].keys()) if rows else []
    with (output / "summary.csv").open("w", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=fields)
        writer.writeheader()
        writer.writerows(rows)
    with (output / "summary.md").open("w") as stream:
        stream.write("# F2F-JDAG Round 1 global routing\n\n")
        stream.write("| Benchmark | Status | GR WL (um) | GR Vias | HBT | Overflow | Unrouted | Stage1 (s) | Stage2 (s) | Stage3 (s) | GR (s) | Wall (s) |\n")
        stream.write("| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |\n")
        for row in rows:
            stream.write("| {benchmark} | {status} | {gr_wl_um} | {gr_vias} | {gr_hbt} | {wire_overflow} |"
                         " {unrouted_nets} | {stage1_s} | {stage2_s} | {stage3_s} | {gr_seconds} | {wall_s} |\n".format(**row))
    print(json.dumps(rows, indent=2))
    return 0 if all(row["exit_code"] == 0 for row in rows) else 2


if __name__ == "__main__":
    raise SystemExit(main())
