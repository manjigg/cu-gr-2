#!/usr/bin/env python3
"""Summarize uniform virtual-clock proxy timing for all seven W_r6 cases."""
import collections
import json
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / "resopen3dbench_wr6/uniform_vclk"
RES = ROOT / "result-3/finaltry_time3_v4"
CASES = ["aes", "tinyRocket", "ethmac", "mor1kx", "jpegencode", "ariane", "bp"]


def parse_float(pat, text, default=None):
    m = re.search(pat, text, re.M)
    return float(m.group(1)) if m else default


def parse_paths(path):
    if not path.exists():
        return []
    try:
        data = json.loads(path.read_text())
    except Exception:
        return []
    checks = data.get("checks", []) if isinstance(data, dict) else []
    out = []
    for c in checks:
        pts = c.get("source_path", []) or []
        start = c.get("startpoint")
        idx = 0
        for i, p in enumerate(pts):
            if p.get("pin") == start:
                idx = i
                break
        data_pts = pts[idx:] if start else pts
        hbts = set()
        for p in data_pts:
            m = re.match(r"^(hbt\d+)/", str(p.get("pin", "")))
            if m:
                hbts.add(m.group(1))
        out.append({
            "startpoint": start,
            "endpoint": c.get("endpoint"),
            "path_group": c.get("path_group"),
            "slack_ns": None if c.get("slack") is None else round(c["slack"] * 1e9, 6),
            "data_arrival_ns": None if c.get("data_arrival_time") is None else round(c["data_arrival_time"] * 1e9, 6),
            "required_ns": None if c.get("required_time") is None else round(c["required_time"] * 1e9, 6),
            "data_path_hbt_hops": len(hbts),
        })
    out.sort(key=lambda p: (p["slack_ns"] if p["slack_ns"] is not None else 1e30))
    return out


def parse_case(case):
    D = OUT / case
    rec = {"case": case, "status": "PENDING/UNVERIFIED", "path": str(D)}
    logp = D / "ppa/eval.log"
    if not logp.exists():
        rec["reason"] = "no eval.log (not run yet or failed before OpenROAD)"
        return rec
    log = logp.read_text(errors="replace")
    if "=== TIMING_SETUP" not in log:
        rec["reason"] = "no timing report in eval.log (check eval log for failure)"
        return rec
    setup = log.split("=== TIMING_SETUP", 1)[1].split("=== TIMING_HOLD", 1)[0]
    hold = log.split("=== TIMING_HOLD", 1)[1].split("Group ", 1)[0] if "=== TIMING_HOLD" in log else ""
    timing = {
        "setup_tns_ns": parse_float(r"^tns\s+(-?[\d.eE+-]+)", setup),
        "setup_wns_ns": parse_float(r"^wns\s+(-?[\d.eE+-]+)", setup),
        "setup_worst_slack_ns": parse_float(r"^worst slack\s+(-?[\d.eE+-]+)", setup),
        "hold_worst_slack_ns": parse_float(r"^worst slack\s+(-?[\d.eE+-]+)", hold),
    }
    worst_paths = parse_paths(D / "ppa/worst_paths.json")
    hold_paths = parse_paths(D / "ppa/hold_paths.json")
    if worst_paths:
        worst = worst_paths[0]
        timing["setup_worst_path"] = worst
        timing["setup_reported_paths"] = len(worst_paths)
        timing["setup_reported_paths_violating"] = sum(
            1 for p in worst_paths if p["slack_ns"] is not None and p["slack_ns"] < 0)
        hops = [p["data_path_hbt_hops"] for p in worst_paths[:20]]
        timing["setup_top20_hbt_hops_mean"] = round(sum(hops) / len(hops), 3) if hops else None
        timing["setup_top20_hbt_hops_max"] = max(hops) if hops else None
    if hold_paths:
        timing["hold_worst_path"] = hold_paths[0]
        timing["hold_reported_paths_violating"] = sum(
            1 for p in hold_paths if p["slack_ns"] is not None and p["slack_ns"] < 0)
    # power
    power_groups = {}
    for m in re.finditer(
            r"^(Sequential|Combinational|Clock|Macro|Pad)\s+"
            r"([\d.eE+-]+)\s+([\d.eE+-]+)\s+([\d.eE+-]+)\s+([\d.eE+-]+)\s+([\d.eE+-]+)%",
            log, re.M):
        power_groups[m.group(1)] = {
            "internal_w": float(m.group(2)), "switching_w": float(m.group(3)),
            "leakage_w": float(m.group(4)), "total_w": float(m.group(5)),
            "share_pct": float(m.group(6))}
    mt = re.search(r"^Total\s+([\d.eE+-]+)\s+([\d.eE+-]+)\s+([\d.eE+-]+)\s+([\d.eE+-]+)\s+100\.0%", log, re.M)
    power = None
    if mt:
        power = {"internal_w": float(mt.group(1)), "switching_w": float(mt.group(2)),
                 "leakage_w": float(mt.group(3)), "total_w": float(mt.group(4)),
                 "groups": power_groups}
    area_m = re.search(r"Design area\s+([\d.]+)\s+u\^2\s+([\d.]+)%\s+utilization", log)
    area = {"design_area_um2": float(area_m.group(1)) if area_m else None,
            "utilization_pct": float(area_m.group(2)) if area_m else None}
    comp_m = re.search(r"Created\s+(\d+)\s+components", log)
    area["merged_components"] = int(comp_m.group(1)) if comp_m else None
    rcx = {}
    m = re.search(r"Extract\s+(\d+)\s+nets,\s+(\d+)\s+rsegs,\s+(\d+)\s+caps,\s+(\d+)\s+ccs", log)
    if m:
        rcx.update(extracted_nets=int(m.group(1)), rsegs=int(m.group(2)),
                   caps=int(m.group(3)), ccs=int(m.group(4)))
    for key, pat in [("rc_segments", r"Final\s+(\d+)\s+rc segments"),
                     ("wires", r"100% of\s+(\d+)\s+wires extracted"),
                     ("nets_finished", r"(\d+)\s+nets finished")]:
        mm = re.search(pat, log)
        if mm:
            rcx[key] = int(mm.group(1))
    mapping = {}
    mp_path = D / "conversion/mapping.json"
    if mp_path.exists():
        mp = json.loads(mp_path.read_text())
        mapping = {
            "n_hbt_kept": mp.get("n_hbt_kept"),
            "n_hbt_dropped_redundant": mp.get("n_hbt_dropped_redundant"),
            "n_physical_hbt_sites": (mp.get("site_pairing") or {}).get("n_physical_sites"),
            "n_reconstructed_ports": len(mp.get("ports", [])),
            "renamed_sites": len((mp.get("site_pairing") or {}).get("renamed_sites", [])),
        }
    check_setup_text = (D / "ppa/check_setup.rpt").read_text(errors="replace") if (D / "ppa/check_setup.rpt").exists() else ""
    m_unconstrained = re.search(r"There (?:is|are)\s+(\d+)\s+unconstrained endpoint", check_setup_text)
    unconstrained = int(m_unconstrained.group(1)) if m_unconstrained else 0
    classic = None
    cm_path = D / "conversion/classic_to_nangate45.json"
    if cm_path.exists():
        cm = json.loads(cm_path.read_text())
        classic = {
            "cells_mapped": len(cm.get("cell_map", {})),
            "renamed_cells": {k: v for k, v in cm.get("cell_map", {}).items() if k != v},
            "transform": cm.get("transform"),
        }
    rec.update({
        "status": "REPORTED (uniform virtual clock proxy)",
        "timing": timing, "power": power, "area": area, "rcx": rcx,
        "check_setup_unconstrained_endpoints": unconstrained,
        "mapping": mapping, "classic_library_mapping": classic,
    })
    return rec


def main():
    rows = [parse_case(c) for c in CASES]
    # W_r6 physical context
    w = json.loads((RES / "W_r6.json").read_text())
    wrows = {r["case"]: r for r in w["rows"]}
    rep = json.loads((RES / "detail_W_r6/validation_report.json").read_text())
    drows = {r["benchmark"]: r for r in rep["rows"]}
    for r in rows:
        c = r["case"]
        r["gr_rt_s"] = wrows[c]["rt"]
        r["detailed_wl_um"] = drows[c]["total_wl_um"]
        r["detailed_vias"] = drows[c]["total_vias"]
        r["detailed_hbt"] = drows[c]["hbt"]
        r["detailed_drc"] = f'{drows[c]["top_drc"]}/{drows[c]["bottom_drc"]}'
        r["library_mode"] = "classic->Open3DBench geometry map" if r.get("classic_library_mapping") else "Open3DBench WithMacro direct"
    payload = {
        "policy": {
            "clock": "ideal vclk, period 1.0 ns, create_clock -name vclk -period 1.0 [all_registers -clock_pins]",
            "input_delay": "0.2 ns (20% of period) on all reconstructed input ports",
            "cts_clock_network": "none (ideal clock directly at every register clock pin; no CTS)",
            "stage": "post-detailed-route DEF; Open3DBench 7+7 proxy platform / OpenRCX 2D-derived rules / Nangate45 Liberty",
            "note": "uniform reference-period proxy, not signoff and not an official design clock; compare relative trends only",
        },
        "cases": rows,
        "run_environment": (OUT / "run_environment_vclk.txt").read_text()
        if (OUT / "run_environment_vclk.txt").exists() else None,
    }
    (OUT.parent / "uniform_vclk_summary.json").write_text(json.dumps(payload, indent=2) + "\n")
    lines = [
        "# W_r6 all-seven-case uniform virtual-clock timing proxy",
        "",
        "**Policy (identical for all 7 cases):** ideal virtual clock `vclk`, period **1.0 ns**,",
        "created directly on every register clock pin (`[all_registers -clock_pins]`);",
        "input delay **0.2 ns** on all reconstructed input ports; no CTS, no clock-network latency.",
        "This is a uniform reference-period proxy, **not** an official design clock or signoff STA.",
        "The platform is the Open3DBench Nangate45 7+7 proxy platform / OpenRCX rules / Liberty.",
        "For ethmac/mor1kx/jpegencode the classic WithoutMacro cell/pin names are translated using",
        "`map_classic_nangate.py` (cell-by-cell exact geometry match; 67/67 cells; no timing model invented).",
        "",
        "| Case | W_r6 GR RT (s) | Detailed WL (µm) | Detailed vias | HBT | DRC | Setup WNS (ns) | Setup TNS (ns) | Hold worst (ns) | Worst path HBT hops | Unconstr. endpoints | Total power (W) | Area (µm²) | Status / library |",
        "|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|",
    ]
    for r in rows:
        if r["status"].startswith("REPORTED"):
            t = r["timing"]
            p = r["power"] or {}
            a = r["area"] or {}
            wns = f'{t["setup_wns_ns"]:.6f}' if t.get("setup_wns_ns") is not None else "NA"
            tns = f'{t["setup_tns_ns"]:.6f}' if t.get("setup_tns_ns") is not None else "NA"
            hold = f'{t["hold_worst_slack_ns"]:.6f}' if t.get("hold_worst_slack_ns") is not None else "NA"
            wp = t.get("setup_worst_path") or {}
            hops = wp.get("data_path_hbt_hops", "NA")
            pw = f'{p.get("total_w"):.3f}' if p.get("total_w") is not None else "NA"
            ar = f'{a.get("design_area_um2"):.0f}' if a.get("design_area_um2") is not None else "NA"
            st = r["status"]
            if r.get("classic_library_mapping"):
                st += f'; classic map {r["classic_library_mapping"]["cells_mapped"]} cells'
            else:
                st += "; direct"
            unc = str(r.get("check_setup_unconstrained_endpoints", "NA"))
        else:
            wns = tns = hold = hops = pw = ar = unc = "NA"
            st = r["status"]
        lines.append(
            f'| {r["case"]} | {r["gr_rt_s"]:.3f} | {r["detailed_wl_um"]:,.0f} | '
            f'{r["detailed_vias"]:,} | {r["detailed_hbt"]:,} | {r["detailed_drc"]} | '
            f'{wns} | {tns} | {hold} | {hops} | {unc} | {pw} | {ar} | {st} |')
    tot_rt = sum(r["gr_rt_s"] for r in rows)
    tot_wl = sum(r["detailed_wl_um"] for r in rows)
    tot_via = sum(r["detailed_vias"] for r in rows)
    tot_hbt = sum(r["detailed_hbt"] for r in rows)
    lines.append(
        f'| **Total** | **{tot_rt:.3f}** | **{tot_wl:,.0f}** | **{tot_via:,}** | '
        f'**{tot_hbt:,}** | **0/0** | **n/a** | **n/a** | **n/a** | **n/a** | '
        f'**n/a** | **n/a** | **n/a** | WNS/TNS not summed across different designs |')
    unc_items = ", ".join(
        f"{r['case']} {r['check_setup_unconstrained_endpoints']}"
        for r in rows if r.get("check_setup_unconstrained_endpoints"))
    lines += [
        "",
        "## AES consistency check against the official Open3DBench SDC (0.82 ns, port clk)",
        "",
        "- Official AES (0.82 ns, port `clk`): WNS -1.458577 ns, TNS -133.761887 ns, hold +0.090996 ns.",
        "- Uniform vclk AES (1.0 ns, register-pin virtual clock): WNS -1.278577 ns, TNS -105.654259 ns, hold +0.090996 ns.",
        "- WNS difference = exactly +0.180000 ns (1.00 - 0.82), confirming the uniform clock works; absolute",
        "  TNS differs because a longer period reduces the set/magnitude of violations.",
        "",
        "## Important caveats",
        "",
        "- The 1.0 ns period is a single common **proxy period**; WNS/TNS across designs are only meaningful",
        "  under this common reference and are not the real target clock of any H3D benchmark.",
        "- Clock is ideal and applied at every register clock pin; no CTS, no real clock tree, no clock skew.",
        "- HBT is a zero-delay virtual buffer in Open3DBench; HBT RC/coupling is not modeled.",
        "- WNS/TNS come from real OpenROAD extraction/OpenSTA on the W_r6 detailed DEFs; power/area are",
        "  report_power/report_design_area model outputs; not signoff.",
        "- Power under the pin-clocked policy excludes clock-network switching from a port-rooted clock; e.g.",
        "  AES uniform-vclk power 0.281 W vs official port-clocked proxy 0.345 W. Do not mix the two power",
        "  definitions.",
        "- These H3D benchmark netlists are pre-CTS/pre-buffer placement netlists: some nets have fanout/",
        "  capacitance far above the Liberty max_cap index (e.g. ariane worst path t60795/ZN has 339 fanout",
        "  and 839.5 fF, giving a 14 ns extrapolated driver delay). OpenSTA still reports a deterministic",
        "  proxy number, but this is why extreme WNS/TNS values occur and why these numbers are not signoff.",
        f"- `check_setup` reports unconstrained endpoints in several cases ({unc_items}; table column lists",
        "  them); WNS/TNS cover only constrained paths. This is another limitation of the proxy netlist,",
        "  not a fabricated zero.",
        "- For classic-library cases, cell/pin names are mapped to the Open3DBench Nangate45 library by",
        "  exact physical geometry (size + pin RECT sets); 67/67 classic cells mapped (54 same-name exact,",
        "  8 renamed exact, 1 fill/antenna special, 4 sequential exact on all classic pins + unused QN);",
        "  see `classic_to_nangate45.json` in each case. No timing model is invented.",
        "- The Total row sums physical W_r6 metrics only; WNS/TNS are not summed because each design has",
        "  a different number of endpoints and its own violation distribution.",
        "",
    ]
    (OUT.parent / "uniform_vclk_summary.md").write_text("\n".join(lines))
    print("\n".join(lines))


if __name__ == "__main__":
    main()
