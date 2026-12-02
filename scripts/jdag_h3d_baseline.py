"""Probe the frozen h3d-dp branch without inventing missing physical HBT pad rules."""
import argparse
import json
from pathlib import Path
import subprocess
import sys
import time
from native_bench import CASES,design_manifest
from jdag_experiments import ROOT,GLOBAL,PROTOCOL,write,sha,verify_inputs

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cases',nargs='+',choices=CASES,default=CASES)
    args=parser.parse_args();verify_inputs()
    binary=GLOBAL/'baseline/h3d-build/route'
    dest=GLOBAL/'baseline/h3d'
    dest.mkdir(exist_ok=False)
    for case in args.cases:
        job=dest/case;job.mkdir()
        native=design_manifest(PROTOCOL,15,case)
        positions=[s['xy'] for s in native['bonding']['sites']]
        config=dict(schema_version=1,coordinate_frame='bonded_xy',dbu_per_micron=native['bonded_dbu'],
                    origin_dbu=native['bonding']['origin'],pitch_dbu=native['bonding']['pitch'],
                    site_counts=[len(set(p[a] for p in positions)) for a in (0,1)],
                    landing_layers=dict(top='metal7',bottom='metal7'),blocked_sites=[],pad_size_dbu=None)
        # Null is deliberate. The original Native protocol specifies no physical pad
        # dimensions. A synthetic value would change the H3D physical resource model.
        write(job/'hbt.json',config)
        command=[str(binary),'-lef',native['dies'][0]['lef'],'-top-def',native['dies'][0]['def'],
                 '-bottom-def',native['dies'][1]['def'],'-hbt-config',str(job/'hbt.json'),
                 '-output-dir',str(job/'output'),'-h3d-method','paper','-threads','1']
        start=time.monotonic()
        with (job/'router.log').open('x') as stream:
            code=subprocess.run(command,cwd=ROOT,stdout=stream,stderr=subprocess.STDOUT).returncode
        text=(job/'router.log').read_text()
        expected='HBT pad_size_dbu is not supplied' in text
        write(job/'process.json',dict(benchmark=case,status='BLOCKED' if expected else 'ERROR',
              reason='Physical HBT pad dimensions absent from original protocol' if expected else 'See router.log',
              exit_code=code,wall_seconds=time.monotonic()-start,command=command,
              branch='h3d-dp',commit=(GLOBAL/'baseline/h3d-source.commit').read_text().strip(),
              binary_sha256=sha(binary),input_sha256=native['provenance']['input_sha256']))
        print(case,code,'BLOCKED' if expected else 'ERROR',flush=True)
if __name__=='__main__':main()
