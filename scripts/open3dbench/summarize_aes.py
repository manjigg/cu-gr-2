#!/usr/bin/env python3
"""Parse AES pilot outputs under resopen3dbench and write summary.json/summary.md."""
import json, re, hashlib, collections
from pathlib import Path

ROOT=Path(__file__).resolve().parents[2]
OUT=ROOT/'resopen3dbench'
SIDES=[('ours_87s','Our 87 s version (H_r6) detailed routed DEFs'),
       ('author_90s','H3D author detailed routed DEFs')]

def sha(p):
    h=hashlib.sha256()
    with open(p,'rb') as f:
        for b in iter(lambda:f.read(1<<20),b''): h.update(b)
    return h.hexdigest()

def parse_side(name):
    D=OUT/name
    log=(D/'ppa/eval.log').read_text(errors='replace')
    def grab(pat, cast=float, default=None):
        m=re.search(pat,log,re.M)
        return cast(m.group(1)) if m else default
    rcx_seg=grab(r'Final (\d+) rc segments',int)
    wires=grab(r'100% of (\d+) wires extracted',int)
    ext_nets=grab(r'Extract (\d+) nets, (\d+) rsegs, (\d+) caps',int)
    m=re.search(r'Extract (\d+) nets, (\d+) rsegs, (\d+) caps, (\d+) ccs',log)
    rcx=dict(rc_segments=rcx_seg,wires=wires,extracted_nets=int(m.group(1)) if m else None,
             rsegs=int(m.group(2)) if m else None,caps=int(m.group(3)) if m else None,
             ccs=int(m.group(4)) if m else None,
             nets_finished=grab(r'(\d+) nets finished',int))
    timing=dict(tns_ns=grab(r'^tns (-?[\d.eE+-]+)',float),wns_ns=grab(r'^wns (-?[\d.eE+-]+)',float),
                worst_slack_ns=grab(r'^worst slack (-?[\d.eE+-]+)',float))
    mt=re.search(r'^Total\s+([\d.eE+-]+)\s+([\d.eE+-]+)\s+([\d.eE+-]+)\s+([\d.eE+-]+)',log,re.M)
    power=None
    if mt:
        power=dict(internal_w=float(mt.group(1)),switching_w=float(mt.group(2)),
                   leakage_w=float(mt.group(3)),total_w=float(mt.group(4)))
    area=grab(r'Design area ([\d.]+) u\^2',float)
    mp=json.loads((D/'conversion/mapping.json').read_text())
    conv=dict(design=mp['design'],n_components_bottom=mp['n_components_bottom'],
              n_components_top=mp['n_components_top'],n_hbt_kept=mp['n_hbt_kept'],
              n_hbt_dropped_redundant=mp['n_hbt_dropped_redundant'],
              ports=[(p['name'],p['net']) for p in mp['ports']])
    # thermal from converted Celsius layer grid files
    therm={}
    for l,label in [(0,'upper'),(2,'bottom')]:
        p=D/f'thermal/outputs/test_layer{l}.grid.steady'
        vals=[]
        if p.exists():
            for line in p.read_text().splitlines():
                a=line.split()
                if len(a)==2:
                    try: vals.append(float(a[1]))
                    except ValueError: pass
        therm[f'{label}_max_c']=max(vals) if vals else None
        therm[f'{label}_min_c']=min(vals) if vals else None
    # also parse raw steady labels
    steady=D/'thermal/outputs/test.steady'
    sm={}
    if steady.exists():
        mx=collections.defaultdict(lambda:-1e9)
        for line in steady.read_text().splitlines():
            a=line.split()
            if len(a)==2 and a[0].startswith('layer_'):
                try: v=float(a[1])
                except ValueError: continue
                k=a[0].rsplit('_',2)[0]
                mx[k]=max(mx[k],v)
        for k,v in mx.items(): sm[k+'_max_c']=round(v-273.15,2)
    therm['steady_max_c']=sm
    files={}
    for rel in ['source/top.routed.def','source/bottom.routed.def','conversion/mapping.json',
                'conversion/merged.def','platform/tech.lef','platform/cells_bottom.lef',
                'platform/cells_upper.lef','platform/nangate45_7x2_3d.rules',
                'ppa/final.v','ppa/final.spef','ppa/eval.log']:
        p=D/rel
        files[rel]=dict(sha256=sha(p),bytes=p.stat().st_size) if p.exists() else None
    return dict(side=name,rcx=rcx,timing=timing,power=power,design_area_um2=area,
                conversion=conv,thermal=therm,files=files)

res={n:parse_side(n) for n,_ in SIDES}
(OUT/'summary.json').write_text(json.dumps(res,indent=2)+'\n')
lines=['# AES Open3DBench pilot: detailed-routed PPA results','',
       'Two sides are converted and evaluated by the exact same converter, 7+7-layer proxy platform,',
       'OpenRCX rule file (generated from Open3DBench 2D Nangate45 rules), SDC, power-activity and',
       'HotSpot template. Values are model-based (proxy) results for relative comparison only.','',
       '| Metric | ours_87s | author_90s |','|---|---:|---:|']
def row(label,key):
    a=res['ours_87s']; b=res['author_90s']
    va=a['timing'].get(key); vb=b['timing'].get(key)
    lines.append(f'| {label} | {va} | {vb} |')
row('WNS (ns)','wns_ns'); row('TNS (ns)','tns_ns'); row('Worst slack (ns)','worst_slack_ns')
lines.append(f"| Total power (W, report_power) | {res['ours_87s']['power']['total_w']} | {res['author_90s']['power']['total_w']} |")
lines.append(f"| Design area (um^2) | {res['ours_87s']['design_area_um2']} | {res['author_90s']['design_area_um2']} |")
lines.append(f"| Upper die max temperature (C) | {res['ours_87s']['thermal']['upper_max_c']:.2f} | {res['author_90s']['thermal']['upper_max_c']:.2f} |")
lines.append(f"| Bottom die max temperature (C) | {res['ours_87s']['thermal']['bottom_max_c']:.2f} | {res['author_90s']['thermal']['bottom_max_c']:.2f} |")
lines.append(f"| Merged HBT cells kept / dropped redundant | {res['ours_87s']['conversion']['n_hbt_kept']} / {res['ours_87s']['conversion']['n_hbt_dropped_redundant']} | {res['author_90s']['conversion']['n_hbt_kept']} / {res['author_90s']['conversion']['n_hbt_dropped_redundant']} |")
lines.append(f"| RC segments / extracted nets | {res['ours_87s']['rcx']['rc_segments']} / {res['ours_87s']['rcx']['extracted_nets']} | {res['author_90s']['rcx']['rc_segments']} / {res['author_90s']['rcx']['extracted_nets']} |")
lines += ['','## Important assumptions and caveats','',
 '- H3D DEFs contain only HBT virtual pins, not original design I/O pins. For both sides, the 6 undriven global nets were reconstructed as primary inputs: `clk`, `rst`, `ld`, `key_3_`, `key_11_`, `key_27_`. There are no primary outputs; WNS/TNS cover internal register-to-register and input-to-register paths only.',
 '- HBT bridges are modeled as Open3DBench LoL virtual zero-delay buffer cells (`HBT_BOTIN`/`HBT_TOPIN`); HBT RC and die-to-die coupling are not calibrated and are omitted identically for both sides (proxy model).',
 '- Top-local metal l is mapped to platform metal (7+l); bottom local metal l stays metal l. OpenRCX rule tables for layers 8..14 reuse the corresponding Nangate45 2D rule tables; missing far-layer combinations reuse nearest same-die tables. This is not a calibrated 3D extraction deck.',
 '- Open3DBench shipped upper Liberty lacks the INV_X*_upper cells; complete bottom/upper Liberties were generated from the base Nangate45 Liberty plus Open3DBench HBT cells for both sides identically.',
 '- Author HBT connectivity has 526 physical bridge pins but only 514 spanning-tree edges; 12 redundant parallel/cyclic bridges were dropped from the merged timing DEF (wire stubs remain). Our layout has 406 HBTs, all tree edges.',
 '- Power/HotSpot follow Open3DBench scripts: input activity 0.1 (reset activity line warns because port is named rst), grid_size=10, Open3DBench 3D thermal template (`examples/thermal`) and its floorplan/grid scripts. Values are relative model outputs, not signoff.',
 '- OpenROAD-3D container image: shiyunqi/open3dbench:eval; detailed routed DEFs are the inputs from our H_r6 and the H3D author detailed-routing outputs.']
(OUT/'summary.md').write_text('\n'.join(lines)+'\n')
print('\n'.join(lines))
