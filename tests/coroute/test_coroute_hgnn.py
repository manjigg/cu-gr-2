#!/usr/bin/env python3
"""Pure-C++ HGNN/linear trainer tests: LOOCV folds, model persistence and
deterministic metrics on real-format JSONL samples with 32-d node features and
variable-length 12-d hyperedge features."""
import json
import math
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
TRAIN = ROOT / "build-gpu/coroute_train"


def make_samples():
    rows = []
    benchmarks = ["aes", "bp", "ethmac"]
    for bi, bench in enumerate(benchmarks):
        for i in range(18):
            t = 0.23 * i + 0.7 * bi
            x = [math.sin(t + j * 0.17) + 0.1 * j for j in range(32)]
            edges = []
            for e in range(3 + (i % 2)):
                hv = [math.cos(t + e + k * 0.11) for k in range(12)]
                edges.append(hv)
            # Nonlinear real-valued target in the same physical units as
            # base_cost - candidate_cost.
            target = 3.0 * x[0] - 1.5 * x[3] + 0.8 * edges[0][1] - 0.4 * x[5] * x[6]
            rows.append({
                "benchmark": bench,
                "net": i,
                "features": x,
                "hyperedge_features": edges,
                "delta": target,
                "base_cost": 100.0,
                "candidate_cost": 100.0 - target,
                "feasible": True,
                "timed_out": False,
                "source": "synthetic_test",
            })
        # Real failed/timeout samples map to zero target.
        rows.append({"benchmark": bench, "net": -1, "features": [0.0] * 32,
                     "hyperedge_features": [[0.0] * 12], "delta": 0.0,
                     "base_cost": 100.0, "candidate_cost": 0.0,
                     "feasible": False, "timed_out": False, "source": "failed"})
        rows.append({"benchmark": bench, "net": -2, "features": [0.1] * 32,
                     "hyperedge_features": [[0.0] * 12], "delta": 0.0,
                     "base_cost": 100.0, "candidate_cost": 0.0,
                     "feasible": False, "timed_out": True, "source": "timeout"})
    return rows


def main():
    failures = []
    with tempfile.TemporaryDirectory(prefix="coroute_hgnn_test_") as td:
        root = Path(td)
        sample_path = root / "samples.jsonl"
        rows = make_samples()
        sample_path.write_text("\n".join(json.dumps(r) for r in rows) + "\n")
        for model_type in ("linear", "hgnn"):
            out_dir = root / f"folds_{model_type}"
            out_dir.mkdir()
            report = root / f"report_{model_type}.json"
            cmd = [str(TRAIN), "--model-type", model_type,
                   "--loocv-output-dir", str(out_dir),
                   "--report", str(report),
                   "--epochs", "80", "--lr", "0.03", "--l2", "1e-4",
                   "--batch-size", "16", str(sample_path)]
            p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            if p.returncode != 0 or not report.exists():
                failures.append(f"{model_type} trainer failed rc={p.returncode}: {p.stdout[-500:]}")
                continue
            data = json.loads(report.read_text())
            if data.get("loocv_folds") != 3:
                failures.append(f"{model_type} expected 3 LOOCV folds, got {data.get('loocv_folds')}")
            folds = data.get("loocv", [])
            if len(folds) != 3:
                failures.append(f"{model_type} fold list length {len(folds)}")
            for f in folds:
                model_path = Path(f.get("model", ""))
                if not model_path.exists() or model_path.stat().st_size == 0:
                    failures.append(f"{model_type} missing model {model_path}")
                if not (isinstance(f.get("heldout_rmse"), (int, float)) and
                        math.isfinite(f["heldout_rmse"]) and f["heldout_rmse"] >= 0):
                    failures.append(f"{model_type} invalid heldout_rmse {f}")
                if f.get("heldout_pairwise_comparable", 0) <= 0:
                    failures.append(f"{model_type} pairwise comparable empty {f}")
            if not (math.isfinite(data.get("loocv_mean_rmse", float("nan"))) and
                    data.get("loocv_mean_rmse", 1) <= data.get("train_holdout_scale", 1e9)):
                failures.append(f"{model_type} invalid mean rmse {data.get('loocv_mean_rmse')}")
            if model_type == "hgnn":
                if data.get("loocv_mean_pairwise_accuracy", 0.0) < 0.5:
                    failures.append("hgnn LOOCV ranking not better than random")
            # Single model with --exclude-benchmark also works.
            single_out = root / f"single_{model_type}.model"
            p2 = subprocess.run([str(TRAIN), "--model-type", model_type,
                                 "--output", str(single_out),
                                 "--exclude-benchmark", "aes",
                                 "--epochs", "30", "--lr", "0.02", str(sample_path)],
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            if p2.returncode != 0 or not single_out.exists():
                failures.append(f"{model_type} single model failed: {p2.stdout[-300:]}")
    result = {"status": "FAILED" if failures else "PASSED", "failures": failures}
    print(json.dumps(result, indent=2))
    return 1 if failures else 0


if __name__ == "__main__":
    raise SystemExit(main())
