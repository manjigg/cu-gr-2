#!/usr/bin/env python3
"""Build a 7+7-layer (14 routing layer) Nangate45-style 3D LEF/platform for H3D routed DEFs.

The two dies use the same local Nangate45 7-metal stack.  Bottom local metal l is mapped to
platform metal l; top local metal l is mapped to platform metal (7+l).  The HBT bridge is a
virtual zero-delay cell with BOT pin on bottom metal7 and TOP pin on top metal14, matching
Open3DBench LoL's virtual-buffer HBT convention.  HBT resistance/capacitance and cross-die
coupling are not calibrated and are omitted consistently for both routers (proxy model).
"""
import argparse, re, shutil
from pathlib import Path

def blocks(text, start_kw, end_kw):
    """Yield (name, full_block_text) for simple LEF/VIA/Layer blocks."""
    out=[]
    lines=text.splitlines(True)
    i=0
    pat_start=re.compile(start_kw)
    while i < len(lines):
        m=pat_start.match(lines[i])
        if not m: i+=1; continue
        name=m.group(1)
        j=i+1
        end_re=re.compile(r'^END\s+'+re.escape(name)+r'\s*$')
        while j < len(lines) and not end_re.match(lines[j].strip()):
            j+=1
        if j>=len(lines):
            j=len(lines)-1
        out.append((name, ''.join(lines[i:j+1])))
        i=j+1
    return out

def main():
    ap=argparse.ArgumentParser()
    ap.add_argument('--lef', required=True, type=Path, help='H3D 7-metal LEF (WithMacro or WithoutMacro)')
    ap.add_argument('--rules2d', required=True, type=Path, help='Open3DBench 2D nangate45 rcx_patterns.rules')
    ap.add_argument('--out', required=True, type=Path)
    ap.add_argument('--setrc-src', type=Path, default=None)
    ns=ap.parse_args(); args=ns
    out=args.out; out.mkdir(parents=True, exist_ok=True)
    text=args.lef.read_text()

    # Split H3D LEF into tech part and macro part.
    m=re.search(r'^MACRO\s+\S+', text, re.M)
    if not m: raise SystemExit('No MACRO in LEF')
    tech=text[:m.start()]
    macros_text=text[m.start():]
    # Macro blocks.
    macros={}
    for name, block in blocks(macros_text, r'^MACRO\s+(\S+)', None):
        macros[name]=block
    if not macros:
        raise SystemExit('No macro blocks parsed')

    # Tech blocks: layers and vias.
    layers={name:block for name,block in blocks(tech, r'^LAYER\s+(\S+)', None)}
    vias={name:block for name,block in blocks(tech, r'^VIA\s+(\S+)\s+DEFAULT', None)}
    # Preamble: everything before first LAYER.
    first_layer=re.search(r'^LAYER\s+', tech, re.M)
    preamble=tech[:first_layer.start()]
    # SITE block(s) after layers/vias.
    site_m=re.search(r'^SITE\s+\S+', tech, re.M)
    site_block=tech[site_m.start():] if site_m else ''

    # sanity: 7 metals
    for l in range(1,8):
        if f'metal{l}' not in layers: raise SystemExit(f'missing metal{l} in tech LEF')

    # Build tech LEF: bottom layers/vias unchanged, then upper layers/top-local metal l -> metal(7+l).
    # Declaration order: preamble, poly/active, metal1, via1, ..., metal7, then upper
    # cut layers uvia1..6 and metal8..14.  Note: ODB/OpenRCX counts routing layers in LEF order;
    # metal8..14 are in top-local metal1..7 order so rule tables can be duplicated directly.
    def map_upper_layer_token(tok):
        mm=re.fullmatch(r'metal(\d+)', tok)
        if mm:
            k=int(mm.group(1))
            if not (1<=k<=7): raise ValueError('unexpected layer '+tok)
            return f'metal{7+k}'
        mm=re.fullmatch(r'via(\d+)', tok)
        if mm:
            k=int(mm.group(1))
            if not (1<=k<=6): raise ValueError('unexpected cut '+tok)
            return f'uvia{k}'
        return tok
    out_lines=[preamble]
    # Emit layers in physical stack order:
    # bottom: metal1, via1, metal2, ..., via6, metal7
    # upper:  metal8, uvia1, metal9, ..., uvia6, metal14  (top-local metal l -> metal(7+l))
    def emit_layer(name):
        if name not in layers: raise SystemExit('missing layer '+name)
        out_lines.append(layers[name].rstrip()+'\n')
    emit_layer('poly'); emit_layer('active')
    for l in range(1,8):
        emit_layer(f'metal{l}')
        if l <= 6:
            emit_layer(f'via{l}')
    for l in range(1,8):
        blk=layers[f'metal{l}']
        blk=re.sub(r'^LAYER\s+metal'+str(l)+r'\s*$', f'LAYER metal{7+l}', blk, flags=re.M)
        blk=re.sub(r'^END\s+metal'+str(l)+r'\s*$', f'END metal{7+l}', blk, flags=re.M)
        out_lines.append(blk.rstrip()+'\n')
        if l <= 6:
            cut=layers[f'via{l}']
            cut=re.sub(r'^LAYER\s+via'+str(l)+r'\s*$', f'LAYER uvia{l}', cut, flags=re.M)
            cut=re.sub(r'^END\s+via'+str(l)+r'\s*$', f'END uvia{l}', cut, flags=re.M)
            out_lines.append(cut.rstrip()+'\n')
    if 'OVERLAP' in layers:
        out_lines.append(layers['OVERLAP'].rstrip()+'\n')
    # VIA definitions: original bottom vias, then upper copies.
    for name, blk in vias.items():
        new='u_'+name
        b=re.sub(r'^VIA\s+'+re.escape(name)+r'\b', 'VIA '+new, blk, count=1, flags=re.M)
        def repl_layer(mo):
            return mo.group(1)+map_upper_layer_token(mo.group(2))+mo.group(3)
        b=re.sub(r'^(\s*LAYER\s+)(metal\d+|via\d+)(\s*;)', repl_layer, b, flags=re.M)
        b=re.sub(r'^END\s+'+re.escape(name)+r'\s*$', 'END '+new, b, flags=re.M)
        out_lines.append(b.rstrip()+'\n')
    for name, blk in vias.items():
        out_lines.append(blk.rstrip()+'\n')
    out_lines.append(site_block)
    if site_block and not site_block.endswith('\n'): out_lines.append('\n')
    out_lines.append('END LIBRARY\n')
    (out/'tech.lef').write_text(''.join(out_lines))

    # Bottom cell LEF: suffix all macros with _bottom; add HBT bridge cells.
    bottom_parts=['VERSION 5.8 ;\nBUSBITCHARS "[]" ;\nDIVIDERCHAR "/" ;\n\n']
    upper_parts=['VERSION 5.8 ;\nBUSBITCHARS "[]" ;\nDIVIDERCHAR "/" ;\n\n']
    for name, blk in macros.items():
        # bottom
        bb=re.sub(r'^MACRO\s+'+re.escape(name)+r'\s*$', f'MACRO {name}_bottom', blk, count=1, flags=re.M)
        bb=re.sub(r'^END\s+'+re.escape(name)+r'\s*$', f'END {name}_bottom', bb, count=1, flags=re.M)
        bb=re.sub(r'^(\s*FOREIGN\s+)'+re.escape(name)+r'(\s)', r'\1'+name+'_bottom\\2', bb, count=1, flags=re.M)
        bottom_parts.append(bb+'\n')
        # upper
        ub=re.sub(r'^MACRO\s+'+re.escape(name)+r'\s*$', f'MACRO {name}_upper', blk, count=1, flags=re.M)
        ub=re.sub(r'^END\s+'+re.escape(name)+r'\s*$', f'END {name}_upper', ub, count=1, flags=re.M)
        ub=re.sub(r'^(\s*FOREIGN\s+)'+re.escape(name)+r'(\s)', r'\1'+name+'_upper\\2', ub, count=1, flags=re.M)
        # map LAYER metalN inside macro
        def repl_upper_layer(mo):
            k=int(mo.group(2))
            if not (1<=k<=7): raise ValueError('layer in macro out of range '+mo.group(0))
            return mo.group(1)+f'metal{7+k}'+mo.group(3)
        ub=re.sub(r'^(\s*LAYER\s+)metal(\d+)(\s*;)', repl_upper_layer, ub, flags=re.M)
        upper_parts.append(ub+'\n')
    # HBT virtual bridge macros in bottom LEF (same convention as Open3DBench LoL HBT_BOTIN/TOPIN).
    hbt_macros='''
MACRO HBT_BOTIN
  CLASS CORE ;
  ORIGIN 0 0 ;
  FOREIGN HBT_BOTIN 0 0 ;
  SIZE 0.4 BY 0.4 ;
  SYMMETRY X Y ;
  PIN BOT
    DIRECTION INPUT ;
    USE SIGNAL ;
    PORT
      LAYER metal7 ;
        RECT 0 0 0.4 0.4 ;
    END
    MUSTJOIN TOP ;
  END BOT
  PIN TOP
    DIRECTION OUTPUT ;
    USE SIGNAL ;
    PORT
      LAYER metal14 ;
        RECT 0 0 0.4 0.4 ;
    END
  END TOP
END HBT_BOTIN

MACRO HBT_TOPIN
  CLASS CORE ;
  ORIGIN 0 0 ;
  FOREIGN HBT_TOPIN 0 0 ;
  SIZE 0.4 BY 0.4 ;
  SYMMETRY X Y ;
  PIN TOP
    DIRECTION INPUT ;
    USE SIGNAL ;
    PORT
      LAYER metal14 ;
        RECT 0 0 0.4 0.4 ;
    END
    MUSTJOIN BOT ;
  END TOP
  PIN BOT
    DIRECTION OUTPUT ;
    USE SIGNAL ;
    PORT
      LAYER metal7 ;
        RECT 0 0 0.4 0.4 ;
    END
  END BOT
END HBT_TOPIN
'''
    bottom_parts.append(hbt_macros)
    bottom_parts.append('\nEND LIBRARY\n')
    upper_parts.append('\nEND LIBRARY\n')
    (out/'cells_bottom.lef').write_text(''.join(bottom_parts))
    (out/'cells_upper.lef').write_text(''.join(upper_parts))

    # Rules: build a complete 14-routing-layer OpenRCX rules file from the
    # Open3DBench 2D Nangate45 10-layer rcx_patterns.rules.  Bottom layers 1..7 use
    # source layers 1..7; upper layers 8..14 (top-local metal1..7) reuse source
    # layers 1..7 tables.  Cross-die / far-layer combinations without a source
    # analogue reuse the closest same-die table (documented proxy; the two dies are
    # modeled as electrically independent except through the virtual HBT cells).
    src=args.rules2d.read_text().splitlines(True)
    # Parse source blocks: key = (own_layer, tokens tuple after own layer)
    src_blocks={}
    i=0
    cur_key=None; cur_lines=[]
    def flush():
        nonlocal cur_key,cur_lines
        if cur_key is not None:
            # strip trailing blank lines, keep internal lines
            while cur_lines and cur_lines[-1].strip()=='':
                cur_lines.pop()
            src_blocks[cur_key]=''.join(l+('' if l.endswith('\n') else '\n') for l in cur_lines)
        cur_key=None; cur_lines=[]
    for line in src:
        if line.startswith('END DensityModel'):
            flush(); break
        if line.startswith('Metal '):
            flush()
            parts=line.split()
            own=int(parts[1])
            # key tokens after 'Metal <own>': e.g. ('RESOVER',), ('OVER','0'), ('OVER','1','UNDER','3')
            key=(own, tuple(parts[2:]))
            cur_key=key; cur_lines=[line]
        else:
            if cur_key is not None:
                cur_lines.append(line)
    flush()
    def src_body(own, tokens):
        key=(own, tuple(str(x) for x in tokens))
        if key not in src_blocks:
            raise KeyError(f'missing template rule block {key}')
        return src_blocks[key]
    def emit_block(out_lines, own, tokens, template_own, template_tokens):
        body=src_body(template_own, template_tokens)
        # replace first header line with desired header
        lines=body.splitlines(True)
        if lines:
            lines=lines[1:]
        hdr='Metal '+str(own)+' '+' '.join(str(x) for x in tokens)+'\n'
        out_lines.append(hdr+''.join(lines))
    out_rules=[]
    out_rules.append('Extraction Rules for OpenRCX\n\nDIAGMODEL ON\n\nLayerCount 14\nDensityRate 1  0\n\nDensityModel 0\n\n')
    def own_source(i):
        return i if i<=7 else i-7
    def map_up_down_arg(i, j, kind):
        # template argument for own output layer i, referenced layer j
        s=own_source(i)
        if i<=7:
            # bottom layers: exact source table when available
            if kind=='over':
                return j  # j in 0..i-1 <=6; exists
            elif kind=='under':
                return j if j<=10 else 10
            elif kind=='resover':
                return j if j<=i-1 else 0
            elif kind=='diag':
                return j if j<=10 else 10
        else:
            # upper layers: source own s (top-local metal s)
            if kind in ('over','resover'):
                if j==0:
                    return 0
                if 8 <= j <= i-1:
                    return j-7  # same-die upper neighbor (top-local layer)
                # cross-die / bottom reference: use closest available source over layer
                return min(j, s-1) if s>1 else 0
            elif kind in ('under','diag'):
                # j > i; map same-die distance onto source layer s
                jj = s + (j - i)
                if jj > 10: jj = 10
                if jj <= s: jj = s+1
                return jj
        raise ValueError('unexpected')
    for i in range(1,15):
        s=own_source(i)
        # RESOVER top + sub-blocks
        emit_block(out_rules, i, ('RESOVER',), s, ('RESOVER',))
        for j in range(0,i):
            if i<=7:
                t=map_up_down_arg(i,j,'resover')
                # source layer s has RESOVER 0..s-1; if t within range use exact else 0
                if t<0 or t>=s:
                    t=0
                emit_block(out_rules, i, ('RESOVER',str(j)), s, ('RESOVER',str(t)))
            else:
                t=map_up_down_arg(i,j,'resover')
                if t<0 or t>=s:
                    t=0
                emit_block(out_rules, i, ('RESOVER',str(j)), s, ('RESOVER',str(t)))
        # OVER top + sub-blocks
        emit_block(out_rules, i, ('OVER',), s, ('OVER',))
        for j in range(0,i):
            t=map_up_down_arg(i,j,'over')
            if t<0 or t>=s:
                t=0
            emit_block(out_rules, i, ('OVER',str(j)), s, ('OVER',str(t)))
        if i < 14:
            # UNDER top + sub-blocks
            emit_block(out_rules, i, ('UNDER',), s, ('UNDER',))
            for j in range(i+1,15):
                t=map_up_down_arg(i,j,'under')
                if t<=s or t>10:
                    t=min(s+1,10)
                emit_block(out_rules, i, ('UNDER',str(j)), s, ('UNDER',str(t)))
            # DIAGUNDER top + sub-blocks
            emit_block(out_rules, i, ('DIAGUNDER',), s, ('DIAGUNDER',))
            for j in range(i+1,15):
                t=map_up_down_arg(i,j,'diag')
                if t<=s or t>10:
                    t=min(s+1,10)
                emit_block(out_rules, i, ('DIAGUNDER',str(j)), s, ('DIAGUNDER',str(t)))
        if 1 < i < 14:
            # OVERUNDER top + sub-blocks
            if s>=2:
                emit_block(out_rules, i, ('OVERUNDER',), s, ('OVERUNDER',))
            else:
                # source layer1 has no OVERUNDER because it is bottom-most; its width
                # equals source layer2 width (0.07 um), reuse layer2's table layout
                emit_block(out_rules, i, ('OVERUNDER',), 2, ('OVERUNDER',))
            for u in range(1,i):
                for o in range(i+1,15):
                    if i<=7:
                        s_t=s
                        u_t=u
                        o_t=o if o<=10 else 10
                        if o_t<=s_t: o_t=min(s_t+1,10)
                        if u_t>=s_t: u_t=s_t-1
                    else:
                        if s>=2:
                            s_t=s
                            if 8 <= u <= i-1:
                                u_t=u-7
                            else:
                                u_t=min(u,s-1)
                            if u_t<1: u_t=1
                            if u_t>=s_t: u_t=s_t-1
                            o_t=s + (o-i)
                            if o_t<=s_t: o_t=s_t+1
                            if o_t>10: o_t=10
                            if o_t<=s_t: o_t=min(s_t+1,10)
                        else:
                            # output layer8 (top-local metal1): source layer2 template
                            s_t=2; u_t=1
                            o_t=2 + (o-i)
                            if o_t<=2: o_t=3
                            if o_t>10: o_t=10
                    emit_block(out_rules, i, ('OVER',str(u),'UNDER',str(o)), s_t, ('OVER',str(u_t),'UNDER',str(o_t)))
    out_rules.append('\nEND DensityModel 0\n')
    (out/'nangate45_7x2_3d.rules').write_text(''.join(out_rules))
    print(f'platform written to {out}: macros={len(macros)}')

    # setRC for 14 layers (optional convenience)
    if ns.setrc_src and ns.setrc_src.exists():
        lines=[]
        for l in range(1,8):
            lines.append(f'set_layer_rc -layer metal{l} -resistance 1e-3 -capacitance 1e-4\n')
            lines.append(f'set_layer_rc -layer metal{7+l} -resistance 1e-3 -capacitance 1e-4\n')
        (out/'setRC_placeholder.tcl').write_text(''.join(lines))

if __name__=='__main__':
    main()
