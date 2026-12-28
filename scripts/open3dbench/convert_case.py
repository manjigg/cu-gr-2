#!/usr/bin/env python3
"""Convert a two-die routed DEF pair (7-metal H3D format) into a merged OpenROAD-3D DEF.

Key steps:
- keep top/bottom local nets separate, prefix/rename them to simple unique names;
- replace each HBT landing pin pair by a virtual HBT buffer cell from the Open3DBench LoL
  convention (HBT_BOTIN/HBT_TOPIN);
- orient HBT cells along signal flow from a spanning tree of the HBT connectivity graph
  (avoids combinational loops from redundant multi-HBT nets);
- reconstruct primary input ports from the undriven global nets (H3D DEFs contain only HBT
  virtual pins, not original I/O pins);
- rename top metal l -> platform metal (7+l) and top vias viaK_X -> u_viaK_X.
"""
import argparse, collections, json, re
from pathlib import Path

def parse_lef_pins(path):
    s=open(path).read()
    dirs={}
    for m in re.finditer(r'^MACRO (\S+)\s*(.*?)^END \1\s*$', s, re.M|re.S):
        name=m.group(1); body=m.group(2)
        pm={}
        for p in re.finditer(r'^\s*PIN (\S+)\s*(.*?)^\s*END \1\s*$', body, re.M|re.S):
            d=re.search(r'DIRECTION\s+(\S+)',p.group(2))
            pm[p.group(1)]=d.group(1) if d else 'UNKNOWN'
        dirs[name]=pm
    return dirs

def section(s, name):
    m=re.search(r'^'+name+r' (\d+) ;\s*(.*?)^END '+name+r'\b', s, re.M|re.S)
    if not m: raise ValueError('missing section '+name)
    return int(m.group(1)), m.group(2)

def parse_def(path):
    s=open(path).read()
    ncomp,cbody=section(s,'COMPONENTS')
    comps=collections.OrderedDict()
    for m in re.finditer(r'^\s*-\s+(\S+)\s+(\S+)\s*(.*?);', cbody, re.M|re.S):
        name=m.group(1); master=m.group(2); body=m.group(3)
        pl=re.search(r'\+\s*(PLACED|FIXED)\s*\(\s*(-?\d+)\s+(-?\d+)\s*\)\s+(\S+)', body)
        if not pl:
            raise ValueError(f'missing placement for {name} in {path}')
        comps[name]=(master,(pl.group(1),int(pl.group(2)),int(pl.group(3)),pl.group(4)))
    if len(comps)!=ncomp: raise ValueError(f'component count mismatch {path}: {len(comps)}!={ncomp}')
    npin,pbody=section(s,'PINS')
    pins=collections.OrderedDict()
    for m in re.finditer(r'^\s*-\s+(\S+)\s+\+\s+NET\s+(\S+)\s*(.*?);', pbody, re.M|re.S):
        name=m.group(1); net=m.group(2); body=m.group(3)
        xy=re.search(r'\+\s*(?:FIXED|PLACED)\s*\(\s*(-?\d+)\s+(-?\d+)\s*\)', body)
        lay=re.search(r'LAYER\s+(\S+)', body)
        if not xy or not lay: raise ValueError(f'bad pin {name} in {path}')
        rect=re.search(r'LAYER\s+\S+\s+\(\s*(-?\d+)\s+(-?\d+)\s*\)\s+\(\s*(-?\d+)\s+(-?\d+)\s*\)', body)
        direction=re.search(r'DIRECTION\s+(\S+)', body)
        mode=re.search(r'\+\s*(FIXED|PLACED)\s*\(\s*-?\d+\s+-?\d+\s*\)\s*(\S+)', body)
        pins[name]={'net':net,'xy':(int(xy.group(1)),int(xy.group(2))),'layer':lay.group(1),
                    'rect':tuple(int(v) for v in rect.groups()) if rect else None,
                    'direction':direction.group(1) if direction else 'INOUT',
                    'mode':mode.group(1) if mode else 'PLACED',
                    'orient':mode.group(2) if mode else 'N'}
    if len(pins)!=npin: raise ValueError(f'pin count mismatch {path}: {len(pins)}!={npin}')
    nnet,nbody=section(s,'NETS')
    nets=collections.OrderedDict()
    for m in re.finditer(r'^\s*-\s+(\S+)(.*?);', nbody, re.M|re.S):
        name=m.group(1); body=m.group(2)
        # terminals: only the part before the first '+'
        termp=body.split('+',1)[0]
        terms=re.findall(r'\(\s*(\S+)\s+(\S+)\s*\)', termp)
        # routing clause
        rm=re.search(r'(?:^|\+)\s*(ROUTED\b.*)$', body, re.S)
        route=rm.group(1) if rm else ''
        if route:
            route=re.sub(r'\s+',' ',route).strip()
        nets[name]={'terms':terms,'route':route,'raw':body}
    if len(nets)!=nnet: raise ValueError(f'net count mismatch {path}: {len(nets)}!={nnet}')
    die=re.search(r'^DIEAREA\s+\(\s*(-?\d+)\s+(-?\d+)\s*\)\s+\(\s*(-?\d+)\s+(-?\d+)\s*\)\s*;', s, re.M)
    rows=re.findall(r'^ROW\s+.*?;', s, re.M)
    return {'comps':comps,'pins':pins,'nets':nets,'die':die.groups() if die else None,'rows':rows}

def sanitize(name):
    s=re.sub(r'[^A-Za-z0-9_]','_',name)
    if not s or not (s[0].isalpha() or s[0]=='_'): s='p_'+s
    return s

def main():
    ap=argparse.ArgumentParser()
    ap.add_argument('--top-def',required=True,type=Path)
    ap.add_argument('--bottom-def',required=True,type=Path)
    ap.add_argument('--lef',required=True,type=Path)
    ap.add_argument('--design',default='aes_cipher_top')
    ap.add_argument('--components-jsonl',type=Path,default=None,
                    help='Our H_r6 components.jsonl (for original local net names)')
    ap.add_argument('--out-def',required=True,type=Path)
    ap.add_argument('--mapping-json',required=True,type=Path)
    ns=ap.parse_args()
    lef_dirs=parse_lef_pins(ns.lef)
    T=parse_def(ns.top_def); B=parse_def(ns.bottom_def)
    if T['die']!=B['die']: raise ValueError('die area mismatch')
    # validate masters and pins
    for side,D in [('top',T),('bottom',B)]:
        for inst,(master,pl) in D['comps'].items():
            if master not in lef_dirs: raise ValueError(f'{side} unknown master {master}')
        for n,nd in D['nets'].items():
            for a,b in nd['terms']:
                if a=='PIN':
                    if b not in D['pins']: raise ValueError(f'{side} net {n} unknown PIN {b}')
                else:
                    if a not in D['comps']: raise ValueError(f'{side} net {n} unknown inst {a}')
                    master=D['comps'][a][0]
                    if b not in lef_dirs[master]:
                        raise ValueError(f'{side} unknown pin {a}.{b} master {master}')
    # original local names for our side
    our_local_names={}
    landing_pin_names=set()
    if ns.components_jsonl:
        for line in ns.components_jsonl.read_text().splitlines():
            c=json.loads(line)
            our_local_names.setdefault((c['die'],c['name']),c['local_net'])
            for h in c.get('landings',[]):
                landing_pin_names.add(h['name'])
        # net_id -> local names
        our_netid_names=collections.defaultdict(set)
        for line in ns.components_jsonl.read_text().splitlines():
            c=json.loads(line)
            our_netid_names[c['net_id']].add(c['local_net'])
    else:
        # Preserve legacy behavior (all input PINS were virtual HBT landings).
        landing_pin_names = set(T['pins']) | set(B['pins'])
    # Real primary PINS preserved from converted Place-LoL DEFs (if any).
    real_pins_by_net={'T':{}, 'B':{}}
    for side,D in [('T',T),('B',B)]:
        for pname,pin in D['pins'].items():
            if pname in landing_pin_names:
                continue
            if pin['net'] not in D['nets']:
                raise ValueError(f'{side} real PIN {pname} declares unknown net {pin["net"]}')
            real_pins_by_net[side].setdefault(pin['net'],[]).append((pname,pin))
    def orig_name(side, net):
        if ns.components_jsonl:
            m=re.match(r'^NC3D_(\d+)_\d+$', net)
            if m:
                names=our_netid_names.get(int(m.group(1)),{net})
                # prefer non-$ name
                return sorted(names, key=lambda x:(('$' in x), x))[0]
        return net
    # map local net -> simple name
    bnet_map={n:f'bn{i}' for i,n in enumerate(B['nets'])}
    tnet_map={n:f'tn{i}' for i,n in enumerate(T['nets'])}
    # map instances
    binst_map={n:f'b{i}' for i,n in enumerate(B['comps'])}
    tinst_map={n:f't{i}' for i,n in enumerate(T['comps'])}
    # driver/load per local net
    def roles(D):
        res={}
        for n,nd in D['nets'].items():
            drv=[]; loads=[]
            for a,b in nd['terms']:
                if a=='PIN': continue
                master=D['comps'][a][0]
                d=lef_dirs[master].get(b,'UNKNOWN')
                if d=='OUTPUT': drv.append((a,b))
                elif d=='INPUT': loads.append((a,b))
                else: loads.append((a,b))
            res[n]=(drv,loads)
        return res
    RT=roles(T); RB=roles(B)
    # HBT sites: matched pin names top/bottom
    common_pins=[p for p in T['pins'] if p in B['pins']]
    for p in common_pins:
        if T['pins'][p]['xy']!=B['pins'][p]['xy']:
            raise ValueError('HBT pin coordinate mismatch '+p)
    # union-find local net vertices
    par={}
    def find(x):
        par.setdefault(x,x)
        while par[x]!=x:
            par[x]=par[par[x]]; x=par[x]
        return x
    def union(a,b):
        ra,rb=find(a),find(b)
        if ra!=rb: par[ra]=rb
    for n in T['nets']: find(('T',n))
    for n in B['nets']: find(('B',n))
    # edges: site -> top/bottom local vertices, xy
    edges=[]
    for p in common_pins:
        tv=('T',T['pins'][p]['net']); bv=('B',B['pins'][p]['net'])
        edges.append({'pin':p,'top':tv,'bottom':bv,'xy':T['pins'][p]['xy'],
                      'layer_top':T['pins'][p]['layer'],'layer_bottom':B['pins'][p]['layer']})
        union(tv,bv)
    groups=collections.defaultdict(set)
    for v in par: groups[find(v)].add(v)
    group_edges=collections.defaultdict(list)
    for e in edges:
        group_edges[find(e['top'])].append(e)
    # primary ports: global net with no driver in any local net
    groups_info=[]; ports=[]; hbt_list=[]; dropped=[]
    # known H3D primary input names
    known_inputs={'clk','rst','ld','key_3_','key_11_','key_27_'}
    for root,verts in groups.items():
        # find driver local vertex
        drv_verts=[]; load_verts=[]
        for v in verts:
            side,n=v
            drv,loads=(RT if side=='T' else RB)[n]
            if drv: drv_verts.append(v)
            if loads: load_verts.append(v)
        # Choose port: preserve real DEF PINS (name/direction/geometry) when
        # the routed DEF carries primary ports; otherwise keep the historical
        # reconstruction from undriven global nets.
        port=None
        group_real_pins=[]
        for vside,vnet in sorted(verts):
            for pname,pin in real_pins_by_net[vside].get(vnet,[]):
                group_real_pins.append((vside,vnet,pname,pin))
        if group_real_pins:
            primary_side,primary_net,primary_name,primary_pin=group_real_pins[0]
            port={'name':primary_name,'vertex':(primary_side,primary_net),
                  'orig_name':primary_name,'dir':primary_pin['direction'],
                  'source':'def_pin',
                  'pins':[{'name':pname,'layer':pin['layer'],'xy':pin['xy'],
                           'rect':pin['rect'],'mode':pin['mode'],
                           'orient':pin['orient'],'direction':pin['direction']}
                          for _,_,pname,pin in group_real_pins]}
            ports.append(port)
        elif not drv_verts:
            # candidate original names among verts
            cands=[]
            for side,n in verts:
                on=orig_name('top' if side=='T' else 'bottom', n)
                cands.append((side,n,on))
            # pick known name if any
            pref=None
            for side,n,on in cands:
                if on in known_inputs:
                    pref=(side,n,on); break
            if pref is None:
                # prefer name without '$'
                for side,n,on in cands:
                    if '$' not in on:
                        pref=(side,n,on); break
            if pref is None: pref=cands[0]
            pside,pnet,oname=pref
            port={'name':sanitize(oname),'vertex':(pside,pnet),'orig_name':oname,'dir':'INPUT'}
            ports.append(port)
        # root vertex for HBT orientation
        if drv_verts:
            rootv=drv_verts[0]
        elif port is not None:
            rootv=port['vertex']
        else:
            rootv=sorted(verts)[0]
        es=group_edges.get(root,[])
        # BFS spanning tree
        adj=collections.defaultdict(list)
        for idx,e in enumerate(es):
            if e['top']==e['bottom']:
                dropped.append(e); continue
            adj[e['top']].append((idx,e['bottom']))
            adj[e['bottom']].append((idx,e['top']))
        visited={rootv}; queue=collections.deque([rootv]); tree_edges=[]
        while queue:
            u=queue.popleft()
            for idx,v in adj[u]:
                if v not in visited:
                    visited.add(v); queue.append(v)
                    tree_edges.append((idx,u,v))
        used_idx={idx for idx,_,_ in tree_edges}
        for idx,e in enumerate(es):
            if idx not in used_idx and e['top']!=e['bottom']:
                dropped.append(e)
        # all vertices reachable? check
        if visited!=verts:
            raise ValueError(f'disconnected HBT component {root}: visited {len(visited)} of {len(verts)}')
        # orient each tree edge from parent u to child v
        for idx,u,v in tree_edges:
            e=es[idx]
            # input side = u side (T or B)
            if u[0]=='B':
                hbt_type='HBT_BOTIN'  # BOT input (bottom) -> TOP output (top)
            else:
                hbt_type='HBT_TOPIN'  # TOP input (top) -> BOT output (bottom)
            hbt_list.append({'site':e['pin'],'top':e['top'][1],'bottom':e['bottom'][1],
                             'xy':e['xy'],'type':hbt_type})
        groups_info.append({'root':list(root),'n_verts':len(verts),'n_edges':len(es),
                            'n_tree':len(tree_edges),'port':port['name'] if port else None})
    # assign HBT instances
    for i,h in enumerate(hbt_list):
        h['inst']=f'hbt{i}'
    # record dropped HBT pins
    dropped_pins={e['pin'] for e in dropped}
    # which HBT pins remain
    kept_pins={h['site'] for h in hbt_list}
    # all common pins must be either kept or dropped
    if kept_pins|dropped_pins != set(common_pins):
        raise ValueError('HBT pin accounting mismatch')
    # mapping from top/bottom local net to hbt terminal list
    top_hbt_terms=collections.defaultdict(list); bottom_hbt_terms=collections.defaultdict(list)
    for h in hbt_list:
        top_hbt_terms[h['top']].append((h['inst'],'TOP'))
        bottom_hbt_terms[h['bottom']].append((h['inst'],'BOT'))
    # find route point for port host local net
    def first_route_point(side, net):
        D=T if side=='T' else B
        route=D['nets'][net]['route']
        m=re.search(r'\b(metal\d+)\s+\(\s*(-?\d+)\s+(-?\d+)\s*\)', route)
        if not m:
            return None
        lay=m.group(1)
        if side=='T':
            mm=re.fullmatch(r'metal(\d+)',lay)
            lay=f'metal{7+int(mm.group(1))}'
        return lay,int(m.group(2)),int(m.group(3))
    # Name the host local net of each primary port exactly like the port so that
    # OpenROAD's write_verilog keeps the top-level port connected to the net.
    port_names={q['name'] for q in ports}
    if len(port_names)!=len(ports):
        raise ValueError('Duplicate primary port name')
    for p in ports:
        side,net=p['vertex']
        if side=='T':
            if tnet_map[net] in port_names and tnet_map[net]!=p['name']:
                raise ValueError('port net name collision')
            tnet_map[net]=p['name']
        else:
            if bnet_map[net] in port_names and bnet_map[net]!=p['name']:
                raise ValueError('port net name collision')
            bnet_map[net]=p['name']
    # PINS entries
    pin_entries=[]
    for p in ports:
        side,net=p['vertex']
        mapped_net=p['name']
        if p.get('source')=='def_pin':
            # Real primary DEF PINS: preserve name, direction, layer, shape and
            # placement from the routed bottom/top DEF.
            for q in p['pins']:
                r0,r1,r2,r3=q['rect'] if q['rect'] is not None else (-400,-400,400,400)
                x,y=q['xy']
                pin_entries.append(
                    f'- {q["name"]} + NET {mapped_net} + DIRECTION {q["direction"]} + USE SIGNAL '
                    f'+ LAYER {q["layer"]} ( {r0} {r1} ) ( {r2} {r3} ) '
                    f'+ {q["mode"]} ( {x} {y} ) {q["orient"]} ;')
            q=p['pins'][0]
            x,y=q['xy']
            p['net']=mapped_net; p['layer']=q['layer']; p['xy']=(x,y)
            continue
        rp=first_route_point(side,net)
        if rp is None:
            raise ValueError(f'no route point for port net {side}:{net}')
        lay,x,y=rp
        p['net']=mapped_net; p['layer']=lay; p['xy']=(x,y)
        pin_entries.append(f'- {p["name"]} + NET {mapped_net} + DIRECTION INPUT + USE SIGNAL + LAYER {lay} ( -400 -400 ) ( 400 400 ) + FIXED ( {x} {y} ) N ;')
    # transform route text
    def transform_route(side, route):
        if not route: return ''
        if side=='B':
            return route
        r=re.sub(r'\bmetal([1-7])\b', lambda m: f'metal{7+int(m.group(1))}', route)
        r=re.sub(r'\bvia(\d+_\d+)\b', lambda m: 'u_via'+m.group(1), r)
        return r
    # build merged DEF
    out=[]
    out.append('VERSION 5.8 ;\nDIVIDERCHAR "/" ;\nBUSBITCHARS "[]" ;\n')
    out.append(f'DESIGN {ns.design} ;\n')
    out.append('UNITS DISTANCE MICRONS 2000 ;\n')
    out.append(f'DIEAREA ( {T["die"][0]} {T["die"][1]} ) ( {T["die"][2]} {T["die"][3]} ) ;\n')
    for row in T['rows']:
        if not row.endswith('\n'): row+='\n'
        out.append(row+'\n')
    # components
    comp_lines=[]
    for orig,(master,(mode,x,y,orient)) in B['comps'].items():
        comp_lines.append(f'- {binst_map[orig]} {master}_bottom + FIXED ( {x} {y} ) {orient} ;\n')
    for orig,(master,(mode,x,y,orient)) in T['comps'].items():
        comp_lines.append(f'- {tinst_map[orig]} {master}_upper + FIXED ( {x} {y} ) {orient} ;\n')
    for h in hbt_list:
        x,y=h['xy']
        comp_lines.append(f'- {h["inst"]} {h["type"]} + FIXED ( {x-400} {y-400} ) N ;\n')
    out.append(f'COMPONENTS {len(comp_lines)} ;\n')
    out.extend(comp_lines)
    out.append('END COMPONENTS\n\n')
    # pins
    out.append(f'PINS {len(pin_entries)} ;\n')
    for line in pin_entries:
        out.append(line+'\n')
    out.append('END PINS\n\n')
    # nets
    net_lines=[]
    def emit_net(side, orig, mapped):
        D=T if side=='T' else B
        nd=D['nets'][orig]
        terms=[]
        inst_map=tinst_map if side=='T' else binst_map
        for a,b in nd['terms']:
            if a=='PIN':
                if b in landing_pin_names:
                    continue  # HBT landing pin replaced by virtual HBT cell
                terms.append(('PIN',b))  # real primary port preserved
                continue
            terms.append((inst_map[a],b))
        if side=='T':
            terms += top_hbt_terms.get(orig,[])
        else:
            terms += bottom_hbt_terms.get(orig,[])
        tstr=' '.join(f'( {a} {b} )' for a,b in terms)
        route=transform_route(side, nd['route'])
        if route:
            return f'- {mapped} {tstr} + USE SIGNAL + {route} ;\n'
        else:
            return f'- {mapped} {tstr} + USE SIGNAL ;\n'
    for orig in B['nets']:
        net_lines.append(emit_net('B',orig,bnet_map[orig]))
    for orig in T['nets']:
        net_lines.append(emit_net('T',orig,tnet_map[orig]))
    out.append(f'NETS {len(net_lines)} ;\n')
    out.extend(net_lines)
    out.append('END NETS\n\nEND DESIGN\n')
    ns.out_def.parent.mkdir(parents=True,exist_ok=True)
    ns.out_def.write_text(''.join(out))
    mapping={
        'top_def':str(ns.top_def),'bottom_def':str(ns.bottom_def),'lef':str(ns.lef),
        'design':ns.design,
        'n_components_bottom':len(B['comps']),'n_components_top':len(T['comps']),
        'n_hbt_kept':len(hbt_list),'n_hbt_dropped_redundant':len(dropped),
        'hbt_cells':hbt_list,
        'hbt_dropped':[{'pin':e['pin'],'top':e['top'][1],'bottom':e['bottom'][1],'xy':e['xy']} for e in dropped],
        'ports':ports,
        'inst_bottom':binst_map,'inst_top':tinst_map,
        'net_bottom':bnet_map,'net_top':tnet_map,
        'group_info':groups_info,
    }
    ns.mapping_json.parent.mkdir(parents=True,exist_ok=True)
    ns.mapping_json.write_text(json.dumps(mapping,indent=2)+'\n')
    print(json.dumps({'out_def':str(ns.out_def),'components':len(comp_lines),'pins':len(pin_entries),
                      'nets':len(net_lines),'hbt_kept':len(hbt_list),'hbt_dropped':len(dropped),
                      'ports':[(p['name'],p['net']) for p in ports]},indent=2))

if __name__=='__main__':
    main()
