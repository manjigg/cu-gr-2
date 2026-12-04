#!/usr/bin/env python3
"""Re-run one F2F-JDAG case from a preserved manifest with patched budgets.

The manifest is the complete router configuration (weights, portal widths,
DP options, stage rounds, fallback settings and input provenance).  This
driver patches only the search limits and execution resources, so a fast or
parallel run can be reproduced without regenerating the design.

Example (bp fast parallel Stage 1):
  python3 scripts/paper4/run_from_manifest.py \
      build-paper4/route result-3/paper4/final/bp/manifest.json \
      result-3/paper4/fast_bp_parallel --threads 8 \
      --seed 120 --stage2 0.1 --stage3 250 --stage2-rounds 0 \
      --fallback 0 --repair 0 --batch 32
"""
import argparse
import json
from pathlib import Path
import subprocess
import time


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("manifest", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--workdir", type=Path, required=True)
    parser.add_argument("--threads", type=int, default=1)
    parser.add_argument("--seed", type=float)
    parser.add_argument("--stage2", type=float)
    parser.add_argument("--stage3", type=float)
    parser.add_argument("--stage2-rounds", type=int)
    parser.add_argument("--batch", type=int)
    parser.add_argument("--order", choices=["hpwl", "pin_hpwl", "hard_first"])
    parser.add_argument("--fallback", type=float)
    parser.add_argument("--repair", type=float)
    parser.add_argument("--overwrite", action="store_true")
    args = parser.parse_args()

    binary = args.binary.resolve()
    workdir = args.workdir.resolve()
    output = args.output.resolve()
    if output.exists() and any(output.iterdir()) and not args.overwrite:
        raise SystemExit(f"Refusing to overwrite nonempty {output}")
    output.mkdir(parents=True, exist_ok=True)
    data = json.loads(args.manifest.read_text())
    patches = {
        "seed_seconds": args.seed,
        "jdag_stage2_seconds": args.stage2,
        "jdag_stage3_seconds": args.stage3,
        "jdag_stage2_rounds": args.stage2_rounds,
        "jdag_batch": args.batch,
        "jdag_order": args.order,
        "jdag_huge_fallback_seconds": args.fallback,
        "jdag_repair_seconds": args.repair,
    }
    for key, value in patches.items():
        if value is not None:
            data[key] = value
    manifest_path = output / "manifest.json"
    manifest_path.write_text(json.dumps(data, indent=1) + "\n")
    outdir = output / "output"
    if outdir.exists() and args.overwrite:
        import shutil
        shutil.rmtree(outdir)
    command = [str(binary), "-native", str(manifest_path),
               "-output", str(outdir), "-threads", str(args.threads)]
    started = time.monotonic()
    with (output / "run.log").open("w") as log:
        proc = subprocess.run(command, cwd=workdir, stdout=log,
                              stderr=subprocess.STDOUT)
    wall = time.monotonic() - started
    stats_path = outdir / "routing_statistics.json"
    stats = json.loads(stats_path.read_text()) if stats_path.exists() else {}
    process = {
        "case": args.manifest.parent.name,
        "status": stats.get("status", "PROCESS_ERROR"),
        "exit_code": proc.returncode,
        "wall_seconds": wall,
        "command": command,
        "workdir": str(workdir),
        "threads": args.threads,
        "patches": {key: value for key, value in patches.items() if value is not None},
    }
    (output / "process.json").write_text(json.dumps(process, indent=2) + "\n")
    metrics = stats.get("metrics") or {}
    print(json.dumps({
        "case": process["case"], "status": process["status"],
        "exit_code": proc.returncode, "wall_seconds": round(wall, 2),
        "gr_seconds": stats.get("global_routing_seconds"),
        "wirelength_um": metrics.get("wirelength_um"),
        "via_count": metrics.get("via_count"), "hbt": stats.get("used_hbt"),
        "unrouted": stats.get("unrouted_nets"),
        "wire_overflow": stats.get("wire_overflow"),
    }, indent=2))
    return 0 if proc.returncode == 0 else 2


if __name__ == "__main__":
    raise SystemExit(main())
