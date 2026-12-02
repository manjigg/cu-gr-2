"""Synthetic six-layer and heterogeneous-grid checks of the real DP physical backtrace."""
import argparse
import csv
import hashlib
import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory

ROOT=Path(__file__).resolve().parents[2]
sys.path.insert(0,str(ROOT/'scripts'))
from native_check import check


def lef(layers):
    text=['VERSION 5.6 ;','BUSBITCHARS "[]" ;','DIVIDERCHAR "/" ;',
          'UNITS DATABASE MICRONS 2000 ; END UNITS','MANUFACTURINGGRID 0.005 ;']
    for layer in range(1,layers+1):
        direction='HORIZONTAL' if layer%2 else 'VERTICAL'
        text.append(f'LAYER metal{layer}\n TYPE ROUTING ; DIRECTION {direction} ;\n'
                    f' PITCH 0.14 ; WIDTH 0.07 ; SPACING 0.07 ;\n'
                    f' RESISTANCE RPERSQ 0.25 ;\nEND metal{layer}')
        if layer<layers:
            text.append(f'LAYER via{layer}\n TYPE CUT ; SPACING 0.08 ; WIDTH 0.07 ;\n'
                        f' RESISTANCE 5 ;\nEND via{layer}')
    for layer in range(1,layers):
        text.append(f'VIA testvia{layer} DEFAULT\n LAYER via{layer} ; RECT -0.035 -0.035 0.035 0.035 ;\n'
                    f' LAYER metal{layer} ; RECT -0.07 -0.07 0.07 0.07 ;\n'
                    f' LAYER metal{layer+1} ; RECT -0.07 -0.07 0.07 0.07 ;\nEND testvia{layer}')
    return '\n'.join([*text,'END LIBRARY',''])


def design(layers, pin_layers, step):
    text=['VERSION 5.8 ;','DIVIDERCHAR "/" ;','BUSBITCHARS "[]" ;','DESIGN artificial_stack ;',
          'UNITS DISTANCE MICRONS 2000 ;','DIEAREA ( 0 0 ) ( 21000 21000 ) ;']
    for layer in range(1,layers+1):
        for axis in ('X','Y'):
            text.append(f'TRACKS {axis} 100 DO 105 STEP 200 LAYER metal{layer} ;')
    for axis in ('X','Y'):text.append(f'GCELLGRID {axis} 0 DO {(21000+step-1)//step} STEP {step} ;')
    text.extend(['COMPONENTS 0 ;','END COMPONENTS',f'PINS {len(pin_layers)} ;'])
    for pin,layer in enumerate(pin_layers):
        text.append(f'- p{pin} + NET N + DIRECTION INPUT + USE SIGNAL + LAYER metal{layer}'
                    ' ( -100 -100 ) ( 100 100 ) + FIXED ( 2100 2100 ) N ;')
    text.extend(['END PINS','NETS 1 ;','- N '+ ' '.join(f'( PIN p{i} )' for i in range(len(pin_layers)))+
                 ' + USE SIGNAL ;','END NETS','END DESIGN',''])
    return '\n'.join(text)


def run(router,output):
    rows=[]
    for name,bottom_layers,heterogeneous in [('six-plus-six',6,False),('six-plus-four-unequal-grid',4,True)]:
        work=output/name;work.mkdir()
        dies=[]
        for die,layers,pin_layers in [(0,6,[3,5]),(1,bottom_layers,[2])]:
            library=work/f'die{die}.lef';definition=work/f'die{die}.def'
            library.write_text(lef(layers));definition.write_text(design(layers,pin_layers,2000 if die and heterogeneous else 4200))
            dies.append(dict(lef=str(library),**{'def':str(definition)},via_capacity=100,
                transform=dict(axes=[0,1],signs=[1,1],offset=[0,0])))
        settings=dict(bonded_dbu=2000,dies=dies,mapping=[dict(top=dict(net='N'),bottom=dict(net='N'))],
            weights=dict(wire_um=1,via=1,hbt=4,congestion=0),
            bonding=dict(origin=[2100,2100],pitch=[4200,4200],min_spacing=4200,keepouts=[],
                         sites=[dict(id=17,xy=[2100,2100],capacity=1,layers=[['metal6',f'metal{bottom_layers}']])]),
            routing_mode='f2f_jdag',stages=[1],seed_seconds=20,jdag_net_seconds=10,jdag_portal_width=1,
            provenance=dict(purpose='Artificial correctness example; not a physical benchmark or process validation'))
        manifest=work/'manifest.json';manifest.write_text(json.dumps(settings,indent=2))
        destination=work/'output'
        command=[router,'-native',manifest,'-output',destination,'-threads','1']
        with (work/'router.log').open('x') as log:
            subprocess.run(command,cwd=ROOT/'flute',stdout=log,stderr=subprocess.STDOUT,check=True)
        stats=json.loads((destination/'routing_statistics.json').read_text())
        assert stats['status']=='SUCCESS' and stats['joint_dp_success']==1 and stats['stage3_maze_calls']==0
        with (destination/'route_edges.tsv').open() as stream:edges=list(csv.DictReader(stream,delimiter='\t'))
        vias={tuple(int(row[key]) for key in ('d0','l0','x0','y0','d1','l1','x1','y1')) for row in edges if row['type']=='VIA'}
        expected=set()
        for die,low,high in [(0,2,5),(1,1,bottom_layers-1)]:
            cell=1 if die and heterogeneous else 0
            for layer in range(low,high):expected.add((die,layer,cell,cell,die,layer+1,cell,cell))
        assert vias==expected,(name,vias,expected)
        crossings=[row for row in edges if row['type']=='HBT']
        assert len(crossings)==1 and int(crossings[0]['site_id'])==17
        assert not any(row['type']=='WIRE' for row in edges)
        count=len(expected)
        assert stats['via_count']==count and stats['used_hbt']==1 and abs(stats['base_objective']-(count+4))<1e-9
        assert abs(stats['joint_dp_proxy_cost']-(count+4))<1e-9
        assert check(manifest,destination)['original_pins']==3
        replay=work/'ledger.json'
        with (work/'replay.log').open('x') as log:
            subprocess.run([router.with_name('native_replay'),manifest,destination/'route_edges.tsv',replay],
                           stdout=log,stderr=subprocess.STDOUT,check=True)
        assert json.loads(replay.read_text())['resource_keys_after_release']==0
        rows.append(dict(name=name,status='PASS',vias=count,hbt=1,base_objective=count+4,
            physical_via_edges=sorted(vias),command=list(map(str,command)),
            input_sha256={p.name:hashlib.sha256(p.read_bytes()).hexdigest()
                          for p in [manifest,*work.glob('*.lef'),*work.glob('*.def')]}))
        print(name,count,'VIA, 1 HBT: physical backtrace and reverse ledger PASS',flush=True)
    (output/'report.json').write_text(json.dumps(dict(status='PASS',router_sha256=hashlib.sha256(router.read_bytes()).hexdigest(),
        scope='synthetic integrated DP/backtrace test; no real benchmark inputs modified',rows=rows),indent=2)+'\n')


def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('router',type=Path);p.add_argument('--output',type=Path)
    a=p.parse_args();router=a.router.resolve()
    if a.output:
        output=a.output.resolve();output.mkdir(parents=True,exist_ok=False);run(router,output)
    else:
        with TemporaryDirectory() as directory:run(router,Path(directory))


if __name__=='__main__':main()
