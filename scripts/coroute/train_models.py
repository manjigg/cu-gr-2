#!/usr/bin/env python3
"""Train F2F-CoRoute ranking models (linear + C++ HGNN) with LOOCV.

Orchestration only: invokes the C++ `coroute_train` binary on JSONL samples
produced by real router evaluations.  Does not run global routing itself.
"""
import argparse
import json
import subprocess
import sys
from pathlib import Path


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--trainer", type=Path, default=Path("/home/wanghh/h3d/cu-gr-2/build-gpu/coroute_train"))
    parser.add_argument("--samples-dir", type=Path, required=True)
    parser.add_argument("--ml-root", type=Path, required=True)
    parser.add_argument("--epochs", type=int, default=160)
    parser.add_argument("--lr", type=float, default=0.02)
    parser.add_argument("--l2", type=float, default=1e-4)
    parser.add_argument("--batch-size", type=int, default=64)
    parser.add_argument("--ridge", type=float, default=1e-3)
    parser.add_argument("--config", type=Path, default=None,
                        help="Optional A8/A9 config to update model paths for")
    args = parser.parse_args()
    samples = sorted(args.samples_dir.glob("*.jsonl"))
    if not samples:
        print(f"no JSONL samples under {args.samples_dir}", file=sys.stderr)
        return 1
    ml = args.ml_root
    lin_dir = ml / "models_linear"
    hg_dir = ml / "models_hgnn"
    lin_dir.mkdir(parents=True, exist_ok=True)
    hg_dir.mkdir(parents=True, exist_ok=True)
    lin_report = ml / "linear_loocv_report.json"
    hg_report = ml / "hgnn_loocv_report.json"
    cmds = [
        [str(args.trainer), "--model-type", "linear",
         "--loocv-output-dir", str(lin_dir), "--report", str(lin_report),
         "--ridge", str(args.ridge), *[str(p) for p in samples]],
        [str(args.trainer), "--model-type", "hgnn",
         "--loocv-output-dir", str(hg_dir), "--report", str(hg_report),
         "--epochs", str(args.epochs), "--lr", str(args.lr),
         "--l2", str(args.l2), "--batch-size", str(args.batch_size),
         *[str(p) for p in samples]],
    ]
    for cmd in cmds:
        print("+", " ".join(cmd), flush=True)
        proc = subprocess.run(cmd, text=True)
        if proc.returncode != 0:
            return proc.returncode
    # Optionally refresh coroute_by_case paths in a config from the trained folds.
    if args.config is not None and args.config.exists():
        cfg = json.loads(args.config.read_text())
        kind = "hgnn" if cfg.get("coroute", {}).get("hgnn") else "linear"
        cases = ["aes", "tinyRocket", "ethmac", "mor1kx", "jpegencode", "ariane", "bp"]
        mapping = {}
        for c in cases:
            model = (hg_dir / f"fold_{c}.hgnn") if kind == "hgnn" else (lin_dir / f"fold_{c}.txt")
            if model.exists():
                key = "hgnn_model" if kind == "hgnn" else "learned_model"
                mapping[c] = {key: str(model.resolve()), "learned_weight": 1.0}
        cfg["coroute_by_case"] = mapping
        args.config.write_text(json.dumps(cfg, indent=2) + "\n")
    summary = {}
    for name, path in (("linear", lin_report), ("hgnn", hg_report)):
        if path.exists():
            d = json.loads(path.read_text())
            summary[name] = {k: d.get(k) for k in (
                "samples_used", "loocv_folds", "loocv_mean_rmse",
                "loocv_mean_pearson", "loocv_mean_pairwise_accuracy")}
    print(json.dumps(summary, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
