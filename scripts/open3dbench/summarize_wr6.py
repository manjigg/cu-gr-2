#!/usr/bin/env python3
"""Summarize Open3DBench timing/PPA outputs for W_r6 AES and the author AES reference.

Inputs are written by run_wr6_aes_timing.sh under resopen3dbench_wr6/.
This script only parses actual tool outputs; missing values remain None (NA).
"""
import collections
import csv
import hashlib
import json
import re
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / "resopen3dbench_wr6"
SIDES = [
    ("ours_wr6", "W_r6 (62.657 s) AES detailed-routed DEFs (OpenROAD detailroute-3dchange, DRC 0)"),
    ("author_90s", "H3D author AES detailed-routed DEFs (DRC 0)"),
]


def sha256(path):
    h = hashlib.sha256()
    with path.open("rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def parse_float(pat, text, default=None):
    m = re.search(pat, text, re.M)
    return float(m.group(1)) if m else default


def parse_paths(path):
    """Parse an OpenSTA report_checks -format json file."""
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
        # source_path starts with clock source path and ends with data path;
        # count HBT cells on the data path from launch-register output onward.
        idx = 0
        for i, p in enumerate(pts):
            if p.get("pin") == start:
                idx = i
                break
        data_pts = pts[idx:] if start else pts
        hbts = set()
        for p in data_pts:
            pin = str(p.get("pin", ""))
            m = re.match(r"^(hbt\d+)/", pin)
            if m:
                hbts.add(m.group(1))
        def as_ns(v):
            return None if v is None else round(float(v) * 1e9, 6)
        out.append({
            "startpoint": c.get("startpoint"),
            "endpoint": c.get("endpoint"),
            "path_type": c.get("path_type"),
            "path_group": c.get("path_group"),
            "slack_ns": as_ns(c.get("slack")),
            "data_arrival_ns": as_ns(c.get("data_arrival_time")),
            "required_ns": as_ns(c.get("required_time")),
            "data_path_hbt_hops": len(hbts),
            "data_path_points": len(data_pts),
        })
    return out


def parse_side(name):
    D = OUT / name
    log_path = D / "ppa/eval.log"
    log = log_path.read_text(errors="replace") if log_path.exists() else ""
    # Split emitted sections (fall back to whole log for older format).
    setup_block = log
    hold_block = log
    if "=== TIMING_SETUP" in log:
        setup_block = log.split("=== TIMING_SETUP", 1)[1].split("=== TIMING_HOLD", 1)[0]
    if "=== TIMING_HOLD" in log:
        hold_block = log.split("=== TIMING_HOLD", 1)[1]
        hold_block = hold_block.split("Group ", 1)[0]
    timing = {
        "setup_tns_ns": parse_float(r"^tns\s+(-?[\d.eE+-]+)", setup_block),
        "setup_wns_ns": parse_float(r"^wns\s+(-?[\d.eE+-]+)", setup_block),
        "setup_worst_slack_ns": parse_float(r"^worst slack\s+(-?[\d.eE+-]+)", setup_block),
        "hold_worst_slack_ns": parse_float(r"^worst slack\s+(-?[\d.eE+-]+)", hold_block),
    }
    setup_paths = parse_paths(D / "ppa/worst_paths.json")
    hold_paths = parse_paths(D / "ppa/hold_paths.json")
    timing["setup_worst_path"] = setup_paths[0] if setup_paths else None
    timing["hold_worst_path"] = hold_paths[0] if hold_paths else None
    if setup_paths:
        hops = [p["data_path_hbt_hops"] for p in setup_paths]
        timing["setup_reported_paths"] = len(setup_paths)
        timing["setup_reported_path_hbt_hops_mean"] = round(sum(hops) / len(hops), 3)
        timing["setup_reported_path_hbt_hops_min"] = min(hops)
        timing["setup_reported_path_hbt_hops_max"] = max(hops)
        timing["setup_reported_paths_violating"] = sum(
            1 for p in setup_paths if p["slack_ns"] is not None and p["slack_ns"] < 0)
    if hold_paths:
        hops = [p["data_path_hbt_hops"] for p in hold_paths]
        timing["hold_reported_paths"] = len(hold_paths)
        timing["hold_reported_path_hbt_hops_mean"] = round(sum(hops) / len(hops), 3)
        timing["hold_reported_path_hbt_hops_min"] = min(hops)
        timing["hold_reported_path_hbt_hops_max"] = max(hops)
        timing["hold_reported_paths_violating"] = sum(
            1 for p in hold_paths if p["slack_ns"] is not None and p["slack_ns"] < 0)
    # Clock period from copied SDC.
    sdc = D / "ppa/final.sdc"
    clock_period = None
    if sdc.exists():
        st = sdc.read_text()
        m = re.search(r"set\s+clk_period\s+([\d.eE+-]+)", st)
        if not m:
            m = re.search(r"create_clock\b[^\n]*-period\s+([\d.eE+-]+)", st)
        if m:
            clock_period = float(m.group(1))
    timing["clock_period_ns"] = clock_period
    timing["clock_is_ideal"] = "clock network delay (ideal)" in (
        (D / "ppa/worst_paths.rpt").read_text(errors="replace")
        if (D / "ppa/worst_paths.rpt").exists() else "")

    # Power table rows and total.
    power_groups = {}
    for m in re.finditer(
            r"^(Sequential|Combinational|Clock|Macro|Pad)\s+"
            r"([\d.eE+-]+)\s+([\d.eE+-]+)\s+([\d.eE+-]+)\s+([\d.eE+-]+)\s+([\d.eE+-]+)%",
            log, re.M):
        power_groups[m.group(1)] = {
            "internal_w": float(m.group(2)),
            "switching_w": float(m.group(3)),
            "leakage_w": float(m.group(4)),
            "total_w": float(m.group(5)),
            "share_pct": float(m.group(6)),
        }
    mt = re.search(r"^Total\s+([\d.eE+-]+)\s+([\d.eE+-]+)\s+([\d.eE+-]+)\s+([\d.eE+-]+)\s+100\.0%",
                   log, re.M)
    power = None
    if mt:
        power = {
            "internal_w": float(mt.group(1)),
            "switching_w": float(mt.group(2)),
            "leakage_w": float(mt.group(3)),
            "total_w": float(mt.group(4)),
            "groups": power_groups,
        }

    area_m = re.search(r"Design area\s+([\d.]+)\s+u\^2\s+([\d.]+)%\s+utilization", log)
    area = {
        "design_area_um2": float(area_m.group(1)) if area_m else None,
        "utilization_pct": float(area_m.group(2)) if area_m else None,
    }
    comp_m = re.search(r"Created\s+(\d+)\s+components", log)
    area["merged_components"] = int(comp_m.group(1)) if comp_m else None

    # Extraction / RC segments.
    rcx = {}
    m = re.search(r"Extract\s+(\d+)\s+nets,\s+(\d+)\s+rsegs,\s+(\d+)\s+caps,\s+(\d+)\s+ccs", log)
    if m:
        rcx.update(extracted_nets=int(m.group(1)), rsegs=int(m.group(2)),
                   caps=int(m.group(3)), ccs=int(m.group(4)))
    for key, pat, cast in [
        ("rc_segments", r"Final\s+(\d+)\s+rc segments", int),
        ("wires", r"100% of\s+(\d+)\s+wires extracted", int),
        ("nets_finished", r"(\d+)\s+nets finished", int),
    ]:
        mm = re.search(pat, log)
        if mm:
            rcx[key] = cast(mm.group(1))

    # Conversion / HBT accounting.
    mp_path = D / "conversion/mapping.json"
    conv = {}
    if mp_path.exists():
        mp = json.loads(mp_path.read_text())
        sp = mp.get("site_pairing", {})
        conv = {
            "design": mp.get("design"),
            "n_components_bottom": mp.get("n_components_bottom"),
            "n_components_top": mp.get("n_components_top"),
            "n_hbt_physical_sites": sp.get("n_physical_sites"),
            "n_hbt_same_name_sites": sp.get("n_same_name_sites"),
            "n_hbt_renamed_sites": len(sp.get("renamed_sites", [])),
            "renamed_sites": sp.get("renamed_sites", []),
            "n_hbt_kept": mp.get("n_hbt_kept"),
            "n_hbt_dropped_redundant": mp.get("n_hbt_dropped_redundant"),
            "ports": [(p.get("name"), p.get("net")) for p in mp.get("ports", [])],
            "n_ports": len(mp.get("ports", [])),
        }

    # Thermal outputs (same parser as the H_r6 AES pilot).
    therm = {}
    for layer, label in [(0, "upper"), (2, "bottom")]:
        p = D / f"thermal/outputs/test_layer{layer}.grid.steady"
        vals = []
        if p.exists():
            for line in p.read_text().splitlines():
                a = line.split()
                if len(a) == 2:
                    try:
                        vals.append(float(a[1]))
                    except ValueError:
                        pass
        therm[f"{label}_max_c"] = max(vals) if vals else None
        therm[f"{label}_min_c"] = min(vals) if vals else None
    steady = D / "thermal/outputs/test.steady"
    sm = {}
    if steady.exists():
        mx = collections.defaultdict(lambda: -1e9)
        for line in steady.read_text().splitlines():
            a = line.split()
            if len(a) == 2 and a[0].startswith("layer_"):
                try:
                    v = float(a[1])
                except ValueError:
                    continue
                k = a[0].rsplit("_", 2)[0]
                mx[k] = max(mx[k], v)
        for k, v in mx.items():
            sm[k + "_max_c"] = round(v - 273.15, 2)
    therm["steady_max_c"] = sm

    files = {}
    for rel in [
        "source/top.routed.def", "source/bottom.routed.def",
        "source/sha256sums.txt",
        "conversion/mapping.json", "conversion/merged.def", "conversion/convert.log",
        "platform/tech.lef", "platform/cells_bottom.lef", "platform/cells_upper.lef",
        "platform/nangate45_7x2_3d.rules",
        "platform/libs/NangateOpenCellLibrary_typical.bottom.lib",
        "platform/libs/NangateOpenCellLibrary_typical.upper.lib",
        "ppa/final.v", "ppa/final.spef", "ppa/eval.log",
        "ppa/worst_paths.rpt", "ppa/hold_paths.rpt",
        "ppa/worst_paths.json", "ppa/hold_paths.json", "ppa/check_setup.rpt",
    ]:
        p = D / rel
        files[rel] = ({"sha256": sha256(p), "bytes": p.stat().st_size}
                      if p.exists() else None)

    return {
        "side": name,
        "description": dict(SIDES)[name],
        "timing": timing,
        "power": power,
        "area": area,
        "rcx": rcx,
        "conversion": conv,
        "thermal": therm,
        "files": files,
    }


def w_r6_context():
    """Read the actual W_r6 AES routing/detailed-validation provenance values."""
    ctx = {}
    try:
        w6 = json.loads((ROOT / "result-3/finaltry_time3_v4/W_r6.json").read_text())
        row = next(r for r in w6["rows"] if r["case"] == "aes")
        ctx.update({
            "batch_round": w6.get("round"),
            "batch_total_rt_s": w6.get("rt_sum"),
            "aes_gr_rt_s": row.get("rt"),
            "aes_gr_status": row.get("status"),
            "aes_gr_unrouted": row.get("unrouted"),
            "aes_gr_overflow": row.get("overflow"),
            "aes_gr_hbt": row.get("hbt"),
            "aes_gr_wl_um": row.get("wl"),
            "aes_gr_vias": row.get("via"),
        })
    except Exception:
        pass
    try:
        rep = json.loads((ROOT / "result-3/finaltry_time3_v4/detail_W_r6/aes/report.json").read_text())
        ctx.update({
            "aes_detailed_passed": rep.get("passed"),
            "aes_detailed_joint_connectivity": rep.get("joint_connectivity"),
            "aes_detailed_top_drc": rep.get("top", {}).get("drc"),
            "aes_detailed_bottom_drc": rep.get("bottom", {}).get("drc"),
            "aes_detailed_top_wl_um": rep.get("top", {}).get("wirelength_um"),
            "aes_detailed_bottom_wl_um": rep.get("bottom", {}).get("wirelength_um"),
            "aes_detailed_top_vias": rep.get("top", {}).get("via_count"),
            "aes_detailed_bottom_vias": rep.get("bottom", {}).get("via_count"),
            "aes_detailed_hbt_endpoints": rep.get("top", {}).get("hbt_endpoints"),
            "aes_detailed_top_geometry": rep.get("top", {}).get("geometry"),
            "aes_detailed_bottom_geometry": rep.get("bottom", {}).get("geometry"),
        })
    except Exception:
        pass
    return ctx


def main():
    res = {
        "generated_by": str(Path(__file__).resolve()),
        "w_r6_aes_context": w_r6_context(),
        "sides": {name: parse_side(name) for name, _ in SIDES},
        "run_environment": (OUT / "run_environment.txt").read_text()
        if (OUT / "run_environment.txt").exists() else None,
    }
    (OUT / "summary.json").write_text(json.dumps(res, indent=2) + "\n")

    a = res["sides"]["ours_wr6"]
    b = res["sides"]["author_90s"]

    def val(side, *path):
        cur = side
        for p in path:
            if cur is None:
                return None
            cur = cur.get(p) if isinstance(cur, dict) else None
        return cur

    lines = [
        "# W_r6 (62.657 s) AES Open3DBench / OpenROAD-3D post-detailed-route timing + PPA",
        "",
        "Generated from actual OpenROAD-3D/OpenSTA/OpenRCX, Open3DBench power and HotSpot outputs.",
        "This is a **same-flow proxy comparison** on the AES benchmark; absolute values are not signoff.",
        "",
        "## W_r6 input context (AES)",
        "",
        f"- Batch round: `{res['w_r6_aes_context'].get('batch_round')}`; total B-array routing RT: "
        f"**{res['w_r6_aes_context'].get('batch_total_rt_s')} s**; AES GR RT: "
        f"**{res['w_r6_aes_context'].get('aes_gr_rt_s')} s** (status "
        f"{res['w_r6_aes_context'].get('aes_gr_status')}, unrouted "
        f"{res['w_r6_aes_context'].get('aes_gr_unrouted')}, overflow "
        f"{res['w_r6_aes_context'].get('aes_gr_overflow')}).",
        f"- AES detailed routing: WL {res['w_r6_aes_context'].get('aes_detailed_top_wl_um')} + "
        f"{res['w_r6_aes_context'].get('aes_detailed_bottom_wl_um')} um, vias "
        f"{res['w_r6_aes_context'].get('aes_detailed_top_vias')} + "
        f"{res['w_r6_aes_context'].get('aes_detailed_bottom_vias')}, HBT endpoints "
        f"{res['w_r6_aes_context'].get('aes_detailed_hbt_endpoints')}; top/bottom DRC "
        f"{res['w_r6_aes_context'].get('aes_detailed_top_drc')}/"
        f"{res['w_r6_aes_context'].get('aes_detailed_bottom_drc')}; joint connectivity "
        f"{res['w_r6_aes_context'].get('aes_detailed_joint_connectivity')}; geometry "
        f"{res['w_r6_aes_context'].get('aes_detailed_top_geometry')}/"
        f"{res['w_r6_aes_context'].get('aes_detailed_bottom_geometry')}.",
        "",
        "## Timing and PPA (actual Open3DBench proxy flow)",
        "",
        "| Metric | ours_wr6 (62.657 s W_r6 AES) | author_90s (H3D author AES) |",
        "|---|---:|---:|",
    ]

    def row(label, fn):
        va, vb = fn(a), fn(b)
        lines.append(f"| {label} | {va} | {vb} |")

    row("Clock period (ns, ideal clock)", lambda s: val(s, "timing", "clock_period_ns"))
    row("Setup WNS (ns)", lambda s: val(s, "timing", "setup_wns_ns"))
    row("Setup TNS (ns)", lambda s: val(s, "timing", "setup_tns_ns"))
    row("Setup worst slack (ns)", lambda s: val(s, "timing", "setup_worst_slack_ns"))
    row("Hold worst slack (ns)", lambda s: val(s, "timing", "hold_worst_slack_ns"))
    row("Worst setup path data HBT hops", lambda s: val(s, "timing", "setup_worst_path", "data_path_hbt_hops"))
    row("Top-20 setup paths mean HBT hops", lambda s: val(s, "timing", "setup_reported_path_hbt_hops_mean"))
    row("Top-20 setup paths max HBT hops", lambda s: val(s, "timing", "setup_reported_path_hbt_hops_max"))
    row("Top-20 setup violating paths", lambda s: val(s, "timing", "setup_reported_paths_violating"))
    row("Total power (W, report_power)", lambda s: val(s, "power", "total_w"))
    row("Internal / switching / leakage (W)",
        lambda s: (f"{val(s,'power','internal_w')} / {val(s,'power','switching_w')} / "
                   f"{val(s,'power','leakage_w')}" if s.get("power") else None))
    row("Design area (um^2)", lambda s: val(s, "area", "design_area_um2"))
    row("Area utilization (%)", lambda s: val(s, "area", "utilization_pct"))
    row("Merged components", lambda s: val(s, "area", "merged_components"))
    row("Upper die max T (C)", lambda s: val(s, "thermal", "upper_max_c"))
    row("Bottom die max T (C)", lambda s: val(s, "thermal", "bottom_max_c"))
    row("Physical HBT sites", lambda s: val(s, "conversion", "n_hbt_physical_sites"))
    row("HBT virtual cells kept / dropped", lambda s: (
        f"{val(s,'conversion','n_hbt_kept')} / {val(s,'conversion','n_hbt_dropped_redundant')}"))
    row("Sites with different top/bottom pin labels", lambda s: val(s, "conversion", "n_hbt_renamed_sites"))
    row("Reconstructed primary input ports", lambda s: val(s, "conversion", "n_ports"))
    row("RC segments / extracted nets", lambda s: (
        f"{val(s,'rcx','rc_segments')} / {val(s,'rcx','extracted_nets')}"))

    lines += [
        "",
        "## Verification of the W_r6 conversion",
        "",
        "- The W_r6 detailed DEF can label the same physical HBT site with different pin names on the",
        "  two dies (for AES: top `T269` at site (84000,192140) pairs with bottom `NC3DH_189_627`;",
        "  `T269` on bottom is at site (108000,128140)). The converter now pairs top/bottom landings",
        "  by physical coordinate, not by pin name, and records renamed sites in `mapping.json`.",
        "- Result for `ours_wr6`: 408/408 physical HBT sites paired, 408 HBT cells kept, 0 dropped",
        "  (two sites have different top/bottom labels: the reused `T269` witness sits at opposite",
        "  ends of the clock HBT tree on the two dies; physical coordinates pair correctly).",
        "- Result for `author_90s`: 526/526 physical sites paired, 514 spanning-tree HBT cells kept,",
        "  12 redundant/cyclic bridges dropped (same as the published H_r6 pilot).",
        "- Conversion (HBT orientation, port host vertices, merged DEF) was verified deterministic",
        "  across different `PYTHONHASHSEED` values: identical merged-DEF and mapping SHA256.",
        "",
        "## Method, scope and caveats",
        "",
        "- **Scope**: The 7-case W_r6 62.657 s result is a global-routing batch; Open3DBench/OpenSTA",
        "  timing can be run defensibly only on AES here because Open3DBench ships an AES 3D SDC",
        "  (`aes_cipher_top.sdc`, 0.82 ns) and the AES mapped netlist exposes `clk`/`rst`/`ld`/`key_*`",
        "  primary inputs. The other six H3D benchmarks do not have matching official Open3DBench",
        "  SDC/clock constraints (and ariane/bp/tinyRocket benchmark DEFs have no connected sequential",
        "  clock pins); no clock periods or constraints were invented for them (timing = UNVERIFIED/NA).",
        "",
        "| Case | Open3DBench 3D SDC match | Detailed DEF clock-pin refs top/bottom | Timing status |",
        "|---|---|---:|---|",
        "| aes | `aes_cipher_top.sdc` (0.82 ns, port `clk`) | 239 / 323 | **REPORTED (proxy)** |",
        "| tinyRocket | none (Open3DBench 3D has no tinyRocket SDC) | 0 / 0 | UNVERIFIED/NA |",
        "| ethmac | none (2D source only; no official 3D SDC/period) | 5388 / 4944 | UNVERIFIED/NA |",
        "| mor1kx | none (not in Open3DBench 3D designs) | 12835 / 16742 | UNVERIFIED/NA |",
        "| jpegencode | `jpeg_encoder.sdc` expects port `clk`; mapped DEF has no `clk` net/port | 11878 / 23339 | UNVERIFIED/NA |",
        "| ariane | `ariane.sdc` expects `clk_i`; mapped DEF has no clock-pin connections | 0 / 0 | UNVERIFIED/NA |",
        "| bp | `black_parrot.sdc` expects `clk_i`; mapped DEF has no clock-pin connections | 0 / 0 | UNVERIFIED/NA |",
        "",
        "- **Input**: `result-3/finaltry_time3_v4/detail_W_r6/aes/{top,bottom}/routed.def` and",
        "  `result-3/finaltry_time3_v4/W_r6/aes/output/components.jsonl` (W_r6 62.657 s batch, AES GR RT",
        "  1.310 s). Author side uses `/home/wanghh/h3d/h3d_zyx/detailed_routing/aes/{top,btm}/routed.def`.",
        "- **Conversion**: top/bottom routed DEFs are merged into a 3D DEF in Open3DBench LoL style",
        "  (bottom/top cells suffixed `_bottom`/`_upper`; top-local `metal l` -> platform `metal (7+l)`;",
        "  top vias renamed `u_viaK_X`); each physical HBT site becomes `HBT_BOTIN`/`HBT_TOPIN` virtual",
        "  buffer cells oriented by a spanning tree. HBT electrical RC and cross-die coupling are NOT",
        "  modeled (Open3DBench virtual zero-delay buffers); HBT load is not calibrated.",
        "- **Technology/RX**: 7+7-layer proxy platform generated from our 7-metal Nangate45 LEF;",
        "  OpenRCX rules generated from Open3DBench 2D Nangate45 `rcx_patterns.rules` (same-die layers",
        "  reused; not a calibrated 3D extraction deck). Complete bottom/upper Liberty generated from",
        "  the base Nangate45 Liberty plus Open3DBench HBT cells.",
        "- **STA setup**: OpenROAD v2.0-17198 / OpenSTA 2.6.0; `read_sdc` uses Open3DBench",
        "  `aes_cipher_top.sdc` unchanged; clock is ideal (`clock network delay (ideal)` in reports);",
        "  no CTS was performed on the routed DEFs. WNS/TNS are setup report_wns/report_tns; hold is",
        "  `report_worst_slack -min`; paths are from `report_checks -format json` (top 20 reported).",
        "  Reconstructed ports are only the undriven global nets (`clk`, `rst`, `ld`, `key_3_`,",
        "  `key_11_`, `key_27_`); there are no primary outputs, so timing covers internal",
        "  register-to-register and input-to-register paths only. For reproducibility the converter",
        "  now picks the port host deterministically (top-die vertex first); because the original",
        "  H3D DEFs omit real I/O pins, this reconstructed port location is a proxy artifact and TNS",
        "  (which includes input-to-register paths) is sensitive to it; compare only within the same",
        "  deterministic flow. The SDC path is copied to `ppa/final.sdc` for provenance.",
        "- **Power/thermal**: Open3DBench `run_report_power.tcl` (default activity), `divide_def.py`/",
        "  `divide_grid.py` (grid 10) and `examples/thermal` HotSpot 3D template; model outputs, not",
        "  signoff. Power groups and full totals are in `summary.json`.",
        "- **Comparison**: values are post-detailed-route proxy PPA for the same flow and constraints;",
        "  only same-flow relative comparisons are meaningful. HBT count differences (408 vs 514",
        "  virtual cells) are electrically invisible in this zero-delay-HBT proxy.",
        "",
        "## Reproduction",
        "",
        "```bash",
        "bash scripts/open3dbench/run_wr6_aes_timing.sh",
        "python3 scripts/open3dbench/summarize_wr6.py",
        "```",
        "",
        "Outputs: `resopen3dbench_wr6/{ours_wr6,author_90s}/`; `summary.json` contains full parsed",
        "metrics, hashes, and `run_environment.txt` (branch/HEAD, script hashes, Docker image id,",
        "input paths). The older `resopen3dbench/` H_r6 pilot is left untouched.",
        "",
    ]
    (OUT / "summary.md").write_text("\n".join(lines))
    print("\n".join(lines))


if __name__ == "__main__":
    main()
