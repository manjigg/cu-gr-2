"""Run the frozen final cohort and detailed routing after prerequisite diagnostics finish."""
import argparse
from datetime import datetime,timezone
import json
import os
from pathlib import Path
import subprocess
import sys
import time
from jdag_experiments import ROOT,GLOBAL,DETAIL,OPENROAD,GEOMETRY,PROTOCOL,OPTIONS,execute,read,write,sha,verify_inputs
from native_bench import CASES

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--revision',default='r12')
    parser.add_argument('--label',default='final',help='New global and detailed cohort label')
    parser.add_argument('--wait-medium',action='store_true')
    parser.add_argument('--wait-sanitizer',action='store_true')
    a=parser.parse_args()
    if Path(a.label).is_absolute() or '..' in Path(a.label).parts:parser.error('Cohort label must be relative')
    revision=GLOBAL/'config'/a.revision
    binary=revision/'route'
    provenance=read(revision/'provenance.json')
    if sha(binary)!=provenance['binary_sha256']:raise ValueError('Frozen binary changed')
    if read(OPTIONS)!=provenance['effective_options']:raise ValueError('Frozen final options changed')
    if a.wait_medium:
        receipt=GLOBAL/'unit-tests'/f'{a.revision}-medium.process.json'
        while not receipt.exists() or read(receipt).get('state')!='COMPLETED':time.sleep(10)
    if a.wait_sanitizer:
        log=GLOBAL/'unit-tests'/f'sanitizer-ctest-{a.revision}.log'
        while not log.exists() or 'Total Test time' not in log.read_text():time.sleep(10)
        if '100% tests passed, 0 tests failed' not in log.read_text():
            raise RuntimeError('Sanitizer test execution failed; inspect retained logs before formal experiments')
    verify_inputs()
    status_path=GLOBAL/'campaign-status.json'
    config=GLOBAL/'config'/f'{a.revision}-final-frozen.json'
    settings=dict(revision=a.revision,options=read(OPTIONS),options_sha256=sha(OPTIONS),
                  binary_sha256=sha(binary),frozen_at=datetime.now(timezone.utc).isoformat(),
                  threads=1,affinity=sorted(os.sched_getaffinity(0)),input_sha256=verify_inputs(),
                  protocol='seed_seconds=1200; Stage 2 and Stage 3 each 120 seconds; net_seconds=5',
                  comparison_note='Original V3 formal controls used stage/master=15 seconds; these are not a same-budget speed comparison')
    if config.exists():
        old=read(config)
        for key in ('revision','options','binary_sha256','input_sha256'):
            if old[key]!=settings[key]:raise ValueError('Preserve incompatible final freeze')
    else:write(config,settings)
    def state(phase,**extra):
        write(status_path,dict(revision=a.revision,label=a.label,phase=phase,updated=datetime.now(timezone.utc).isoformat(),**extra))
        print(phase,flush=True)
    state('FORMAL_GLOBAL_RUNNING')
    write(GLOBAL/'active-results.json',dict(revision=a.revision,global_directory=str(GLOBAL/a.label),
          detail_directory=str(DETAIL/a.label),frozen_configuration=str(config)))
    subprocess.run([sys.executable,ROOT/'scripts/jdag_experiments.py','formal','--revision',a.revision,'--label',a.label],check=True,cwd=ROOT)
    state('FORMAL_GLOBAL_VERIFYING')
    summary=[sys.executable,ROOT/'scripts/jdag_summary.py','--revision',a.revision,
             '--global-dir',GLOBAL/a.label,'--detail-dir',DETAIL/a.label]
    subprocess.run([*summary,'--verify'],check=True,cwd=ROOT)
    state('FORMAL_DETAIL_RUNNING')
    subprocess.run([sys.executable,ROOT/'scripts/jdag_experiments.py','detail','--revision',a.revision,
                   '--label',a.label,'--source-label',a.label],check=True,cwd=ROOT)
    state('BASELINE_NO_LIMIT_DETAIL_RUNNING')
    source=GLOBAL/'baseline/legacy-v3-no-hbt-limit'
    inputs=[OPENROAD,GEOMETRY/'audit.py',GEOMETRY/'export_geometry.tcl']
    for c in CASES:
        inputs.extend(source/c/'output'/f for f in ('top.guide','bottom.guide','components.jsonl','hbt_assignment.tsv'))
    execute(DETAIL/'baseline/legacy-v3-no-hbt-limit',lambda dest:[sys.executable,ROOT/'scripts/native_detail_batch.py',
            OPENROAD,source,dest,GEOMETRY,'--threads','8','--jobs','1','--cases',*CASES],inputs)
    state('SUMMARIZING')
    subprocess.run(summary,check=True,cwd=ROOT)
    state('COHORTS_FINISHED',note='Individual success/failure retained; ablations and sensitivity are separate experiments')
if __name__=='__main__':main()
