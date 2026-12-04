#!/usr/bin/env python3
"""Generate a reproducible F2F-JDAG manifest from the original paired DEFs.

The two input DEFs are never modified.  HBT cut ports (T*) are paired by name
and by net name; their positions in the original DEF are only provenance.  The
router is free to select any legal 3 um array site for each physical HBT.
"""
import argparse
import hashlib
import json
import re
from pathlib import Path

CASES = ["aes", "tinyRocket", "ethmac", "mor1kx", "jpegencode", "ariane", "bp"]
LEF_BY_CASE = {
    "aes": "NangateOpenCellLibraryWithMacro.lef",
    "tinyRocket": "NangateOpenCellLibraryWithMacro.lef",
    "ethmac": "NangateOpenCellLibraryWithoutMacro.lef",
    "mor1kx": "NangateOpenCellLibraryWithoutMacro.lef",
    "jpegencode": "NangateOpenCellLibraryWithoutMacro.lef",
    "ariane": "NangateOpenCellLibraryWithMacro.lef",
    "bp": "NangateOpenCellLibraryWithMacro.lef",
}
PACKAGE_DBU = 2000
HBT_ORIGIN = (3000, 3000)
HBT_PITCH = (6000, 6000)
HBT_MIN_SPACING = 6000
HBT_COST = 4.0


def sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def section(text, name):
    match = re.search(r"^" + name + r" (\d+) ;\s*(.*?)^END " + name + r"\b", text, re.M | re.S)
    if not match:
        raise ValueError("Missing " + name + " section")
    return int(match.group(1)), match.group(2)


def parse_ports(path):
    text = path.read_text()
    count, body = section(text, "PINS")
    ports = {}
    for match in re.finditer(r"^\s*-\s+(\S+)\s+\+ NET (\S+)", body, re.M):
        name, net = match.group(1), match.group(2)
        if not re.fullmatch(r"T\d+", name):
            continue
        if name in ports:
            raise ValueError(f"Duplicate cut port {name} in {path}")
        ports[name] = net
    if len(ports) != count:
        # A benchmark may also contain ordinary top-level ports.  Only the T*
        # cut ports are mapped; every T* port must still be unique.
        pass
    if not ports:
        raise ValueError("No T* cut ports in " + str(path))
    if len(set(ports.values())) != len(ports):
        raise ValueError("Cut-port nets are not one-to-one in " + str(path))
    area = re.search(r"DIEAREA \( (-?\d+) (-?\d+) \) \( (-?\d+) (-?\d+) \)", text)
    if not area:
        raise ValueError("Missing DIEAREA in " + str(path))
    units = int(re.search(r"UNITS DISTANCE MICRONS (\d+)", text).group(1))
    shape = re.search(r"\+\s*LAYER\s+(\S+)\s+\(\s*(-?\d+)\s*(-?\d+)\s*\)\s*\(\s*(-?\d+)\s*(-?\d+)\s*\)", body)
    half_width = None
    if shape:
        x0, y0, x1, y1 = map(int, shape.groups()[1:])
        if x0 == y0 == -x1 == -y1 and x1 > 0:
            half_width = x1
    return dict(ports=ports, area=list(map(int, area.groups())),
                units=units, half_width=half_width, raw=text)


def manifest(case, stage_seconds, seed_seconds, options):
    root = Path(__file__).resolve().parents[2] / "benchmarks"
    lef = root / LEF_BY_CASE[case]
    top_def = root / case / f"{case}_top_hbt.place.def"
    btm_def = root / case / f"{case}_btm_hbt.place.def"
    top = parse_ports(top_def)
    btm = parse_ports(btm_def)
    if top["ports"] != btm["ports"]:
        raise ValueError("Paired cut ports disagree for " + case)
    if top["units"] != PACKAGE_DBU or btm["units"] != PACKAGE_DBU:
        raise ValueError("Unexpected DEF database unit for " + case)
    mapping = []
    for port, net in top["ports"].items():
        side = dict(net=net, cut_port=port)
        mapping.append(dict(top=side, bottom=side))

    low = [max(top["area"][0], btm["area"][0]), max(top["area"][1], btm["area"][1])]
    high = [min(top["area"][2], btm["area"][2]), min(top["area"][3], btm["area"][3])]
    points = []
    for axis in range(2):
        origin, pitch = HBT_ORIGIN[axis], HBT_PITCH[axis]
        points.append(list(range(low[axis] + (origin - low[axis]) % pitch, high[axis] + 1, pitch)))
    sites = []
    for x in points[0]:
        for y in points[1]:
            sites.append(dict(id=len(sites), xy=[x, y], layers=[["metal7", "metal7"]], capacity=1))

    half_widths = [h for h in (top["half_width"], btm["half_width"]) if h]
    half_width = half_widths[0] if len(set(half_widths)) == 1 else None

    result = {
        "bonded_dbu": PACKAGE_DBU,
        "dies": [
            dict(lef=str(lef), **{"def": str(top_def)},
                 via_capacity="track_intersections",
                 transform=dict(axes=[0, 1], signs=[1, 1], offset=[0, 0])),
            dict(lef=str(lef), **{"def": str(btm_def)},
                 via_capacity="track_intersections",
                 transform=dict(axes=[0, 1], signs=[1, 1], offset=[0, 0])),
        ],
        "mapping": mapping,
        "routing_mode": "f2f_jdag",
        "bonding": dict(origin=list(HBT_ORIGIN), pitch=list(HBT_PITCH),
                        min_spacing=HBT_MIN_SPACING, keepouts=[], sites=sites),
        "weights": dict(wire_um=1.0, via=1.0, hbt=HBT_COST, congestion=1.0, overflow=1.0),
        "seed_seconds": seed_seconds,
        "stage_seconds": stage_seconds,
        "jdag_stage2_seconds": options.get("jdag_stage2_seconds", stage_seconds),
        "jdag_stage3_seconds": options.get("jdag_stage3_seconds", stage_seconds),
        "jdag_maze_net_seconds": options.get("jdag_maze_net_seconds", options.get("jdag_net_seconds", 1.0)),
        "jdag_large_net_pins": options.get("jdag_large_net_pins", 128),
        "jdag_large_net_seconds": options.get("jdag_large_net_seconds", 10.0),
        "jdag_maze_large_net_seconds": options.get("jdag_maze_large_net_seconds", 60.0),
        "jdag_max_nodes": options.get("jdag_max_nodes", 250000),
        "jdag_max_nodes_per_pin": options.get("jdag_max_nodes_per_pin", 0),
        "jdag_repair_seconds": options.get("jdag_repair_seconds", 30.0),
        "jdag_huge_fallback_pins": options.get("jdag_huge_fallback_pins", 200),
        "jdag_huge_fallback_sites": options.get("jdag_huge_fallback_sites", 8),
        "jdag_huge_fallback_trials": options.get("jdag_huge_fallback_trials", 8),
        "jdag_huge_fallback_net_seconds": options.get("jdag_huge_fallback_net_seconds", 60.0),
        "jdag_huge_fallback_seconds": options.get("jdag_huge_fallback_seconds", 0.0),
        "jdag_net_seconds": options.get("jdag_net_seconds", 1.0),
        "jdag_portal_width": options.get("jdag_portal_width", 4),
        "jdag_max_portal_width": options.get("jdag_max_portal_width", 32),
        "jdag_stage2_rounds": options.get("jdag_stage2_rounds", 3),
        "jdag_order": options.get("jdag_order", "hpwl"),
        "jdag_stage3_order": options.get("jdag_stage3_order", "default"),
        "jdag_stage3_rounds": options.get("jdag_stage3_rounds", 4),
        "sparse_stride": options.get("sparse_stride", 4),
        "dp_solver": options.get("dp_solver", "adaptive"),
        "dp_max_subset_states": options.get("dp_max_subset_states", 1048576),
        "dp_max_streams_bs": options.get("dp_max_streams_bs", 12),
        "jdag_overflow_weight": options.get("jdag_overflow_weight", 1.0),
        "jdag_maze_astar": options.get("jdag_maze_astar", True),
        "provenance": {
            "benchmark": case,
            "files": {str(path): sha256(path) for path in (lef, top_def, btm_def)},
            "cut_ports": len(mapping),
            "hbt_sites": len(sites),
            "hbt_array": dict(origin=list(HBT_ORIGIN), pitch=list(HBT_PITCH),
                              min_spacing=HBT_MIN_SPACING),
        },
    }
    weights = dict(wire_um=1.0, via=1.0, hbt=HBT_COST, congestion=1.0, overflow=1.0)
    weights.update(options.get("weights", {}))
    result["weights"] = weights
    if half_width is not None:
        result["dies"][0]["landing_half_width_dbu"] = half_width
        result["dies"][1]["landing_half_width_dbu"] = half_width
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("case", choices=CASES)
    parser.add_argument("output", type=Path)
    parser.add_argument("--stage-seconds", type=float, default=120.0)
    parser.add_argument("--seed-seconds", type=float, default=1200.0)
    parser.add_argument("--options", type=Path)
    args = parser.parse_args()
    options = json.loads(args.options.read_text()) if args.options else {}
    data = manifest(args.case, args.stage_seconds, args.seed_seconds, options)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(data, indent=2) + "\n")
    print(json.dumps({"case": args.case, "mapping": len(data["mapping"]),
                      "sites": len(data["bonding"]["sites"]),
                      "manifest": str(args.output)}))


if __name__ == "__main__":
    main()
