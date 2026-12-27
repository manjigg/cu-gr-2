#!/usr/bin/env python3
"""Run the full F2F-CoRoute correctness suite and persist its reports under
/home/wanghh/h3d/cu-gr-2/result-3/f2f-coroute-v2/tests/."""
import json
import shutil
import subprocess
import sys
from pathlib import Path

WORK = Path("/home/wanghh/h3d/cu-gr-2")
RES = Path("/home/wanghh/h3d/cu-gr-2/result-3/f2f-coroute-v2/tests")
RES.mkdir(parents=True, exist_ok=True)
logs = RES / "logs"
logs.mkdir(exist_ok=True)


def run(name, cmd, cwd=WORK, parse_json=True):
    p = subprocess.run(cmd, cwd=str(cwd), stdout=subprocess.PIPE,
                       stderr=subprocess.STDOUT, text=True)
    (logs / f"{name}.log").write_text(p.stdout)
    parsed = None
    if parse_json:
        text = p.stdout.strip()
        # Try whole output, then last JSON object.
        for candidate in [text] + [text[text.rfind("{"):]]:
            try:
                parsed = json.loads(candidate)
                break
            except Exception:
                continue
            try:
                # take from last line starting with {
                lines = [l for l in text.splitlines() if l.strip().startswith("{")]
                if lines:
                    parsed = json.loads(lines[-1])
                    break
            except Exception:
                pass
    return p.returncode, parsed, p.stdout


def main():
    tests = []
    rc, parsed, _ = run("coroute_math_test", [str(WORK / "build-gpu/coroute_math_test")])
    status = "PASSED" if rc == 0 and parsed and parsed.get("status") == "PASSED" else "FAILED"
    tests.append({"name": "coroute_math_test (8.2-8.5)", "status": status,
                  "detail": json.dumps(parsed)})

    rc, parsed, _ = run("paper4_dp_equivalence", [str(WORK / "build-gpu/paper4_dp_equivalence")])
    status = "PASSED" if rc == 0 and parsed and parsed.get("status") == "PASSED" else "FAILED"
    tests.append({"name": "paper4_dp_equivalence (8.1)", "status": status,
                  "detail": json.dumps(parsed)})

    micro_csv = RES / "dp_microbench.csv"
    rc, parsed, _ = run("paper4_dp_microbench", [str(WORK / "build-gpu/paper4_dp_microbench"), str(micro_csv)])
    status = "PASSED" if rc == 0 and parsed and parsed.get("status") == "PASSED" else "FAILED"
    tests.append({"name": "paper4_dp_microbench (8.1)", "status": status,
                  "detail": json.dumps(parsed)})

    rc, _, out = run("test_resources", [sys.executable, str(WORK / "tests/paper4/test_resources.py")], parse_json=False)
    report = WORK / "result-3/paper4/correctness_tests/resource_fixtures/report.json"
    detail = ""
    status = "FAILED"
    if report.exists():
        shutil.copyfile(report, RES / "resource_fixtures_report.json")
        data = json.loads(report.read_text())
        passed = all(not e for e in [])  # parse below
        detail = f"scenarios={len(data.get('scenarios', []))}, report copied"
        # test_resources writes errors? inspect report keys
        bad = [s for s in data.get("scenarios", []) if s.get("status") != "PASSED"]
        status = "PASSED" if rc == 0 and not bad else "FAILED"
        if bad:
            detail += f", failures={bad}"
    tests.append({"name": "test_resources fixtures (8.1/8.6)", "status": status, "detail": detail})

    rc, _, _ = run("test_resource_ledger", [sys.executable, str(WORK / "tests/v4meeting/test_resource_ledger.py")], parse_json=False)
    ledger_report = WORK / "result-3/v4meeting/resource_model/ledger_tests.json"
    status = "FAILED"; detail = ""
    if ledger_report.exists():
        shutil.copyfile(ledger_report, RES / "ledger_tests.json")
        data = json.loads(ledger_report.read_text())
        sm = data.get("summary", {})
        status = "PASSED" if rc == 0 and sm.get("failed", 1) == 0 else "FAILED"
        detail = json.dumps(sm)
    tests.append({"name": "test_resource_ledger (8.1/8.6)", "status": status, "detail": detail})

    rc, parsed, _ = run("test_coroute_validator", [sys.executable, str(WORK / "tests/coroute/test_coroute_validator.py")])
    status = "PASSED" if rc == 0 and parsed and parsed.get("status") == "PASSED" else "FAILED"
    tests.append({"name": "validator single-die borrowing rule (8.6)", "status": status,
                  "detail": json.dumps(parsed)})

    rc, parsed, _ = run("test_coroute_fixtures", [sys.executable, str(WORK / "tests/coroute/test_coroute_fixtures.py")])
    status = "PASSED" if rc == 0 and parsed and parsed.get("status") == "PASSED" else "FAILED"
    tests.append({"name": "coroute fixture physical legality (8.6)", "status": status,
                  "detail": json.dumps(parsed)})
    if (RES / "fixtures_out/fixture_tests.json").exists():
        pass
    rc, parsed, _ = run("test_coroute_hgnn", [sys.executable, str(WORK / "tests/coroute/test_coroute_hgnn.py")])
    status = "PASSED" if rc == 0 and parsed and parsed.get("status") == "PASSED" else "FAILED"
    tests.append({"name": "HGNN/linear LOOCV trainer (8.4/8.5)", "status": status,
                  "detail": json.dumps(parsed)})
    # Persist the extended math/HGNN/fixture reports for the final report.
    for src, dst in [
        (WORK / "result-3/f2f-coroute-v2/tests/fixtures_out/fixture_tests.json",
         RES / "fixture_tests.json"),
    ]:
        if src.exists():
            shutil.copyfile(src, dst)
    summary = {"tests": tests,
               "all_passed": all(t["status"] == "PASSED" for t in tests)}
    (RES / "test_summary.json").write_text(json.dumps(summary, indent=2) + "\n")
    print(json.dumps({"all_passed": summary["all_passed"],
                      "tests": [{k: t[k] for k in ("name", "status")} for t in tests]}, indent=2))
    return 0 if summary["all_passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
