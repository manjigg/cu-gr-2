#!/usr/bin/env python3
"""Detailed routing for the re-run of the released H3D binary under load.

Inputs: cu-gr-2/results_zyx_h3d/global/<benchmark>/ ; outputs:
cu-gr-2/results_zyx_h3d/detailed/<benchmark>/<die>/."""

import argparse
import concurrent.futures
import csv
import datetime
import json
import os
from pathlib import Path
import re
import subprocess
import time


ROOT = Path("/home/wanghh/h3d/h3d_zyx")
BENCHMARKS = ("tinyRocket", "aes", "ariane", "bp", "ethmac", "jpegencode", "mor1kx")
OUTPUT = Path("/home/wanghh/h3d/cu-gr-2/results_zyx_h3d/detailed")
GLOBAL = Path("/home/wanghh/h3d/cu-gr-2/results_zyx_h3d/global")
FIELDS = (
    "benchmark", "die", "status", "drc_count", "wire_length_um", "via_count",
    "dr_seconds", "wall_seconds", "max_rss_kb", "exit_code", "error",
)


def timestamp():
    return datetime.datetime.now().astimezone().isoformat(timespec="seconds")


def write_json(path, value):
    temporary = path.with_suffix(path.suffix + ".tmp")
    temporary.write_text(json.dumps(value, indent=2, ensure_ascii=False) + "\n")
    temporary.replace(path)


def hbt_used(benchmark, suffix=""):
    """HBT count used by the GR phase, printed in the released router log."""
    log = GLOBAL / benchmark / f"run{suffix}.log"
    if not log.is_file():
        return None
    values = re.findall(r"num used HBT:\s*(\d+)", log.read_text())
    return int(values[-1]) if values else None


def summarize(suffix=""):
    records = []
    for benchmark in BENCHMARKS:
        for die in ("top", "btm"):
            path = OUTPUT / f"{benchmark}{suffix}" / die / "result.json"
            if path.exists():
                records.append(json.loads(path.read_text()))
    temporary = OUTPUT / f"summary{suffix}.csv.tmp"
    with temporary.open("w", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=FIELDS, extrasaction="ignore")
        writer.writeheader()
        writer.writerows(records)
    temporary.replace(OUTPUT / f"summary{suffix}.csv")
    write_json(OUTPUT / f"status{suffix}.json", {"updated_at": timestamp(), "cases": records})
    benchmark_fields = (
        "benchmark", "completed_dies", "drc_count", "wire_length_um", "via_count",
        "hbt_count", "sum_wall_seconds",
    )
    temporary = OUTPUT / f"benchmark_summary{suffix}.csv.tmp"
    with temporary.open("w", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=benchmark_fields)
        writer.writeheader()
        for benchmark in BENCHMARKS:
            completed = [record for record in records
                         if record["benchmark"] == benchmark and record["status"] == "completed"]
            row = {"benchmark": benchmark, "completed_dies": len(completed)}
            if len(completed) == 2:
                for key in ("drc_count", "wire_length_um", "via_count"):
                    if all(key in record for record in completed):
                        row[key] = sum(record[key] for record in completed)
                row["sum_wall_seconds"] = round(sum(record["wall_seconds"] for record in completed), 2)
            row["hbt_count"] = hbt_used(benchmark, suffix)
            writer.writerow(row)
    temporary.replace(OUTPUT / f"benchmark_summary{suffix}.csv")


def run_case(benchmark, die, args):
    directory = OUTPUT / f"{benchmark}{args.suffix}" / die
    directory.mkdir(parents=True, exist_ok=True)
    result_path = directory / "result.json"
    if args.resume and result_path.exists():
        previous = json.loads(result_path.read_text())
        if previous.get("status") == "completed" and (directory / "routed.def").is_file():
            print(f"{timestamp()} SKIP {benchmark}/{die} (completed)", flush=True)
            return previous

    previous_files = [path for path in directory.iterdir() if path.is_file()]
    if previous_files:
        archive = directory / "previous_attempts" / datetime.datetime.now().strftime("%Y%m%d_%H%M%S_%f")
        archive.mkdir(parents=True)
        for path in previous_files:
            path.rename(archive / path.name)

    config_path = ROOT / "install" / "configs" / f"{benchmark}.json"
    config = json.loads(config_path.read_text())
    lef = (ROOT / "install" / "bin" / config["lef"]).resolve()
    inputs = Path("/home/wanghh/h3d/cu-gr-2/results_zyx_h3d/global") / benchmark
    source_def = inputs / f"{benchmark}{args.suffix}_{die}_hbt.place.def"
    guide = inputs / f"{benchmark}{args.suffix}_{die}.guide"
    command = [
        "/usr/bin/time", "-f",
        "wall_seconds=%e\nuser_seconds=%U\nsystem_seconds=%S\nmax_rss_kb=%M\nexit_code=%x",
        "-o", str(directory / "time.log"),
        args.openroad, "-no_init", "-exit", "-threads", str(args.threads),
        "-metrics", str(directory / "metrics.json"),
        str(ROOT / "scripts" / "h3d-detailed-route.tcl"),
    ]
    record = {
        "benchmark": benchmark, "die": die, "status": "running",
        "started_at": timestamp(), "threads": args.threads,
        "lef": str(lef), "input_def": str(source_def), "guide": str(guide),
        "output_directory": str(directory), "command": command,
    }
    write_json(result_path, record)
    print(f"{timestamp()} START {benchmark}/{die}", flush=True)
    started = time.monotonic()
    try:
        for path in (lef, source_def, guide):
            if not path.is_file() or path.stat().st_size == 0:
                raise RuntimeError(f"Missing or empty input: {path}")
        environment = dict(os.environ, H3D_LEF=str(lef), H3D_DEF=str(source_def),
                           H3D_GUIDE=str(guide), H3D_DR_OUTPUT=str(directory))
        with (directory / "openroad.log").open("w") as log:
            process = subprocess.run(command, cwd=directory, env=environment,
                                     stdout=log, stderr=subprocess.STDOUT, check=False)
        record["exit_code"] = process.returncode
        patterns = {
            "drc_count": (r"H3D_FINAL_DRC=(\d+)", int),
            "wire_length_um": (r"Total wire length = ([\d.eE+-]+) um\.", float),
            "via_count": (r"Total number of vias = (\d+)\.", int),
            "dr_seconds": (r"H3D_DR_SECONDS=([\d.eE+-]+)", float),
        }
        completed = False
        errors = []
        with (directory / "openroad.log").open(errors="replace") as log:
            for line in log:
                for key, (pattern, convert) in patterns.items():
                    match = re.search(pattern, line)
                    if match:
                        record[key] = convert(match.group(1))
                completed |= "H3D_DR_COMPLETED=1" in line
                if "[ERROR" in line or "H3D_DR_ERROR=" in line:
                    errors.append(line.strip())
        with (directory / "time.log").open() as log:
            for line in log:
                key, separator, value = line.strip().partition("=")
                if separator and key in ("wall_seconds", "user_seconds", "system_seconds"):
                    record[key] = float(value)
                elif separator and key == "max_rss_kb":
                    record[key] = int(value)
        routed = directory / "routed.def"
        valid_def = False
        if routed.is_file() and routed.stat().st_size:
            with routed.open("rb") as stream:
                stream.seek(max(0, routed.stat().st_size - 256))
                valid_def = b"END DESIGN" in stream.read()
        if (process.returncode == 0 and completed and valid_def
                and "drc_count" in record and (directory / "drc.rpt").is_file()):
            record["status"] = "completed"
        else:
            record["status"] = "failed"
            record["error"] = " | ".join(errors[-3:]) or "Incomplete routing/output; see openroad.log"
    except Exception as error:
        record["status"] = "failed"
        record["error"] = str(error)
    record.setdefault("wall_seconds", round(time.monotonic() - started, 3))
    record["finished_at"] = timestamp()
    write_json(result_path, record)
    print(f"{timestamp()} {record['status'].upper()} {benchmark}/{die} "
          f"DRC={record.get('drc_count', 'NA')} wall={record['wall_seconds']}s "
          f"{record.get('error', '')}", flush=True)
    return record


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--openroad", default="/home/wanghh/h3d/OpenROAD/bazel-bin/openroad")
    parser.add_argument("--benchmarks", nargs="+", choices=BENCHMARKS, default=list(BENCHMARKS))
    parser.add_argument("--dies", nargs="+", choices=("top", "btm"), default=["top", "btm"])
    parser.add_argument("--threads", type=int, default=8)
    parser.add_argument("--jobs", type=int, default=2)
    parser.add_argument("--resume", action="store_true", help="Skip cases already completed")
    parser.add_argument("--suffix", default="", help="suffix for inputs/outputs (e.g. 2)")
    args = parser.parse_args()
    if args.jobs < 1 or args.threads < 1:
        parser.error("--jobs and --threads must be positive")
    args.openroad = str(Path(args.openroad).resolve())
    if not os.access(args.openroad, os.X_OK):
        parser.error(f"OpenROAD is not executable: {args.openroad}")
    OUTPUT.mkdir(parents=True, exist_ok=True)
    version = subprocess.run([args.openroad, "-version"], capture_output=True, text=True, check=True)
    write_json(OUTPUT / f"run_manifest{args.suffix}.json", {
        "started_at": timestamp(), "openroad": args.openroad,
        "openroad_version": version.stdout.strip(), "threads_per_job": args.threads,
        "parallel_jobs": args.jobs, "benchmarks": args.benchmarks, "dies": args.dies,
        "resume": args.resume,
        "routing_layers": "metal1-metal7",
        "runner_pid": os.getpid(),
    })
    cases = [(benchmark, die) for benchmark in args.benchmarks for die in args.dies]
    failed = False
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as executor:
        futures = [executor.submit(run_case, benchmark, die, args) for benchmark, die in cases]
        for future in concurrent.futures.as_completed(futures):
            record = future.result()
            failed |= record["status"] != "completed"
            summarize(args.suffix)
    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
