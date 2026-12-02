"""Execute traceable serial F2F-JDAG experiments and preserve failed attempts."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import time
from native_bench import CASES
ROOT=Path(__file__).resolve().parents[1]
GLOBAL=ROOT/'result-3/finalopt'
DETAIL=ROOT/'result-3/finaloptdetail'
PROTOCOL=ROOT/'tests/native/benchmark-array.json'
OPTIONS=ROOT/'tests/native/f2f-jdag-options.json'
OPENROAD=ROOT.parent/'OpenROAD/bazel-bin/openroad'
GEOMETRY=ROOT.parent/'OpenROAD/h3d_drt_validation/run_002'
def sha(path):
    value=hashlib.sha256()
    with path.open('rb') as f:
        for block in iter(lambda:f.read(1024*1024),b''):value.update(block)
    return value.hexdigest()
def read(path):return json.loads(path.read_text())
def write(path,value):
    path.parent.mkdir(parents=True,exist_ok=True)
    tmp=path.with_suffix(path.suffix+'.tmp')
    tmp.write_text(json.dumps(value,indent=2)+'\n');tmp.replace(path)
def verify_inputs():
    p=read(PROTOCOL);base=(PROTOCOL.parent/p['benchmarks']).resolve()
    actual={f:sha(base/f) for f in p['input_sha256']}
    if actual!=p['input_sha256']:raise ValueError('Original input hash mismatch')
    return actual
def execute(dest,make_command,inputs,cwd=ROOT):
    dest.parent.mkdir(parents=True,exist_ok=True)
    fingerprints={str(p):sha(p) for p in inputs}
    receipt=dest.with_name(dest.name+'.process.json')
    command=list(map(str,make_command(dest)))
    if receipt.exists():
        old=read(receipt)
        if old['command']==command and old['inputs_sha256']==fingerprints and old['state']=='COMPLETED':
            return dest
        raise RuntimeError('Preserved incompatible or unfinished experiment '+str(dest))
    if dest.exists():raise RuntimeError('Existing output preserved '+str(dest))
    state=dict(command=command,inputs_sha256=fingerprints,state='RUNNING',load=Path('/proc/loadavg').read_text(),
               affinity=sorted(os.sched_getaffinity(0)),working_directory=str(cwd),
               driver_sha256=sha(Path(__file__)),
               benchmark_driver_sha256=sha(ROOT/'scripts/native_bench.py'),
               git_commit=subprocess.check_output(['git','rev-parse','HEAD'],cwd=ROOT,text=True).strip(),
               workspace_status=subprocess.check_output(['git','status','--short'],cwd=ROOT,text=True))
    write(receipt,state)
    start=time.monotonic()
    try:
        with dest.with_name(dest.name+'.driver.log').open('x') as log:
            code=subprocess.run(command,cwd=cwd,stdout=log,stderr=subprocess.STDOUT).returncode
    except BaseException as error:
        state.update(state='INTERRUPTED',wall_seconds=time.monotonic()-start,reason=type(error).__name__)
        write(receipt,state)
        raise
    state.update(state='COMPLETED',exit_code=code,wall_seconds=time.monotonic()-start)
    write(receipt,state)
    print(dest,code,flush=True)
    return dest
def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('suite',choices=['freeze','small','formal','detail','profile','ablation','h3d'])
    p.add_argument('--revision',default='r1')
    p.add_argument('--cases',nargs='+',choices=CASES)
    p.add_argument('--label',help='New independent run label within its suite; existing directories are preserved')
    p.add_argument('--source-label',default='final',help='Global cohort used as detailed routing input')
    p.add_argument('--variants',nargs='+',choices=['sequential','reference-dp','joint-dp','fixed-portal','multi-portal','no-augmentation','no-maze'])
    a=p.parse_args()
    for label in (a.label,a.source_label):
        if label and (Path(label).is_absolute() or '..' in Path(label).parts):p.error('Run label must remain inside its suite')
    revision=GLOBAL/'config'/a.revision
    binary=revision/'route'
    cases=a.cases or CASES
    verify_inputs()
    if a.suite=='freeze':
        branch=subprocess.check_output(['git','branch','--show-current'],text=True).strip()
        if branch!='final-new-3d':raise ValueError('Wrong development branch')
        revision.mkdir(parents=True,exist_ok=True)
        for name in ('route','native_replay','native_jdag_controls','native_jdag_dag_snapshot'):
            original=ROOT/'build-jdag'/name;dest=revision/name
            if dest.exists() and sha(dest)!=sha(original):raise ValueError('Frozen binary differs')
            if not dest.exists():shutil.copy2(original,dest)
        dirty=subprocess.check_output(['git','status','--short'],text=True)
        sources=subprocess.check_output(['git','ls-files','-m','-o','--exclude-standard','--','src','tests/native','scripts'],text=True).splitlines()
        write(revision/'provenance.json',dict(commit=subprocess.check_output(['git','rev-parse','HEAD'],text=True).strip(),
            branch=branch,dirty=dirty,source_sha256={f:sha(ROOT/f) for f in sources if (ROOT/f).is_file()},
            binary_sha256=sha(binary),replay_sha256=sha(revision/'native_replay'),
            helper_sha256={name:sha(revision/name) for name in ('native_jdag_controls','native_jdag_dag_snapshot')},
            input_sha256=verify_inputs(),effective_options=read(OPTIONS),
            cmake_cache=(ROOT/'build-jdag/CMakeCache.txt').read_text(),threads=1))
        return
    def bench(label,settings,selected,profile=False):
        config=revision/(label.replace('/','-')+'.json')
        if config.exists() and read(config)!=settings:raise ValueError('Experiment options changed')
        write(config,settings)
        return execute(GLOBAL/label,lambda dest:[sys.executable,ROOT/'scripts/native_bench.py',binary,PROTOCOL,dest,
            '--options',config,'--threads','1','--jobs','1','--seed-seconds','1200','--stage-seconds','15','--master-seconds','15',
            '--cases',*selected,*(['--profile'] if profile else [])],[binary,PROTOCOL,config])
    if a.suite=='small':
        bench('unit-tests/'+(a.label or a.revision+'-small'),read(OPTIONS),a.cases or ['aes','tinyRocket'])
    elif a.suite=='formal':bench(a.label or 'final',read(OPTIONS),cases)
    elif a.suite=='profile':bench('performance/'+a.revision+'-profile',read(OPTIONS),cases,True)
    elif a.suite=='ablation':
        for label,changes in [('sequential',dict(jdag_sequential_control=True)),('reference-dp',dict(jdag_optimized_dp=False)),
               ('joint-dp',{}),('fixed-portal',dict(jdag_portal_width=1)),
               ('multi-portal',{}),('no-augmentation',dict(stages=[1,3])),('no-maze',dict(stages=[1,2]))]:
            if a.variants and label not in a.variants:continue
            bench('ablation/'+a.revision+'/'+label,dict(read(OPTIONS),**changes),a.cases or ['aes','tinyRocket'])
    elif a.suite=='detail':
        inputs=[OPENROAD,GEOMETRY/'audit.py',GEOMETRY/'export_geometry.tcl']
        for c in cases:
            for f in ['top.guide','bottom.guide','components.jsonl','hbt_assignment.tsv']:
                path=GLOBAL/a.source_label/c/'output'/f
                if path.exists():inputs.append(path)
        execute(DETAIL/(a.label or 'final'),lambda dest:[sys.executable,ROOT/'scripts/native_detail_batch.py',OPENROAD,
              GLOBAL/a.source_label,dest,GEOMETRY,'--threads','8','--jobs','1','--cases',*cases],inputs)
    else:
        subprocess.run([sys.executable,ROOT/'scripts/jdag_h3d_baseline.py','--cases',*cases],check=True)
if __name__=='__main__':main()
