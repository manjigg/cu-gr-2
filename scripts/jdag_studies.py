"""Run declared controlled DAG studies, ablations and sensitivities after the main cohorts."""
import argparse
from datetime import datetime,timezone
import math
import os
from pathlib import Path
import subprocess
import sys
import time
from native_bench import CASES,design_manifest
from jdag_experiments import ROOT,GLOBAL,PROTOCOL,execute,read,write,sha,verify_inputs

def sensitivities(a):
    if not math.isfinite(a.value) or a.value<=0:raise ValueError('Sensitivity value must be positive and finite')
    output=a.output.resolve();output.mkdir(parents=True,exist_ok=False)
    settings=read(GLOBAL/'config'/a.revision/'provenance.json')['effective_options']
    binary=GLOBAL/'config'/a.revision/'route';reference=PROTOCOL
    if a.parameter=='pitch':
        protocol=read(PROTOCOL)
        protocol['benchmarks']=str((PROTOCOL.parent/protocol['benchmarks']).resolve())
        protocol['hbt']['pitch']=[int(round(a.value*protocol['package_dbu']))]*2
        reference=output/'array-protocol.json';write(reference,protocol)
    for case in a.cases:
        verify_inputs();job=output/case;job.mkdir()
        config=design_manifest(reference,settings['stage_seconds'],case)
        config.update(settings);config.update(seed_seconds=1200,master_seconds=15)
        if a.parameter in ('hbt','via'):config['weights'][a.parameter]=a.value
        if a.parameter in ('portal','rounds'):
            if a.value!=int(a.value):raise ValueError('Search limits must be integers')
            config['jdag_portal_width' if a.parameter=='portal' else 'jdag_iterations']=int(a.value)
        config['provenance'].update(purpose='explicit sensitivity, not a formal algorithm improvement',
            parameter=a.parameter,value=a.value,profile=False,requested_threads=1,
            fixed_min_spacing_dbu=config['bonding']['min_spacing'])
        manifest=job/'manifest.json';write(manifest,config)
        command=['/usr/bin/time','-f','%M','-o',str(job/'rss.kb'),str(binary),'-native',str(manifest),
                 '-output',str(job/'output'),'-threads','1']
        state=dict(benchmark=case,status='RUNNING',command=command,binary_sha256=sha(binary),
            manifest_sha256=sha(manifest),weights=config['weights'],parameter=a.parameter,value=a.value,
            min_spacing_dbu=config['bonding']['min_spacing'],load=Path('/proc/loadavg').read_text())
        write(job/'process.json',state);begin=time.monotonic()
        env=os.environ.copy();env.pop('CUGR_NATIVE_PROFILE',None)
        with (job/'router.log').open('x') as log:
            code=subprocess.run(command,cwd=job,env=env,stdout=log,stderr=subprocess.STDOUT).returncode
        try:stats=read(job/'output/routing_statistics.json')
        except (OSError,ValueError):stats={}
        metrics=stats.get('metrics') or {}
        state.update(status=stats.get('status','PROCESS_ERROR'),exit_code=code,wall_seconds=time.monotonic()-begin,
            max_rss_kb=(job/'rss.kb').read_text().splitlines()[-1],global_nets=stats.get('total_nets'),
            **{k:metrics.get(k) for k in ('wirelength_um','via_count','used_hbt','wire_overflow')})
        write(job/'process.json',state);print(case,state['status'],flush=True)
    verify_inputs()

def controls(a):
    binary=GLOBAL/'config'/a.revision/'native_jdag_controls'
    base=GLOBAL/'ablation'/('controlled-'+a.revision)
    for case in CASES:
        source=a.global_dir/case
        inputs=[source/'manifest.json',source/'output/route_edges.tsv',source/'output/net_methods.tsv',binary]
        if not all(p.exists() for p in inputs):
            write(base/case/'missing.json',dict(status='SOURCE_NOT_AVAILABLE',source=str(source)));continue
        working=base/case;working.mkdir(parents=True,exist_ok=True)
        for name in ('POWV9.dat','POST9.dat'):
            table=ROOT/'flute'/name;link=working/name
            if link.exists() or link.is_symlink():
                if link.resolve()!=table.resolve():raise ValueError('Unexpected LUT in control directory')
            else:link.symlink_to(table)
            inputs.append(table)
        for repeat in (1,2,3):
            execute(base/case/f'repeat-{repeat}.json',lambda dest:[binary,*inputs[:3],dest,'16',str(repeat)],inputs,cwd=working)

def run(a):
    config=GLOBAL/'config'/a.revision/'provenance.json'
    settings=read(config)['effective_options'];verify_inputs()
    profile_options=GLOBAL/'config'/f'{a.revision}-profile-options.json'
    if profile_options.exists() and read(profile_options)!=settings:raise ValueError('Profile options changed')
    write(profile_options,settings)
    plan=dict(revision=a.revision,global_directory=str(a.global_dir),main_options=settings,declared_cases=a.cases,
        controlled_binary_sha256=sha(GLOBAL/'config'/a.revision/'native_jdag_controls'),
        profile_binary_sha256=sha(a.profile_binary) if a.profile_binary.exists() else None,
        controlled_cases=CASES,controlled_sample_limit=16,controlled_repeats=3,
        ablations=['sequential','fixed-portal','no-augmentation','no-maze'],
        matched_budget='Legacy master80+stage2_80+stage3_80 versus JDAG stage2_120+stage3_120; seed1200 both',
        aliases={'joint-dp':'formal cohort','multi-portal':'formal cohort'},
        sensitivities=[['hbt',2],['hbt',8],['via',0.5],['via',2],['pitch',2],['pitch',4],['portal',8],['rounds',4]],
        sensitivity_cases=['aes','ethmac'],pitch_note='Array density varies; original minimum spacing stays 3 um',
        frozen_at=datetime.now(timezone.utc).isoformat())
    planned=GLOBAL/'config'/f'{a.revision}-studies-plan.json'
    if planned.exists():
        old=read(planned)
        for k,v in plan.items():
            if k!='frozen_at' and old[k]!=v:raise ValueError('Preserve existing study plan')
    else:write(planned,plan)
    status=GLOBAL/'studies-status.json'
    def state(phase):
        write(status,dict(phase=phase,updated=datetime.now(timezone.utc).isoformat(),plan=str(planned)))
        print(phase,flush=True)
    if a.wait_campaign:
        state('WAITING_FOR_MAIN_COHORTS')
        while True:
            current=GLOBAL/'campaign-status.json'
            if current.exists() and read(current).get('revision')==a.revision and read(current).get('phase')=='COHORTS_FINISHED':break
            log=GLOBAL/f'campaign-{a.revision}.log'
            if log.exists() and 'Traceback (most recent call last)' in log.read_text():
                raise RuntimeError('Main campaign failed; retained logs need inspection')
            time.sleep(10)
    state('CONTROLLED_DAGS_RUNNING');controls(a)
    state('MATCHED_TOTAL_BUDGET_CONTROLS_RUNNING')
    legacy=GLOBAL/'baseline/build/route'
    for label in ('legacy-v3','legacy-v3-no-hbt-limit'):
        options=GLOBAL/'config'/f'{a.revision}-{label}-budget240.json'
        values=read(GLOBAL/'baseline'/f'{label}.json');values['stage_seconds']=80
        if options.exists() and read(options)!=values:raise ValueError('Matched-budget options changed')
        write(options,values)
        execute(GLOBAL/'baseline'/f'{label}-budget240',lambda dest:[sys.executable,ROOT/'scripts/native_bench.py',
            legacy,PROTOCOL,dest,'--options',options,'--threads','1','--jobs','1','--seed-seconds','1200',
            '--stage-seconds','80','--master-seconds','80','--cases',*CASES],[legacy,PROTOCOL,options])
    state('END_TO_END_ABLATIONS_RUNNING')
    subprocess.run([sys.executable,ROOT/'scripts/jdag_experiments.py','ablation','--revision',a.revision,
        '--cases',*a.cases,'--variants',*plan['ablations']],check=True,cwd=ROOT)
    state('SENSITIVITY_RUNNING')
    binary=GLOBAL/'config'/a.revision/'route'
    for parameter,value in plan['sensitivities']:
        destination=GLOBAL/'sensitivity'/a.revision/f'{parameter}-{value}'
        execute(destination,lambda dest:[sys.executable,Path(__file__).resolve(),'sensitivity','--revision',a.revision,
            '--output',dest,'--parameter',parameter,'--value',str(value),'--cases',*plan['sensitivity_cases']],
            [binary,PROTOCOL,config,Path(__file__).resolve()])
    state('PER_NET_PROFILE_RUNNING')
    profile=a.profile_binary
    if profile.exists():
        execute(GLOBAL/'performance'/f'{a.revision}-net-profile',lambda dest:[sys.executable,ROOT/'scripts/native_bench.py',
            profile,PROTOCOL,dest,'--options',profile_options,'--threads','1','--jobs','1',
            '--seed-seconds','1200','--stage-seconds','120','--master-seconds','15','--cases','aes','ethmac','--profile'],
            [profile,PROTOCOL,config,profile_options])
    state('STUDIES_FINISHED')

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('suite',choices=['run','controls','sensitivity'])
    p.add_argument('--revision',default='r12');p.add_argument('--wait-campaign',action='store_true')
    p.add_argument('--global-dir',type=Path,default=GLOBAL/'final')
    p.add_argument('--profile-binary',type=Path,default=Path('/tmp/build-jdag-net-profile/route'))
    p.add_argument('--cases',nargs='+',choices=CASES,default=['aes','ethmac','ariane','bp'])
    p.add_argument('--output',type=Path);p.add_argument('--parameter',choices=['hbt','via','pitch','portal','rounds'])
    p.add_argument('--value',type=float)
    a=p.parse_args()
    a.global_dir=a.global_dir.resolve()
    if a.suite=='sensitivity':
        if not a.output or not a.parameter or a.value is None:p.error('Supply output, parameter and value')
        sensitivities(a)
    elif a.suite=='controls':controls(a)
    else:run(a)
if __name__=='__main__':main()
