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
    for net, comps in by_net.items():
        local = {c["local_net"] for c in comps if c["local_net"]}
        if len(local) <= 1 and net not in covered_cross and net in hbt_nets:
            errors.append(f"single-die net {net} uses HBT")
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
