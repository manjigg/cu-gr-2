#!/usr/bin/env python3
"""Run the validated TritonRoute flow for one or more F2F benchmarks."""
import argparse
import concurrent.futures
import json
from pathlib import Path
import shutil
import subprocess
import sys
import time

CASES = ["aes", "tinyRocket", "ethmac", "mor1kx", "jpegencode", "ariane", "bp"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("openroad", type=Path)
    parser.add_argument("global_root", type=Path)
    parser.add_argument("detail_root", type=Path)
    parser.add_argument("--cases", nargs="+", choices=CASES, default=CASES)
    parser.add_argument("--jobs", type=int, default=1)
    parser.add_argument("--threads", type=int, default=8)
    parser.add_argument("--or-seed", type=int, default=0)
    parser.add_argument("--geometry-tool", type=Path)
    args = parser.parse_args()
    detail_root = args.detail_root.resolve()
    detail_root.mkdir(parents=True, exist_ok=True)
    script = Path(__file__).resolve().with_name("detail.py")

    def run(case):
        global_dir = (args.global_root / case / "output").resolve()
        manifest = (args.global_root / case / "manifest.json").resolve()
        target = detail_root / case
        if target.exists() and any(target.iterdir()):
            raise SystemExit(f"Refusing to overwrite {target}")
        command = [sys.executable, str(script), str(args.openroad.resolve()),
                   str(manifest), str(global_dir), str(target),
                   "--threads", str(args.threads), "--parallel-dies",
                   "--or-seed", str(args.or_seed)]
        if args.geometry_tool:
            command += ["--geometry-tool", str(args.geometry_tool.resolve())]
        started = time.monotonic()
        log_path = detail_root / (case + ".batch.log")
        with log_path.open("w") as log:
            proc = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT)
        wall = time.monotonic() - started
        for side in ("top", "bottom"):
            folder = target / side
            if (folder / "placed.def").exists():
                shutil.copyfile(folder / "placed.def", folder / "input.def")
            guide = (args.global_root / case / "output" / (side + ".guide")).resolve()
            if guide.exists():
                shutil.copyfile(guide, folder / "input.guide")
            if (folder / "router.log").exists():
                shutil.copyfile(folder / "router.log", folder / "detail.log")
            (folder / "time.log").write_text(json.dumps(
                json.loads((folder / "detail.json").read_text()) if (folder / "detail.json").exists() else {},
                indent=2) + "\n")
        report = json.loads((target / "report.json").read_text()) if (target / "report.json").exists() else {}
        (target / "detailed_statistics.json").write_text(json.dumps(report, indent=2) + "\n")
        (target / "hbt_validation.json").write_text(json.dumps({
            "status": "passed" if report.get("joint_connectivity") == "passed" else "failed",
            "assignment_endpoints_checked": report.get("assignment_endpoints_checked"),
            "joint_connectivity": report.get("joint_connectivity"),
        }, indent=2) + "\n")
        (target / "connectivity_report.json").write_text(json.dumps({
            "status": report.get("joint_connectivity", "UNVERIFIED"),
            "top_drc": report.get("top", {}).get("drc"),
            "bottom_drc": report.get("bottom", {}).get("drc"),
        }, indent=2) + "\n")
        return {"case": case, "exit_code": proc.returncode, "wall_seconds": wall,
                "passed": report.get("passed"), "report": report,
                "detail_batch_log": str(log_path)}

    rows = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as pool:
        futures = {pool.submit(run, case): case for case in args.cases}
        for future in concurrent.futures.as_completed(futures):
            rows.append(future.result())
    rows.sort(key=lambda row: CASES.index(row["case"]))
    (detail_root / "batch_summary.json").write_text(json.dumps(rows, indent=2) + "\n")
    print(json.dumps([{k: v for k, v in row.items() if k != "report"} for row in rows], indent=2))
    return 0 if all(row["exit_code"] == 0 and row["passed"] for row in rows) else 2


if __name__ == "__main__":
    raise SystemExit(main())
