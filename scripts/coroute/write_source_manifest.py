#!/usr/bin/env python3
"""Record reproducible source/binary/input/manifests hashes for v2 results."""
import hashlib
import json
import subprocess
import time
from pathlib import Path

ROOT = Path("/home/wanghh/h3d/cu-gr-2")
RES = ROOT / "result-3/f2f-coroute-v2"
FAIR = ROOT / "result-3/finaltry_experiment/02_fairness/manifests_h3d_array"
CASES = ["aes", "tinyRocket", "ethmac", "mor1kx", "jpegencode", "ariane", "bp"]


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def git(*args):
    try:
        return subprocess.check_output(["git", *args], cwd=ROOT, text=True).strip()
    except Exception:
        return ""


def main():
    src_files = [
        "src/native/CorouteMath.h", "src/native/CorouteMath.cpp",
        "src/native/CorouteOptimizer.h", "src/native/CorouteOptimizer.cpp",
        "src/native/DualForest.h", "src/native/DualForest.cpp",
        "src/native/SparseMaze.h", "src/native/SparseMaze.cpp",
        "src/native/JdagRouter.cpp", "src/CMakeLists.txt",
        "scripts/paper4/validate_output.py",
        "tests/coroute/coroute_math_test.cpp",
        "tests/coroute/coroute_train.cpp",
        "tests/coroute/test_coroute_fixtures.py",
        "tests/coroute/test_coroute_validator.py",
        "tests/coroute/test_coroute_hgnn.py",
        "tests/coroute/fixtures/borrow_top.def",
    ]
    cfg_files = sorted((RES / "configs").glob("*.json"))
    data = {
        "generated": time.strftime("%F %T"),
        "project_dir": str(ROOT),
        "branch": git("branch", "--show-current"),
        "base_branch": "finaltry-time3",
        "base_commit": "066c9c9c7f0a9f2d632856a38abda6a671bcba60",
        "head_commit": git("rev-parse", "HEAD"),
        "branch_creation": "git switch -c f2f-coroute finaltry-time3",
        "worktree": None,
        "binary": str(ROOT / "build-gpu/route"),
        "binary_sha256": sha256(ROOT / "build-gpu/route") if (ROOT / "build-gpu/route").exists() else None,
        "baseline_binary": str(RES / "baseline/route_time3"),
        "baseline_binary_sha256": sha256(RES / "baseline/route_time3") if (RES / "baseline/route_time3").exists() else None,
        "source_sha256": {f: sha256(ROOT / f) for f in src_files if (ROOT / f).exists()},
        "config_sha256": {p.name: sha256(p) for p in cfg_files},
        "fair_manifests": {c: {"path": str(FAIR / c / "manifest.json"),
                               "sha256": sha256(FAIR / c / "manifest.json")}
                           for c in CASES if (FAIR / c / "manifest.json").exists()},
        "v1_results_preserved": str(ROOT / "result-3/f2f-coroute"),
    }
    (RES / "source_manifest.json").write_text(json.dumps(data, indent=2) + "\n")
    print(json.dumps({"branch": data["branch"], "binary_sha256": data["binary_sha256"],
                      "files": len(data["source_sha256"])}, indent=2))


if __name__ == "__main__":
    main()
