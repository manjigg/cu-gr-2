"""Serial, append-only experiments for the current-branch runtime optimization."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import signal
import shutil
import statistics
import subprocess
import sys
import time

from native_bench import CASES

ROOT = Path(__file__).resolve().parents[1]
RESULT = ROOT / 'result-3'
REF = ROOT / 'tests/native/benchmark-array.json'
BASE = ROOT / 'tests/native/new3d-options.json'
BUILD = RESULT / 'update3Dablation/build'


def read(path):
    return json.loads(path.read_text())


def sha(path):
    h = hashlib.sha256()
    with path.open('rb') as f:
        for chunk in iter(lambda: f.read(1048576), b''):
            h.update(chunk)
    return h.hexdigest()


def save(path, value):
    with path.open('x') as f:
        json.dump(value, f, indent=2)
        f.write('\n')


def record(folder, command, inputs, cwd=ROOT):
    folder.mkdir(parents=True, exist_ok=False)
    provenance = dict(command=list(map(str, command)), cwd=str(cwd),
                      commit=subprocess.check_output(['git', 'rev-parse', 'HEAD'], cwd=ROOT, text=True).strip(),
                      branch=subprocess.check_output(['git', 'branch', '--show-current'], cwd=ROOT, text=True).strip(),
                      diff=subprocess.check_output(['git', 'diff'], cwd=ROOT, text=True),
                      platform=platform.platform(), input_sha256={str(p): sha(p) for p in inputs},
                      started=time.time(), status='RUNNING')
    save(folder/'started.json', provenance)
    start = time.monotonic()
    with (folder/'command.log').open('x') as log:
        process = subprocess.Popen(command, cwd=cwd, stdout=log, stderr=subprocess.STDOUT)
        save(folder/'active.json', dict(owner_pid=os.getpid(),child_pid=process.pid,started=time.time()))
        code = process.wait()
    provenance.update(exit_code=code, wall_seconds=time.monotonic()-start,
                      status='COMPLETED' if code == 0 else 'FAILED', finished=time.time())
    save(folder/'experiment.json', provenance)
    print(folder, provenance['status'], round(provenance['wall_seconds'], 3), flush=True)
    return code


def bench(folder, binary, options, cases, threads=1, profile=False):
    # record() owns a fresh parent; native_bench owns the fresh runs directory.
    cmd = [sys.executable, ROOT/'scripts/native_bench.py', binary, REF, folder/'runs',
           '--options', options, '--threads', str(threads), '--jobs', '1', '--seed-seconds', '1200',
           '--stage-seconds', '15', '--master-seconds', '15', '--cases', *cases]
    if profile:
        cmd.append('--profile')
    return record(folder, cmd, [binary, options, REF])


def replay(folder, cases):
    for case in cases:
        job = folder/'runs'/case
        cmd = [BUILD/'native_replay', job/'manifest.json', job/'output/route_edges.tsv', job/'ledger-replay.json']
        if record(folder/('replay-'+case), cmd, [cmd[0], cmd[1], cmd[2]],cwd=job):
            raise RuntimeError('Resource/connectivity replay failed: '+str(job))


def status():
    rows=[]
    for root in ('update3Dablation','update3D/final','update3Dparallel','update3Dprofile','update3Ddetail/final'):
        for folder in sorted((RESULT/root).glob('*')):
            if not (folder/'started.json').is_file():
                continue
            experiment=read(folder/'experiment.json') if (folder/'experiment.json').is_file() else {}
            complete=[]; replayed=[]; detail=[]
            for case in CASES:
                job=folder/'runs'/case
                if (job/'process.json').is_file():
                    complete.append(case)
                if (job/'ledger-replay.json').is_file():
                    replayed.append(case)
                if (job/'report.json').is_file():
                    detail.append(case)
            rows.append(dict(folder=str(folder.relative_to(RESULT)),status=experiment.get('status','INCOMPLETE'),
                             global_cases=complete,replayed_cases=replayed,detail_cases=detail))
    print(json.dumps(rows,indent=2))


def progress(phase,state,**extra):
    path=RESULT/'update3Dsummary/progress.json'
    value=dict(pid=os.getpid(),phase=phase,state=state,updated=time.time(),**extra)
    temp=path.with_suffix('.tmp')
    temp.write_text(json.dumps(value,indent=2)+'\n')
    temp.replace(path)
    print(phase,state,flush=True)


def complete_index(binary):
    options=ROOT/'tests/native/update3d-index-options.json'
    def child(phase,*args,check=True):
        progress(phase,'RUNNING')
        command=[sys.executable,Path(__file__).resolve(),*args]
        code=subprocess.run(command,cwd=ROOT).returncode
        progress(phase,'COMPLETED' if code==0 else 'FAILED',exit_code=code)
        if check and code:
            raise RuntimeError('Failed '+phase)
        return code
    progress('paired_conflict','WAITING_FOR_EXISTING_DRIVER')
    start=time.monotonic()
    while not all((RESULT/'update3Dablation'/f'paired-conflict-{value}-r{r}/runs/bp/ledger-replay.json').is_file()
                  for value in (False,True) for r in (1,2,3)):
        if time.monotonic()-start>7200:
            raise RuntimeError('Paired conflict driver did not finish; evidence preserved')
        time.sleep(10)
    samples={value:[] for value in (False,True)}
    for value in samples:
        for r in (1,2,3):
            job=RESULT/'update3Dablation'/f'paired-conflict-{value}-r{r}/runs/bp'
            process=read(job/'process.json');stats=read(job/'output/routing_statistics.json')
            stage=next(s for s in stats['stages'] if s['stage']==2)
            samples[value].append(dict(wall=process['wall_seconds'],build=stage['local_optimizer']['group_build_seconds']))
    before=statistics.median(s['build'] for s in samples[False]);after=statistics.median(s['build'] for s in samples[True])
    old=statistics.median(s['wall'] for s in samples[False]);new=statistics.median(s['wall'] for s in samples[True])
    save(RESULT/'update3Dablation/conflict-index-decision.json',dict(reference=samples[False],indexed=samples[True],
         reference_build_median=before,indexed_build_median=after,reference_total_median=old,indexed_total_median=new,
         retained=after<before and new<old))
    if after>=before or new>=old:
        progress('paired_conflict','NO_STABLE_BENEFIT',before=old,after=new)
        raise RuntimeError('Do not integrate the resource index: paired measurements did not improve')
    progress('paired_conflict','PASSED',before=old,after=new)
    child('paired_seed','paired-seed','--binary',binary)
    diagnostic=RESULT/'update3Dprofile/index-verification-options.json'
    save(diagnostic,dict(read(options),verify_conflict_resource_index=True))
    child('profile_and_exact_conflict_verification','profile','--label','index-profile','--binary',binary,
          '--options',diagnostic,'--repeats','1')
    child('matched_single_thread_formal','final-matched','--binary',binary,'--repeats','3')
    child('parallel_formal','parallel','--label','index-parallel','--binary',binary,'--options',options,'--repeats','3')
    save(RESULT/'update3Dsummary/selection.json',dict(global_label='index',parallel_label='index-parallel',
         profile_label='index-profile',binary=Path(binary).name,configuration=str(options.relative_to(ROOT)),
         baseline_pattern='baseline-current-t1-r*'))
    subprocess.run([sys.executable,ROOT/'scripts/update3d_summary.py'],cwd=ROOT,check=True)
    code=child('detailed_routing','detail','--label','index','--repeats','3',check=False)
    subprocess.run([sys.executable,ROOT/'scripts/update3d_summary.py'],cwd=ROOT,check=True)
    progress('all_experiments','COMPLETED' if code==0 else 'DETAILED_ROUTING_FAILED',exit_code=code)


def objective_gate():
    """Independently reconstruct all seed objectives between timing and DRT."""
    parent=read(RESULT/'update3Dsummary/progress.json')['pid']
    command=Path(f'/proc/{parent}/cmdline').read_bytes().decode().replace('\0',' ')
    if 'update3d_experiments.py complete-index' not in command:
        raise RuntimeError('The recorded controller is not this experiment driver')
    while True:
        pending=False
        for threads in (2,4,8,16):
            for repeat in (1,2,3):
                folder=RESULT/'update3Dparallel'/f'index-parallel-t{threads}-r{repeat}'
                for case in CASES:
                    path=folder/('replay-'+case)/'experiment.json'
                    if not path.is_file():
                        pending=True
                    elif read(path)['exit_code']:
                        raise RuntimeError('Routing replay failed before objective validation')
        if not pending:
            break
        time.sleep(20)
    progress('independent_seed_objective_validation','RUNNING')
    folder=RESULT/'update3Dablation/objective-replay-build'
    cmd=['cmake','--build',BUILD,'--target','native_replay','-j','1']
    if record(folder,cmd,[ROOT/'tests/native/replay.cpp',BUILD/'CMakeCache.txt']):
        raise RuntimeError('Objective replay tool build failed')
    binary=RESULT/'update3Dablation/native-objective-replay'
    with (BUILD/'native_replay').open('rb') as source,binary.open('xb') as destination:
        shutil.copyfileobj(source,destination)
    binary.chmod(0o755)
    rows=[]
    for reuse in (False,True):
        for repeat in (1,2,3):
            folder=RESULT/'update3Dablation'/f'paired-seed-{reuse}-r{repeat}'
            for case in CASES:
                job=folder/'runs'/case
                output=job/'objective-replay.json'
                cmd=[binary,job/'manifest.json',job/'output/route_edges.tsv',output]
                if record(folder/('objective-replay-'+case),cmd,[cmd[0],cmd[1],cmd[2]],cwd=job):
                    raise RuntimeError('Objective replay failed '+str(job))
                report=read(output)
                expected=read(job/'output/routing_statistics.json')['stages'][0]['base_objective_connected_routes']
                rows.append(dict(benchmark=case,reuse=reuse,repeat=repeat,recorded_objective=expected,
                                 replayed_objective=report['objective'],equal=expected==report['objective'],
                                 replay=str(output),resources_released=report['resource_keys_after_release']==0))
    rows.sort(key=lambda row:(CASES.index(row['benchmark']),row['reuse'],row['repeat']))
    save(RESULT/'update3Dablation/summary-evaluation-validation.json',rows)
    if not all(row['equal'] and row['resources_released'] for row in rows):
        progress('independent_seed_objective_validation','FAILED')
        raise RuntimeError('Cached and independently reconstructed objectives differ')
    progress('independent_seed_objective_validation','COMPLETED',observations=len(rows))
    command=Path(f'/proc/{parent}/cmdline').read_bytes().decode().replace('\0',' ')
    if 'update3d_experiments.py complete-index' not in command:
        raise RuntimeError('Controller identity changed; not signalling another process')
    os.kill(parent,signal.SIGCONT)


def detail_original_protocol():
    reference=ROOT/'result-3/new3D/run_provenance.json'
    prior=read(reference)
    if '--threads 8 --jobs 1' not in prior['detail_command']:
        raise RuntimeError('Unexpected frozen detailed-routing protocol')
    selection=RESULT/'update3Dsummary/selection.json'
    old=read(selection)
    save(RESULT/'update3Dsummary/selection-before-detail-protocol-correction.json',old)
    pilot=RESULT/'update3Ddetail/final/index-t1-r1'
    save(pilot/'aborted.json',dict(status='ABORTED_PROTOCOL_MISMATCH',record_type='EXPLICIT_ABORT',
         reason='The one-thread serial-die pilot did not match the frozen detailed flow; its partial files are preserved.',
         recorded_at=time.time(),original_protocol=str(reference),reference_command=prior['detail_command'],
         attempt=read(pilot/'started.json')))
    old.update(detail_label='index-drt8',detail_threads=8,detail_parallel_dies=True,detail_jobs=1)
    temp=selection.with_suffix('.tmp')
    temp.write_text(json.dumps(old,indent=2)+'\n');temp.replace(selection)
    exe=Path('/home/wanghh/h3d/OpenROAD/bazel-bin/openroad')
    save(RESULT/'update3Dsummary/detail_protocol.json',dict(reference=str(reference),reference_command=prior['detail_command'],
         reference_sha256=sha(reference),threads_per_die=8,parallel_dies=True,benchmark_jobs=1,
         openroad_sha256=sha(exe),reference_openroad_sha256=prior['tools'][str(exe)],
         note='CUGR formal single-thread timing remains unchanged; detailed routing uses the original external-tool protocol.'))
    progress('detailed_routing','RUNNING',threads_per_die=8,parallel_dies=True)
    command=[sys.executable,Path(__file__).resolve(),'detail','--label','index','--detail-label','index-drt8','--repeats','3']
    code=subprocess.run(command,cwd=ROOT).returncode
    subprocess.run([sys.executable,ROOT/'scripts/update3d_summary.py'],cwd=ROOT,check=True)
    progress('all_experiments','COMPLETED' if code==0 else 'DETAILED_ROUTING_FAILED',exit_code=code)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('suite', choices=['status', 'finish', 'complete-index', 'objective-gate', 'detail-original-protocol', 'final-matched', 'paired-seed', 'paired-conflict', 'prepare', 'seed-ablation', 'seed-cache', 'baseline', 'variant', 'formal', 'profile', 'parallel', 'detail'])
    p.add_argument('--label')
    p.add_argument('--detail-label',help='Separate detailed output label while retaining the corresponding global input label')
    p.add_argument('--options', type=Path, default=BASE)
    p.add_argument('--binary', type=Path, default=BUILD/'route')
    p.add_argument('--cases', nargs='+', choices=CASES, default=CASES)
    p.add_argument('--repeats', type=int, default=3)
    p.add_argument('--start-repeat', type=int, default=1)
    p.add_argument('--threads', nargs='+', type=int, default=[2, 4, 8, 16])
    p.add_argument('--detach', action='store_true',help='Run the serial driver independently of an interactive tool timeout')
    a = p.parse_args()
    if a.detach:
        stamp=time.strftime('%Y%m%dT%H%M%S')
        prefix=RESULT/'update3Dsummary'/f'driver-{a.suite}-{stamp}'
        command=[sys.executable,Path(__file__).resolve(),*[v for v in sys.argv[1:] if v!='--detach']]
        with prefix.with_suffix('.log').open('x') as log:
            child=subprocess.Popen(command,cwd=ROOT,stdout=log,stderr=subprocess.STDOUT,start_new_session=True)
        save(prefix.with_suffix('.json'),dict(pid=child.pid,command=list(map(str,command)),started=time.time(),log=str(prefix.with_suffix('.log'))))
        print('Driver PID',child.pid,'log',prefix.with_suffix('.log'),flush=True)
        return
    if a.suite == 'status':
        status()
    elif a.suite == 'complete-index':
        complete_index(a.binary.resolve())
    elif a.suite == 'objective-gate':
        objective_gate()
    elif a.suite == 'detail-original-protocol':
        detail_original_protocol()
    elif a.suite == 'final-matched':
        for r in range(1,a.repeats+1):
            for optimized in ((False,True) if r%2 else (True,False)):
                folder=(RESULT/'update3D/final'/f'index-t1-r{r}' if optimized else RESULT/'update3Dablation'/f'baseline-current-t1-r{r}')
                binary=a.binary.resolve() if optimized else RESULT/'update3Dablation/route-baseline'
                options=ROOT/'tests/native/update3d-index-options.json' if optimized else BASE
                if bench(folder,binary,options,a.cases):
                    raise RuntimeError('Matched routing failed '+str(folder))
                replay(folder,a.cases)
    elif a.suite in ('paired-seed','paired-conflict'):
        configs={}
        for reuse in (False,True):
            path=RESULT/'update3Dablation'/f'{a.suite}-{reuse}.json'
            changes=dict(stages=[1],enable_seed_summary_reuse=reuse) if a.suite=='paired-seed' else dict(enable_seed_summary_reuse=True,enable_conflict_resource_index=reuse)
            save(path,dict(read(BASE),**changes))
            configs[reuse]=path
        for r in range(1,a.repeats+1):
            for reuse in ((False,True) if r%2 else (True,False)):
                folder=RESULT/'update3Dablation'/f'{a.suite}-{reuse}-r{r}'
                if bench(folder,a.binary.resolve(),configs[reuse],a.cases):
                    raise RuntimeError('Failed '+str(folder))
                replay(folder,a.cases)
    elif a.suite == 'finish':
        parallel=RESULT/'update3Dparallel/parallel-t16-r3'
        if not (parallel/'experiment.json').is_file():
            # The timed-out interactive batch is preserved, not resumed in place.
            cmd=[sys.executable,Path(__file__).resolve(),'parallel','--label','parallel-retry','--threads','16',
                 '--start-repeat','3','--repeats','3','--binary',a.binary.resolve(),
                 '--options',ROOT/'tests/native/update3d-options.json']
            subprocess.run(cmd,cwd=ROOT,check=True)
        # Complete existing successful routing batches without rerouting them.
        for root in ('update3D/final','update3Dparallel'):
            for folder in sorted((RESULT/root).glob('*')):
                if not (folder/'experiment.json').is_file():
                    continue
                for case in CASES:
                    job=folder/'runs'/case
                    if (job/'process.json').is_file() and not (job/'ledger-replay.json').is_file():
                        destination=folder/('replay-'+case)
                        if destination.exists():
                            # Interrupted attempts remain untouched.
                            destination=folder/('replay-'+case+'-retry-'+time.strftime('%Y%m%dT%H%M%S'))
                        cmd=[BUILD/'native_replay',job/'manifest.json',job/'output/route_edges.tsv',job/'ledger-replay.json']
                        if record(destination,cmd,[cmd[0],cmd[1],cmd[2]],cwd=job):
                            raise RuntimeError('Replay failed '+str(job))
        cmd=[sys.executable,Path(__file__).resolve(),'paired-seed','--binary',a.binary.resolve()]
        if subprocess.run(cmd,cwd=ROOT).returncode:
            raise RuntimeError('Paired seed validation failed')
        cmd=[sys.executable,Path(__file__).resolve(),'profile','--label','validated-profile','--binary',a.binary.resolve(),
             '--options',ROOT/'tests/native/update3d-options.json','--repeats','1']
        if subprocess.run(cmd,cwd=ROOT).returncode:
            raise RuntimeError('Final profile failed')
        cmd=[sys.executable,Path(__file__).resolve(),'detail','--label','validated','--repeats','3']
        subprocess.run(cmd,cwd=ROOT,check=True)
        subprocess.run([sys.executable,ROOT/'scripts/update3d_summary.py'],cwd=ROOT,check=True)
    elif a.suite == 'prepare':
        for label, overrides in [('update-options', {'enable_incremental_seed_sites': True}),
                                 ('summary-only', {'enable_seed_query_cache': False,'enable_hbt_rank_cache': False}),
                                 ('rank-only', {'enable_seed_query_cache': False,'enable_seed_summary_reuse': False}),
                                 ('rank-reference', {'enable_seed_query_cache': False, 'enable_hbt_rank_cache': False,
                                                     'enable_seed_summary_reuse': False})]:
            save(RESULT/'update3Dablation'/(label+'.json'), dict(read(BASE), **overrides))
    elif a.suite == 'detail':
        exe = Path('/home/wanghh/h3d/OpenROAD/bazel-bin/openroad')
        geom = Path('/home/wanghh/h3d/OpenROAD/h3d_drt_validation/run_002')
        failed=False
        for r in range(a.start_repeat, a.repeats+1):
            label=a.label or 'validated'
            global_dir = RESULT/'update3D/final'/f'{label}-t1-r{r}'/'runs'
            folder = RESULT/'update3Ddetail/final'/f'{a.detail_label or label}-t1-r{r}'
            cmd = [sys.executable, ROOT/'scripts/native_detail_batch.py', exe, global_dir, folder/'runs', geom,
                   '--threads', '8', '--jobs', '1', '--cases', *a.cases]
            failed|=record(folder, cmd, [exe, geom/'audit.py', ROOT/'scripts/native_detail.py',ROOT/'scripts/native_detail_batch.py'])!=0
        if failed:
            raise SystemExit(1)
    elif a.suite == 'seed-cache':
        path = RESULT/'update3Dablation'/f'{a.label or "seed-cache"}.json'
        save(path, dict(read(BASE), stages=[1]))
        for r in range(a.start_repeat,a.repeats+1):
            folder = RESULT/'update3Dablation'/f'{a.label or "seed-cache"}-r{r}'
            if bench(folder,a.binary.resolve(),path,a.cases):
                raise RuntimeError('Failed '+str(folder))
            replay(folder,a.cases)
    elif a.suite == 'seed-ablation':
        for r in range(a.start_repeat, a.repeats+1):
            for label, overrides in [('seed-reference', {}), ('seed-sites', {'enable_incremental_seed_sites': True}),
                                     ('seed-prim', {'enable_blocked_prim': True})]:
                config = dict(read(BASE), stages=[1], **overrides)
                label += '-'+a.label if a.label else ''
                path = RESULT/'update3Dablation'/f'{label}-r{r}.json'
                save(path, config)
                folder = RESULT/'update3Dablation'/f'{label}-r{r}'
                if bench(folder, a.binary.resolve(), path, a.cases):
                    raise RuntimeError('Failed '+str(folder))
                replay(folder, a.cases)
    elif a.suite in ('baseline', 'variant', 'formal', 'parallel', 'profile'):
        root = RESULT/('update3Dparallel' if a.suite == 'parallel' else 'update3Dprofile' if a.suite == 'profile'
                       else 'update3D/final' if a.suite == 'formal' else 'update3Dablation')
        for threads in (a.threads if a.suite == 'parallel' else [1]):
            for r in range(a.start_repeat, a.repeats+1):
                label = a.label or a.suite
                folder = root/f'{label}-t{threads}-r{r}'
                if bench(folder, a.binary.resolve(), a.options.resolve(), a.cases, threads, a.suite == 'profile'):
                    raise RuntimeError('Failed '+str(folder))
                replay(folder, a.cases)


if __name__ == '__main__':
    main()
