#!/usr/bin/env python3
"""Re-run the released H3D binary under the current server load.

Phase 1 (global): run h3d_zyx/install/bin/route on all seven benchmarks with
configs that read the authors' benchmarks and write the guides/placed DEFs to
cu-gr-2/results_zyx_h3d/global/<case>/.  Wall/user/sys and the binary's own
elapsed time are recorded, so the load-induced noise can be compared with the
idle reproduction (86.4 s total, aes 1.198 s, ...).

Phase 2 (detailed): run the authors' detailed-routing flow (OpenROAD
bazel-bin/openroad + h3d-detailed-route.tcl) on those guides, writing to
cu-gr-2/results_zyx_h3d/detailed/.

No file outside cu-gr-2/results_zyx_h3d/ is modified.
"""
import argparse
import json
import re
import subprocess
import sys
import time
from pathlib import Path

ZYX = Path("/home/wanghh/h3d/h3d_zyx")
ROOT = Path("/home/wanghh/h3d/cu-gr-2")
OUT = ROOT / "results_zyx_h3d"
BIN = ZYX / "install" / "bin"
CASES = ["aes", "tinyRocket", "ethmac", "mor1kx", "jpegencode", "ariane", "bp"]


def time_fields(path):
    values = {}
    if path.exists():
        for line in path.read_text().splitlines():
            key, sep, value = line.partition("=")
            if sep:
                values[key] = value
    return values


def router_elapsed(log_path):
    if not log_path.exists():
        return None
    matches = re.findall(r"^\[\s*([\d.]+)\]\s*Terminated\.", log_path.read_text(), re.M)
    return float(matches[-1]) if matches else None


def global_phase(suffix=""):
    (OUT / "global").mkdir(parents=True, exist_ok=True)
    (OUT / "configs").mkdir(parents=True, exist_ok=True)
    rows = []
    for case in CASES:
        config = json.loads((ZYX / "install" / "configs" / f"{case}.json").read_text())
        target = OUT / "global" / case
        target.mkdir(parents=True, exist_ok=True)
        new = {
            "lef": str(ZYX / "install" / "benchmarks" / Path(config["lef"]).name),
            "bdef": str(ZYX / "install" / "benchmarks" / case / Path(config["bdef"]).name),
            "tdef": str(ZYX / "install" / "benchmarks" / case / Path(config["tdef"]).name),
            "output": str(target / f"{case}{suffix}.guide"),
        }
        (OUT / "configs" / f"{case}{suffix}.json").write_text(json.dumps(new, indent=1) + "\n")
        tlog = target / f"time{suffix}.log"
        rlog = target / f"run{suffix}.log"
        started = time.monotonic()
        with rlog.open("w") as log:
            process = subprocess.run(
                ["/usr/bin/time", "-f",
                 "wall=%e\nuser=%U\nsys=%S\nmaxrss=%M\nexit=%x", "-o", str(tlog),
                 str(BIN / "route"), "--config", str(OUT / "configs" / f"{case}{suffix}.json")],
                cwd=str(BIN), stdout=log, stderr=subprocess.STDOUT, check=False)
        wall_python = time.monotonic() - started
        fields = time_fields(tlog)
        outputs = [target / f"{case}{suffix}_{die}.guide" for die in ("top", "btm")]
        outputs += [target / f"{case}{suffix}_{die}_hbt.place.def" for die in ("top", "btm")]
        # The released binary suffixes the guides with the output base but
        # keeps the placed DEF names unsuffixed; preserve a suffixed copy so
        # successive runs do not clobber each other's placed DEFs.
        if suffix:
            import os
            for die in ("top", "btm"):
                src = target / f"{case}_{die}_hbt.place.def"
                dst = target / f"{case}{suffix}_{die}_hbt.place.def"
                if src.is_file() and not dst.exists():
                    os.link(src, dst)
            outputs += [target / f"{case}{suffix}_{die}_hbt.place.def"
                        for die in ("top", "btm")]
        ok = all(path.is_file() and path.stat().st_size > 0 for path in outputs)
        row = {
            "case": case, "exit": process.returncode,
            "wall_s": float(fields.get("wall", wall_python)),
            "user_s": float(fields.get("user", "nan")),
            "sys_s": float(fields.get("sys", "nan")),
            "maxrss_kb": int(fields.get("maxrss", 0)),
            "router_elapsed_s": router_elapsed(rlog),
            "outputs_ok": ok,
        }
        rows.append(row)
        print("GR", json.dumps(row), flush=True)
    total = sum(r["router_elapsed_s"] or 0 for r in rows)
    with (OUT / "global" / f"summary{suffix}.csv").open("w") as stream:
        stream.write("case,exit,wall_s,user_s,sys_s,maxrss_kb,router_elapsed_s,outputs_ok\n")
        for r in rows:
            stream.write(",".join(str(r[k]) for k in
                                  ("case", "exit", "wall_s", "user_s", "sys_s",
                                   "maxrss_kb", "router_elapsed_s", "outputs_ok")) + "\n")
    (OUT / "global" / f"total{suffix}.json").write_text(json.dumps(
        {"router_elapsed_total_s": total,
         "wall_total_s": sum(r["wall_s"] for r in rows),
         "note": "idle reproduction: router total 86.39 s; this run is under load"},
        indent=2) + "\n")
    print(f"GR TOTAL router_elapsed={total:.3f}s wall={sum(r['wall_s'] for r in rows):.3f}s",
          flush=True)
    return all(r["exit"] == 0 and r["outputs_ok"] for r in rows)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--suffix", default="", help="suffix for outputs (e.g. 2)")
    args = parser.parse_args()
    suffix = args.suffix
    (OUT / "logs").mkdir(parents=True, exist_ok=True)
    print("PHASE 1: global routing (released H3D binary, under load)", flush=True)
    ok = global_phase(suffix)
    if not ok:
        print("GR phase had failures; detailed routing still attempted where inputs exist",
              flush=True)
    (OUT / f"run{suffix}.pid").write_text(str(__import__("os").getpid()) + "\n")
    print("PHASE 2: detailed routing (authors' OpenROAD flow)", flush=True)
    detailed = ROOT / "scripts" / "paper4" / "rerun_h3d_detailed.py"
    process = subprocess.run(
        [sys.executable, str(detailed),
         "--openroad", "/home/wanghh/h3d/OpenROAD/bazel-bin/openroad",
         "--jobs", "4", "--threads", "8", "--suffix", suffix],
        cwd=str(ROOT), check=False)
    print("DETAILED exit", process.returncode, flush=True)
    return 0 if ok and process.returncode == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())
