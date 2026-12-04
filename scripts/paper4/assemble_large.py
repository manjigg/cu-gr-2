#!/usr/bin/env python3
"""Assemble the selected large-design round from per-design sources.

The algorithm options are identical; only the per-design stage budgets differ
because bp needs a larger search limit to route its 265,529 nets.  The
assembly file is copied into final_selection.json by publish_final.py.
"""
import argparse
import json
import os
import shutil
from pathlib import Path

CASES = ("jpegencode", "ariane", "bp")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--jpegencode", type=Path, required=True)
    parser.add_argument("--ariane", type=Path, required=True)
    parser.add_argument("--bp", type=Path, required=True)
    args = parser.parse_args()
    sources = {"jpegencode": args.jpegencode, "ariane": args.ariane, "bp": args.bp}
    args.output.mkdir(parents=True, exist_ok=True)
    for case in CASES:
        source = sources[case].resolve()
        target = args.output / case
        if target.exists():
            shutil.rmtree(target)
        shutil.copytree(source, target, copy_function=os.link)
    assembly = {case: str(sources[case].resolve()) for case in CASES}
    (args.output / "assembly.json").write_text(json.dumps(assembly, indent=2) + "\n")
    print(json.dumps(assembly, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
