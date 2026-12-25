#!/usr/bin/env python3
"""Build the all-seven-case W_r6 timing feasibility/status table.

Only AES has a defensible Open3DBench SDC/clock match; the other six are
explicitly UNVERIFIED/NA for WNS/TNS (no fabricated constraints).
"""
import csv
import json
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
RES = ROOT / "result-3/finaltry_time3_v4"
OUT = ROOT / "resopen3dbench_wr6"
CASES = ["aes", "tinyRocket", "ethmac", "mor1kx", "jpegencode", "ariane", "bp"]
DETAIL = RES / "detail_W_r6"

# Verified preflight facts (2026-12-24):
# - clock-pin refs are counted from detailed DEF NETS as (inst CK|CLK) terminals.
# - reconstructed port/clock candidates from convert_case.py on the actual detailed DEF.
# - only aes has an Open3DBench 3D SDC whose clock port matches the mapped netlist.
FACTS = {
    "aes": {
        "sdc": "`aes_cipher_top.sdc` (0.82 ns, port `clk`) matches; STA/power/thermal run",
        "ports": "6 ports: clk, rst, ld, key_3_, key_11_, key_27_",
        "clock_candidates": "clk",
        "run": True,
    },
    "tinyRocket": {
        "sdc": "none (no Open3DBench 3D tinyRocket SDC)",
        "ports": "not converted for timing; detailed DEF has 0 clock-pin connections",
        "clock_candidates": "none",
        "run": False,
    },
    "ethmac": {
        "sdc": "none (Open3DBench 3D has no ethmac SDC/period)",
        "ports": "88 reconstructed ports incl. mrx_clk_pad_i, mtx_clk_pad_i (converter succeeded)",
        "clock_candidates": "mrx_clk_pad_i, mtx_clk_pad_i",
        "run": False,
    },
    "mor1kx": {
        "sdc": "none (not in Open3DBench 3D designs; no SDC/period)",
        "ports": "38 reconstructed ports incl. clk, rst (converter succeeded)",
        "clock_candidates": "clk",
        "run": False,
    },
    "jpegencode": {
        "sdc": "Open3DBench `jpeg_encoder.sdc` exists (1.0 ns, port `clk`) but mapped DEF has no clock port",
        "ports": "26 reconstructed ports: rst, data_in_0..23, enable (no clock port)",
        "clock_candidates": "none (no top-level clock port reconstructed)",
        "run": False,
    },
    "ariane": {
        "sdc": "Open3DBench `ariane.sdc` expects `clk_i`, but detailed DEF has 0 clock-pin connections",
        "ports": "not converted for timing; detailed DEF has no clocked sequential connections",
        "clock_candidates": "none",
        "run": False,
    },
    "bp": {
        "sdc": "Open3DBench `black_parrot.sdc` expects `clk_i`, but detailed DEF has 0 clock-pin connections",
        "ports": "not converted for timing; detailed DEF has no clocked sequential connections",
        "clock_candidates": "none",
        "run": False,
    },
}


def clock_refs(case):
    vals = []
    for side in ("top", "bottom"):
        p = DETAIL / case / side / "routed.def"
        if not p.exists():
            vals.append(None)
            continue
        s = p.read_text(errors="replace")
        m = re.search(r"^NETS \d+ ;\s*(.*?)^END NETS", s, re.M | re.S)
        vals.append(len(re.findall(r"\(\s*\S+\s+(?:CK|CLK)\s*\)", m.group(1))) if m else None)
    return vals


def main():
    w = json.loads((RES / "W_r6.json").read_text())
    wrows = {r["case"]: r for r in w["rows"]}
    rep = json.loads((DETAIL / "validation_report.json").read_text())
    drows = {r["benchmark"]: r for r in rep["rows"]}
    aes_sum = json.loads((OUT / "summary.json").read_text())["sides"]["ours_wr6"]
    rows = []
    for c in CASES:
        cr = clock_refs(c)
        d = drows[c]
        wr = wrows[c]
        f = FACTS[c]
        row = {
            "case": c,
            "gr_rt_s": wr["rt"],
            "gr_status": wr["status"],
            "gr_unrouted": wr["unrouted"],
            "gr_overflow": wr["overflow"],
            "detailed_wl_um": d["total_wl_um"],
            "detailed_vias": d["total_vias"],
            "detailed_hbt": d["hbt"],
            "detailed_top_drc": d["top_drc"],
            "detailed_bottom_drc": d["bottom_drc"],
            "detailed_status": d["status"],
            "clock_pin_refs_top": cr[0],
            "clock_pin_refs_bottom": cr[1],
            "sdc": f["sdc"],
            "ports": f["ports"],
            "clock_candidates": f["clock_candidates"],
            "timing_status": "REPORTED (Open3DBench proxy)" if f["run"] else "UNVERIFIED / NA",
            "timing_reason": f["sdc"] if not f["run"] else "same-flow Open3DBench/OpenROAD-3D proxy",
            "wns_ns": None, "tns_ns": None, "hold_worst_slack_ns": None,
        }
        if f["run"]:
            row.update({
                "wns_ns": aes_sum["timing"]["setup_wns_ns"],
                "tns_ns": aes_sum["timing"]["setup_tns_ns"],
                "hold_worst_slack_ns": aes_sum["timing"]["hold_worst_slack_ns"],
                "power_w": aes_sum["power"]["total_w"],
                "area_um2": aes_sum["area"]["design_area_um2"],
                "upper_max_c": aes_sum["thermal"]["upper_max_c"],
                "bottom_max_c": aes_sum["thermal"]["bottom_max_c"],
            })
        rows.append(row)
    totals = {
        "gr_rt_s": round(sum(r["gr_rt_s"] for r in rows), 6),
        "detailed_wl_um": sum(r["detailed_wl_um"] for r in rows),
        "detailed_vias": sum(r["detailed_vias"] for r in rows),
        "detailed_hbt": sum(r["detailed_hbt"] for r in rows),
    }
    (OUT / "all_cases_timing_status.json").write_text(json.dumps(
        {"cases": CASES, "rows": rows, "totals": totals,
         "timing_total_note": "A per-case WNS/TNS sum is not meaningful across different "
                              "designs/clocks; only AES has a validated Open3DBench proxy STA setup."},
        indent=2) + "\n")

    lines = [
        "# W_r6 (62.657 s) all-case physical metrics and timing status",
        "",
        "Only AES has a defensible Open3DBench SDC + mapped clock port; the other six cases",
        "are marked **UNVERIFIED / NA** for WNS/TNS — no clock periods/constraints were invented.",
        "",
        "## All seven cases",
        "",
        "| Case | W_r6 GR RT (s) | Detailed WL (µm) | Detailed vias | HBT | DRC top/bot | Clock-pin refs top/bot | WNS (ns) | TNS (ns) | Hold worst (ns) | Timing status |",
        "|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|",
    ]
    for r in rows:
        wns = f"{r['wns_ns']:.6f}" if r["wns_ns"] is not None else "NA"
        tns = f"{r['tns_ns']:.6f}" if r["tns_ns"] is not None else "NA"
        hold = f"{r['hold_worst_slack_ns']:.6f}" if r["hold_worst_slack_ns"] is not None else "NA"
        lines.append(
            f"| {r['case']} | {r['gr_rt_s']:.3f} | {r['detailed_wl_um']:,.0f} | "
            f"{r['detailed_vias']:,} | {r['detailed_hbt']:,} | "
            f"{r['detailed_top_drc']}/{r['detailed_bottom_drc']} | "
            f"{r['clock_pin_refs_top']}/{r['clock_pin_refs_bottom']} | "
            f"{wns} | {tns} | {hold} | {r['timing_status']} |")
    lines.append(
        f"| **Total** | **{totals['gr_rt_s']:.3f}** | **{totals['detailed_wl_um']:,.0f}** | "
        f"**{totals['detailed_vias']:,}** | **{totals['detailed_hbt']:,}** | "
        f"**0/0** | — | **NA** | **NA** | **NA** | only AES valid; no cross-design sum |")
    lines += [
        "",
        "## Constraints evidence per case",
        "",
        "| Case | Open3DBench SDC / constraint availability | Reconstructed top-level ports / clock candidates |",
        "|---|---|---|",
    ]
    for r in rows:
        lines.append(f"| {r['case']} | {r['sdc']} | {r['ports']} |")
    lines += [
        "",
        "## AES timing detail (only case with actual Open3DBench STA)",
        "",
        "| Metric | W_r6 AES | H3D author AES |",
        "|---|---:|---:|",
        f"| Setup WNS (ns) | {aes_sum['timing']['setup_wns_ns']} | "
        f"{json.loads((OUT/'summary.json').read_text())['sides']['author_90s']['timing']['setup_wns_ns']} |",
        f"| Setup TNS (ns) | {aes_sum['timing']['setup_tns_ns']} | "
        f"{json.loads((OUT/'summary.json').read_text())['sides']['author_90s']['timing']['setup_tns_ns']} |",
        f"| Hold worst slack (ns) | {aes_sum['timing']['hold_worst_slack_ns']} | "
        f"{json.loads((OUT/'summary.json').read_text())['sides']['author_90s']['timing']['hold_worst_slack_ns']} |",
        f"| Total power (W) | {aes_sum['power']['total_w']} | "
        f"{json.loads((OUT/'summary.json').read_text())['sides']['author_90s']['power']['total_w']} |",
        f"| Design area (µm²) | {aes_sum['area']['design_area_um2']} | "
        f"{json.loads((OUT/'summary.json').read_text())['sides']['author_90s']['area']['design_area_um2']} |",
        f"| Upper / bottom max T (°C) | {aes_sum['thermal']['upper_max_c']} / {aes_sum['thermal']['bottom_max_c']} | "
        f"{json.loads((OUT/'summary.json').read_text())['sides']['author_90s']['thermal']['upper_max_c']} / "
        f"{json.loads((OUT/'summary.json').read_text())['sides']['author_90s']['thermal']['bottom_max_c']} |",
        "",
        "## Why the other six cannot get meaningful WNS/TNS",
        "",
        "- `tinyRocket`, `ariane`, `bp`: detailed DEFs contain **0 CK/CLK net-pin references**; sequential clock",
        "  nets are absent from the provided H3D benchmark input, so there are no register-to-register",
        "  timing paths to constrain. No clock wires/CTS can be invented for a post-route STA.",
        "- `ethmac`, `mor1kx`: sequential clock pins are connected and clock ports exist, but there is no",
        "  official Open3DBench 3D SDC/clock period for these H3D benchmark netlists; choosing a period",
        "  would be fabrication.",
        "- `jpegencode`: clock pins are connected, but converter reconstructs no clock port (`clk` absent);",
        "  Open3DBench `jpeg_encoder.sdc` expects `clk`, so applying it would require assuming a clock-root",
        "  mapping. No such guess was made.",
        "",
        "If you supply/approve an official SDC (or an explicitly labeled common reference clock assumption),",
        "the same converter/runner can be extended to those cases; the table above records the current",
        "scientifically defensible status without fabricated numbers.",
        "",
    ]
    (OUT / "all_cases_timing_status.md").write_text("\n".join(lines))
    print("\n".join(lines))


if __name__ == "__main__":
    main()
