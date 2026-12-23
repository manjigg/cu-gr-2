#!/usr/bin/env python3
"""Create complete bottom/upper Nangate45 Liberty files from the base Nangate Liberty.

Open3DBench's shipped upper Liberty file lacks several inverter cells (e.g. INV_X1_upper),
so generate both die variants directly from lib/NangateOpenCellLibrary_typical.lib and
append HBT virtual-buffer cells from Open3DBench's bottom Liberty.
"""
import argparse, re
from pathlib import Path

def extract_cell_block(text, cell):
    m=re.search(r'^\s*cell\s*\(\s*'+re.escape(cell)+r'\s*\)\s*\{', text, re.M)
    if not m: raise ValueError('missing cell '+cell)
    i=m.start(); j=m.end(); depth=1
    while depth>0:
        c=text[j]
        if c=='{': depth+=1
        elif c=='}': depth-=1
        j+=1
    return text[i:j]

def main():
    ap=argparse.ArgumentParser()
    ap.add_argument('--base-lib',required=True,type=Path)
    ap.add_argument('--hbt-lib',required=True,type=Path)
    ap.add_argument('--out',required=True,type=Path)
    args=ap.parse_args(); args.out.mkdir(parents=True,exist_ok=True)
    base=args.base_lib.read_text()
    # extract HBT cell definitions from Open3DBench bottom lib
    hbt_src=args.hbt_lib.read_text()
    hbt_blocks=[]
    for c in ['HBT_BOTIN','HBT_TOPIN']:
        blk=extract_cell_block(hbt_src,c)
        # strip any suffix if somehow present in name
        hbt_blocks.append(blk)
    def make(suffix, append_hbt):
        def repl(m):
            return m.group(1)+'cell ('+m.group(2)+suffix+') {'
        lib=re.sub(r'^(\s*)cell\s*\(\s*([A-Za-z0-9_]+)\s*\)\s*\{', repl, base, flags=re.M)
        # give each die liberty a distinct library name so both can be loaded together
        lib=re.sub(r'^(\s*library\s*\()\s*[A-Za-z0-9_]+(\s*\))', lambda m: m.group(1)+'NangateOpenCellLibrary'+suffix+m.group(2), lib, count=1, flags=re.M)
        if append_hbt:
            idx=lib.rfind('}')
            if idx<0: raise ValueError('malformed base lib')
            ins='\n\n  /* HBT virtual buffer cells from Open3DBench LoL */\n'+'\n'.join(hbt_blocks)+'\n'
            lib=lib[:idx]+ins+lib[idx:]
        return lib
    (args.out/'NangateOpenCellLibrary_typical.bottom.lib').write_text(make('_bottom',True))
    (args.out/'NangateOpenCellLibrary_typical.upper.lib').write_text(make('_upper',False))
    print('libs written to',args.out)
if __name__=='__main__': main()
