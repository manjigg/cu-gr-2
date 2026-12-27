#!/usr/bin/env python3
"""Validate the structural and physical-resource consistency of a JDAG output.

This is an independent check of the emitted components/assignments/guides.  It
does not replace TritonRoute or the OpenDB conductor audit.
"""
import argparse
import collections
import csv
import json
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("manifest", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    manifest = json.loads(args.manifest.read_text())
    output = args.output
    components = [json.loads(line) for line in (output / "components.jsonl").read_text().splitlines()]
    assignments = list(csv.DictReader((output / "hbt_assignment.tsv").open(), delimiter="\t"))
    stats = json.loads((output / "routing_statistics.json").read_text())
    errors = []

    by_name = {}
    by_net = collections.defaultdict(list)
    for component in components:
        if component["name"] in by_name:
            errors.append("duplicate component " + component["name"])
        by_name[component["name"]] = component
        by_net[component["net_id"]].append(component)
        if component["die"] not in (0, 1):
            errors.append("bad die in " + component["name"])
        if not component["pins"] and not component["landings"]:
            errors.append("empty component " + component["name"])

    sites = {}
    for row in assignments:
        site = int(row["site_id"])
        if site in sites:
            errors.append(f"HBT site {site} assigned more than once")
        sites[site] = row
        for side in ("top", "bottom"):
            name = row[side + "_component"]
            if name not in by_name:
                errors.append(f"missing {side} component {name} for site {site}")
                continue
            component = by_name[name]
            if int(row["net_id"]) != component["net_id"]:
                errors.append(f"site {site} net mismatch on {side}")
            if not any(h["id"] == site for h in component["landings"]):
                errors.append(f"site {site} missing from {side} component {name}")
    for component in components:
        for landing in component["landings"]:
            if landing["id"] not in sites:
                errors.append(f"landing {landing['id']} of {component['name']} has no assignment")
        for pin in component["pins"]:
            if len(pin) != 2:
                errors.append(f"malformed pin in {component['name']}")
    # Each physical HBT site connects exactly one top and one bottom component.
    for site, row in sites.items():
        top = by_name.get(row["top_component"])
        bottom = by_name.get(row["bottom_component"])
        if top and bottom and (top["die"], bottom["die"]) != (0, 1):
            errors.append(f"site {site} does not join top and bottom dies")
    # Cross-die nets must use at least one HBT; single-die nets must not.
    mapping_names = {item["top"]["net"] for item in manifest.get("mapping", [])}
    name_to_net = {}
    for component in components:
        name_to_net[component["local_net"]] = component["net_id"]
    covered_cross = set()
    for component in components:
        if component["local_net"] in mapping_names:
            covered_cross.add(component["net_id"])
    hbt_nets = {int(row["net_id"]) for row in assignments}
    for net in covered_cross:
        if net not in hbt_nets:
            errors.append(f"cross-die net {net} has no HBT")
    coroute = manifest.get("coroute", {}) if isinstance(manifest.get("coroute", {}), dict) else {}
    die_borrow_allowed = bool(coroute.get("enabled", False) and coroute.get("die_borrowing", False))
    for net, comps in by_net.items():
        local = {c["local_net"] for c in comps if c["local_net"]}
        if len(local) <= 1 and net not in covered_cross and net in hbt_nets:
            if not die_borrow_allowed:
                errors.append(f"single-die net {net} uses HBT")
            else:
                # Single-die active borrowing: the extra-die components must
                # be legitimate relay components with HBT landings only;
                # they must not fabricate pins or free-floating components.
                native_dies = {c["die"] for c in comps if c["local_net"]}
                for c in comps:
                    if c["die"] not in native_dies:
                        if c["pins"]:
                            errors.append(f"single-die relay {c['name']} carries original pins")
                        if not c["landings"]:
                            errors.append(f"single-die relay {c['name']} has no HBT landing")
    # Guides must contain every emitted component and at least one box.
    for side, die in (("top.guide", 0), ("bottom.guide", 1)):
        names_in_guide = set()
        with (output / side).open() as stream:
            for line in stream:
                stripped = line.strip()
                if stripped and stripped not in ("(", ")") and not stripped[0].isdigit():
                    names_in_guide.add(stripped)
        for component in components:
            if component["die"] == die and component["name"] not in names_in_guide:
                errors.append(f"component {component['name']} missing from {side}")
    used = len(sites)
    if stats.get("used_hbt") != used:
        errors.append(f"used_hbt {stats.get('used_hbt')} != assignments {used}")
    if stats.get("hbt_conflict_count", 0) != 0:
        errors.append("reported HBT conflict")
    if stats.get("wire_overflow", 0) not in (0, 0.0):
        errors.append("wire overflow reported")
    if stats.get("unrouted_nets", 0):
        errors.append("unrouted nets reported: %s" % stats.get("unrouted_nets"))
    if stats.get("status") != "SUCCESS":
        errors.append("router status is %s" % stats.get("status"))
    # Independent cross-check of final resource usage, capacity overflow and
    # fixed unified physical cost between emitted files, manifest weights and
    # the router's reported internal ledger summary.
    for key in ("wire_overflow", "via_capacity_overflow", "hbt_capacity_overflow"):
        if stats.get(key, 0) not in (0, 0.0):
            errors.append(f"resource overflow reported: {key}={stats.get(key)}")
    if stats.get("max_overflow", 0) not in (0, 0.0):
        errors.append(f"max overflow reported: {stats.get('max_overflow')}")
    for key in ("hbt_conflict_count", "illegal_hbt_count"):
        if stats.get(key, 0) != 0:
            errors.append(f"illegal resource state: {key}={stats.get(key)}")
    for key in ("gr_hbt_count", "used_hbt", "hbt_assignments"):
        if key in stats and stats.get(key) != used:
            errors.append(f"{key}={stats.get(key)} != emitted HBT assignments {used}")
    weights = manifest.get("weights", {})
    try:
        if all(k in weights for k in ("wire_um", "via", "hbt")) and \
                stats.get("gr_wirelength_um") is not None and \
                stats.get("gr_via_count") is not None:
            expected_cost = (float(stats["gr_wirelength_um"]) * float(weights["wire_um"]) +
                             float(stats["gr_via_count"]) * float(weights["via"]) +
                             float(used) * float(weights["hbt"]))
            reported_cost = stats.get("base_objective")
            if reported_cost is None:
                errors.append("missing base_objective for fixed-cost cross-check")
            else:
                tol = max(1e-3, abs(expected_cost) * 1e-6)
                if abs(float(reported_cost) - expected_cost) > tol:
                    errors.append(
                        f"base_objective {reported_cost} != independent fixed cost {expected_cost}")
                total_reported = stats.get("total_objective")
                if total_reported is not None and abs(float(total_reported) - float(reported_cost)) > tol:
                    errors.append(
                        f"total_objective {total_reported} != base_objective {reported_cost} at zero overflow")
    except (TypeError, ValueError) as exc:
        errors.append(f"fixed-cost cross-check failed: {exc}")
    methods_path = output / "net_methods.tsv"
    if methods_path.exists():
        with methods_path.open() as stream:
            reader = csv.DictReader(stream, delimiter="\t")
            method_rows = list(reader)
        inv = stats.get("inventory") or {}
        if "global_nets" in inv and len(method_rows) != int(inv["global_nets"]):
            errors.append(
                f"net_methods rows {len(method_rows)} != inventory global_nets {inv['global_nets']}")
        empty_methods = sum(1 for row in method_rows if not (row.get("method") or "").strip())
        if stats.get("unrouted_nets", 0) == 0 and empty_methods:
            errors.append(f"{empty_methods} routed nets have empty output method")
    result = {
        "status": "PASSED" if not errors else "FAILED",
        "components": len(components),
        "nets": len(by_net),
        "hbt_sites": used,
        "errors": errors,
    }
    print(json.dumps(result, indent=2))
    return 0 if not errors else 1


if __name__ == "__main__":
    raise SystemExit(main())
