#!/usr/bin/env python3
"""Translate classic Nangate45 cell/pin names (WithoutMacro LEF) to the
geometrically identical Open3DBench Nangate45 cell/pin names (WithMacro LEF).

The two Nangate45 LEFs are the same physical library with renamed pins/cells:
- 54 overlapping cell names have identical sizes and identical pini RECT sets;
- 9 more classic cells match new cells after pin renaming (CLKBUF_X4->CLKBUF_X3,
  FILL_X*->FILLCELL_X*, TIEH/TIEL->LOGIC1/LOGIC0);
- 4 classic sequential cells (DFFRNQ_X1, DFFSNQ_X1, SDFFRNQ_X1, SDFFSNQ_X1)
  match DFFR_X1, DFFS_X1, SDFFR_X1, SDFFS_X1 exactly on all classic pins, while
  the new cell has an extra unused QN pin.
No timing/power model is invented; the mapped new cells are then read with the
standard Open3DBench Nangate45 Liberty.
"""
import argparse
import json
import re
from pathlib import Path


def parse_lef(path):
    s = Path(path).read_text()
    out = {}
    for m in re.finditer(r'^MACRO\s+(\S+)\s*(.*?)^END\s+\1\b', s, re.M | re.S):
        name = m.group(1)
        body = m.group(2)
        sz = re.search(r'SIZE\s+([\d.]+)\s+BY\s+([\d.]+)', body)
        pins = {}
        for p in re.finditer(r'^\s*PIN\s+(\S+)\s*(.*?)^\s*END\s+\1\b', body, re.M | re.S):
            rects = tuple(sorted(tuple(map(float, r)) for r in
                                 re.findall(r'RECT\s+([-\d.]+)\s+([-\d.]+)\s+([-\d.]+)\s+([-\d.]+)',
                                            p.group(2))))
            pins[p.group(1)] = rects
        out[name] = {'size': tuple(map(float, sz.groups())) if sz else None,
                     'pins': pins}
    return out


MANUAL_SEQ = {
    'DFFRNQ_X1': 'DFFR_X1',
    'DFFSNQ_X1': 'DFFS_X1',
    'SDFFRNQ_X1': 'SDFFR_X1',
    'SDFFSNQ_X1': 'SDFFS_X1',
}


def build_mapping(old_lef, new_lef):
    old = parse_lef(old_lef)
    new = parse_lef(new_lef)
    # index new cells by full geometry (size + multiset of all pin rect-sets)
    sig_new = {}
    for c, d in new.items():
        sig = (d['size'], tuple(sorted(d['pins'].values())))
        sig_new.setdefault(sig, []).append(c)
    cell_map = {}
    pin_map = {}
    notes = {}
    for c, d in old.items():
        # signal pins only for matching when power rails are identical anyway
        sig = (d['size'], tuple(sorted(d['pins'].values())))
        cands = sig_new.get(sig, [])
        if len(cands) == 1:
            nc = cands[0]
            notes[c] = 'exact_geometry' + ('' if nc == c else f'_renamed_to_{nc}')
        elif c in MANUAL_SEQ:
            nc = MANUAL_SEQ[c]
            nd = new[nc]
            # every old pin's rect set must match a unique new pin's rect set
            rev = {}
            for np, rect in nd['pins'].items():
                rev.setdefault(rect, []).append(np)
            for op, rect in d['pins'].items():
                if rect not in rev:
                    raise ValueError(f'manual mapping {c}->{nc}: old pin {op} '
                                     f'has no identical rect set in new cell')
            notes[c] = f'manual_seq_superset_pin_mapping_to_{nc}'
        else:
            # fill/tie/antenna ambiguity: pick explicitly if geometrically valid
            special = {
                'FILL_X1': 'FILLCELL_X1', 'FILL_X16': 'FILLCELL_X16',
                'FILL_X2': 'FILLCELL_X2', 'FILL_X4': 'FILLCELL_X4',
                'FILL_X8': 'FILLCELL_X8', 'TIEH': 'LOGIC1_X1',
                'TIEL': 'LOGIC0_X1', 'CLKBUF_X4': 'CLKBUF_X3',
                'ANTENNA': 'FILLCELL_X1',
            }
            if c in special and special[c] in new:
                nc = special[c]
                notes[c] = f'special_geometry_match_to_{nc}'
            else:
                raise ValueError(f'No unique new cell for classic cell {c}; candidates={cands}')
        nd = new[nc]
        if d['size'] != nd['size']:
            raise ValueError(f'size mismatch {c}->{nc}: {d["size"]} vs {nd["size"]}')
        # map every old pin to a new pin by identical RECT set; fails if ambiguous
        rev = {}
        for np, rect in nd['pins'].items():
            rev.setdefault(rect, []).append(np)
        pm = {}
        for op, rect in d['pins'].items():
            if op in ('VDD', 'VSS'):
                pm[op] = op
                continue
            targets = rev.get(rect, [])
            if len(targets) != 1:
                # manual sequence cells: pin identity same names except CLK->CK
                if c in MANUAL_SEQ:
                    target = 'CK' if op == 'CLK' else op
                    if target in nd['pins'] and nd['pins'][target] == rect:
                        targets = [target]
                elif op == 'VDD' or op == 'VSS':
                    targets = [op]
            if len(targets) != 1:
                raise ValueError(f'pin map {c}->{nc} pin {op}: candidates={targets}')
            pm[op] = targets[0]
        cell_map[c] = nc
        pin_map[c] = pm
    return {'old_lef': str(old_lef), 'new_lef': str(new_lef),
            'cell_map': cell_map, 'pin_map': pin_map, 'notes': notes}


def transform_merged_def(in_def, out_def, mapping):
    s = Path(in_def).read_text()
    cell_map = mapping['cell_map']
    pin_map = mapping['pin_map']
    # components
    cm = re.search(r'^COMPONENTS (\d+) ;\s*(.*?)^END COMPONENTS', s, re.M | re.S)
    if not cm:
        raise ValueError('missing COMPONENTS in ' + str(in_def))
    comp_lines = []
    inst_master = {}
    for line in cm.group(2).splitlines():
        m = re.match(r'^(\s*-\s+)(\S+)(\s+)(\S+)(.*)$', line)
        if not m:
            comp_lines.append(line)
            continue
        inst, master = m.group(2), m.group(4)
        suffix = ''
        base = master
        for suf in ('_bottom', '_upper'):
            if base.endswith(suf):
                suffix = suf
                base = base[:-len(suf)]
                break
        if base.startswith('HBT_'):
            newmaster = master
        elif base in cell_map:
            newmaster = cell_map[base] + suffix
        else:
            raise ValueError(f'Unknown classic master {master} for instance {inst}')
        inst_master[inst] = (base, newmaster)
        comp_lines.append(m.group(1) + inst + m.group(3) + newmaster + m.group(5))
    # nets: rename (inst pin) terminals for non-HBT mapped cells
    nm = re.search(r'^NETS (\d+) ;\s*(.*?)^END NETS', s, re.M | re.S)
    if not nm:
        raise ValueError('missing NETS in ' + str(in_def))
    nets_body = nm.group(2)
    renamed_terms = 0
    def repl_term(m):
        nonlocal renamed_terms
        inst, pin = m.group(1), m.group(2)
        if inst not in inst_master:
            return m.group(0)
        base, _ = inst_master[inst]
        if base.startswith('HBT_'):
            return m.group(0)
        pm = pin_map[base]
        if pin not in pm:
            raise ValueError(f'pin remap missing: {inst} ({base}) pin {pin}')
        np = pm[pin]
        if np != pin:
            renamed_terms += 1
        return f'( {inst} {np} )'
    nets_body2 = re.sub(r'\(\s*(\S+)\s+(\S+)\s*\)', repl_term, nets_body)
    out = (s[:cm.start(2)] + '\n'.join(comp_lines) + '\n' +
           s[cm.end(2):nm.start(2)] + nets_body2 + s[nm.end(2):])
    Path(out_def).parent.mkdir(parents=True, exist_ok=True)
    Path(out_def).write_text(out)
    # integrity counts
    comp_count = len([l for l in comp_lines if l.strip().startswith('-')])
    return {'components': comp_count, 'renamed_terminals': renamed_terms}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--old-lef', required=True, type=Path)
    ap.add_argument('--new-lef', required=True, type=Path)
    ap.add_argument('--in-def', type=Path)
    ap.add_argument('--out-def', type=Path)
    ap.add_argument('--mapping-json', required=True, type=Path)
    args = ap.parse_args()
    mapping = build_mapping(args.old_lef, args.new_lef)
    if args.in_def and args.out_def:
        info = transform_merged_def(args.in_def, args.out_def, mapping)
        mapping['transform'] = info
    args.mapping_json.parent.mkdir(parents=True, exist_ok=True)
    args.mapping_json.write_text(json.dumps(mapping, indent=2) + '\n')
    print(json.dumps({'cells': len(mapping['cell_map']), 'rename_cells':
                      {k: v for k, v in mapping['cell_map'].items() if k != v},
                      'transform': mapping.get('transform')}, indent=2))


if __name__ == '__main__':
    main()
