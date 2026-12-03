"""Generate current-branch experiment tables from native output and replay JSON only."""
import argparse
import csv
import json
import hashlib
from pathlib import Path
import statistics
import subprocess

from native_bench import CASES

ROOT = Path(__file__).resolve().parents[1]/'result-3'
OUT = ROOT/'update3Dsummary'


def read(path):
    if not path.is_file():
        return None
    try:
        return json.loads(path.read_text())
    except json.JSONDecodeError:
        # A live child may not yet have closed its newly created JSON output.
        return None


def sha(path):
    if not path.is_file():
        return None
    digest=hashlib.sha256()
    with path.open('rb') as stream:
        for block in iter(lambda:stream.read(1048576),b''):
            digest.update(block)
    return digest.hexdigest()


def table(name, fields, rows, directory=None):
    if directory is None:
        directory=OUT
    directory.mkdir(parents=True, exist_ok=True)
    def display(v):
        if v is None:
            return 'N/A'
        return f'{v:.6f}' if isinstance(v, float) else str(v)
    with (directory/(name+'.csv')).open('w') as f:
        w = csv.writer(f)
        w.writerow(fields)
        w.writerows([[display(row.get(k)) for k in fields] for row in rows])
    text = '| '+' | '.join(fields)+' |\n| '+' | '.join(['---']*len(fields))+' |\n'
    text += ''.join('| '+' | '.join(display(row.get(k)).replace('|','\\|').replace('\n',' ') for k in fields)+' |\n' for row in rows)
    (directory/(name+'.md')).write_text(text)
    (directory/(name+'.json')).write_text(json.dumps(rows, indent=2)+'\n')
    return text


def observations(folder, case):
    job = folder/'runs'/case
    process = read(job/'process.json')
    stats = read(job/'output/routing_statistics.json')
    if not process or not stats:
        return None
    replay = read(job/'ledger-replay.json')
    return dict(path=str(job), process=process, stats=stats, replay=replay,
                experiment=read(folder/'experiment.json'))


def median_run(runs):
    if not runs:
        return None
    return sorted(runs, key=lambda r: (r['process']['wall_seconds'],r['path']))[len(runs)//2]


def series(pattern, root, case):
    return [o for folder in sorted(root.glob(pattern)) if (o := observations(folder,case)) is not None
            and o.get('experiment',{} ) and o['experiment'].get('status')=='COMPLETED']


def stages(o):
    return {s['stage']: s for s in o['stats'].get('stages',[])}


def actual_threads(o):
    return max([1]+[s.get('parallel_maze',{}).get('actual_workers',1) for s in stages(o).values()]+
               [s.get('local_optimizer',{}).get('workers',1) for s in stages(o).values() if s.get('local_optimizer')])


def legal(o):
    r=o['replay']
    return bool(r and o['process']['exit_code']==0 and not r['unconnected_nets'] and
                not r['via_capacity_violations'] and not r['hbt_violations'] and
                all(x<=1e-12 for x in r['max_wire_overflow_by_die']))


def total_row(rows, keys):
    return dict(Benchmark='Total', **{k:sum(r[k] for r in rows) if rows and all(r.get(k) is not None for r in rows) else None for k in keys})


def matching_hashes(a,b):
    return a is not None and b is not None and a==b


def parallel_totals(rows):
    measured=[r for r in rows if r['Benchmark']!='Total']
    serial=[r for r in measured if r['Threads']==1]
    reference=sum(r['Total RT'] for r in serial) if len(serial)==7 and all(r.get('Total RT') for r in serial) else None
    totals=[]
    fields=['Stage1','Stage2','Stage3','Total RT','WL','Via','HBT','Overflow']
    for threads in (1,2,4,8,16):
        subset=[r for r in measured if r['Threads']==threads]
        complete=len(subset)==7 and {r['Benchmark'] for r in subset}==set(CASES)
        total=total_row(subset,fields) if complete else dict(Benchmark='Total',**{k:None for k in fields})
        total['Threads']=threads
        if reference and total.get('Total RT'):
            total['Speedup']=reference/total['Total RT']
            total['Efficiency']=100*total['Speedup']/threads
        total['N']=min((r.get('N',0) for r in subset),default=0)
        workers=[r['Actual Workers'] for r in subset if r.get('Actual Workers') is not None]
        total['Actual Workers']=max(workers) if workers else None
        total['Status']='PASSED' if complete and total['N']>=3 and all(r.get('Status')=='PASSED' for r in subset) else 'INCOMPLETE_OR_FAILED'
        totals.append(total)
    return measured+totals


def batch_records(chosen):
    rows=[]
    for family,root,pattern in [('baseline',ROOT/'update3Dablation',chosen.get('baseline_pattern','baseline-t1-r*')),
                                ('formal',ROOT/'update3D/final',chosen['global_label']+'-t1-r*')]:
        for folder in sorted(root.glob(pattern)):
            samples=[observations(folder,case) for case in CASES]
            if not all(samples) or not all(s['experiment'] and s['experiment'].get('status')=='COMPLETED' for s in samples):
                continue
            values={f'Stage{i}':sum(stages(s)[i]['seconds'] for s in samples) for i in (1,2,3)}
            seconds=sum(s['process']['wall_seconds'] for s in samples)
            rows.append(dict(Family=family,Repeat=int(folder.name.rsplit('-r',1)[1]),**values,
                             **{'Total RT':seconds,'Other':seconds-sum(values.values())},
                             WL=sum(s['stats']['metrics']['wirelength_um'] for s in samples),
                             Via=sum(s['stats']['metrics']['via_count'] for s in samples),
                             HBT=sum(s['stats']['metrics']['used_hbt'] for s in samples),
                             Status='PASSED' if all(legal(s) for s in samples) else 'UNVERIFIED_OR_FAILED',Run=str(folder)))
    return rows


def detailed_attempt(folder,case):
    job=folder/'runs'/case
    report=read(job/'report.json')
    verified=read(job/'verified_report.json')
    batch=None
    summary=folder/'runs/summary.tsv'
    if summary.is_file():
        with summary.open() as stream:
            batch=next((r for r in csv.DictReader(stream,delimiter='\t') if r['benchmark']==case),None)
    finished=read(folder/'experiment.json')
    if batch and batch['status']=='PASSED' and report and report.get('passed') and verified and verified.get('passed'):
        status='PASSED'
    elif batch and batch['status'] not in ('PASSED','PENDING'):
        status=batch['status']
    elif finished and finished.get('exit_code'):
        status='PROCESS_ERROR_OR_VERIFICATION_FAILED'
    elif (folder/'started.json').is_file():
        status='RUNNING_OR_UNVERIFIED'
    else:
        status='NOT_RUN'
    return dict(path=str(job/'report.json'),report=report,verified_report=verified,batch=batch,status=status)


def generate():
    chosen=read(OUT/'selection.json') or dict(global_label='validated',parallel_label='parallel',
                                            profile_label='validated-profile',binary='route-validated',
                                            configuration='tests/native/update3d-options.json')
    archive={}
    summary_checks=read(ROOT/'update3Dablation/summary-evaluation-validation.json') or []
    summary_equal={(r['benchmark'],r['reuse'],r['repeat']):r['equal'] and r['resources_released'] for r in summary_checks}
    global_rows=[]; detail_rows=[]; stage_rows=[]; stat_rows=[]; repeat_rows=[]; parallel_rows=[]; profiles=[]; validations=[]
    detail_repeats=[];equivalence=[];paired=[];conflict_rows=[];stage_repeats=[]
    selected={}
    for case in CASES:
        runs=series(chosen['global_label']+'-t1-r*',ROOT/'update3D/final',case)
        archive[case]={'formal':runs}
        o=median_run(runs)
        selected[case]=o
        if not o:
            global_rows.append(dict(Benchmark=case,Status='NOT_RUN'))
            detail_rows.append(dict(Benchmark=case,Status='NOT_RUN'))
            stage_rows.append(dict(Benchmark=case))
            for stage in (1,2,3): stat_rows.append(dict(Benchmark=case,Stage=stage))
            for threads in (1,2,4,8,16): parallel_rows.append(dict(Benchmark=case,Threads=threads,Status='NOT_RUN'))
            detail_repeats.append(dict(Benchmark=case,N=0,Status='NOT_RUN'))
            continue
        m=o['stats'].get('metrics') or {}; r=o['replay'] or {}
        bydie=r.get('wire_um_by_die',m.get('wire_um_by_die',[None,None])); vias=r.get('via_by_die',[None,None])
        count=o['stats']['inventory']['global_nets']
        connected=stages(o).get(3,{}).get('routed_nets')
        row=dict(Benchmark=case,**{'Top WL':bydie[0],'Bottom WL':bydie[1],'Total WL':sum(bydie) if None not in bydie else None,
                 'Top Via':vias[0],'Bottom Via':vias[1],'Total Via':sum(vias) if None not in vias else None,
                 'HBT':r.get('hbt_count',m.get('used_hbt')),'Overflow':m.get('wire_overflow'),
                 'Global RT':o['process']['wall_seconds'],'布通率':100*connected/count if connected is not None else None,
                 'Threads':actual_threads(o),'Status':('PASSED' if len(runs)>=3 else 'PASSED_INCOMPLETE_REPEATS') if legal(o) else 'UNVERIFIED_OR_FAILED',
                 'Run':o['path'],'Runs':len(runs)})
        global_rows.append(row)
        for stage in (1,2,3):
            values=[stages(sample)[stage]['seconds'] for sample in runs]
            representative=sorted(runs,key=lambda sample:(stages(sample)[stage]['seconds'],sample['path']))[len(runs)//2]
            stage_repeats.append(dict(Benchmark=case,Stage=stage,N=len(values),Median=statistics.median(values),
                                      Min=min(values),Max=max(values),Representative=representative['path']))
        ss=stages(o)
        times={f'Stage{i}':ss.get(i,{}).get('seconds') for i in (1,2,3)}
        rt=row['Global RT']
        stage_rows.append(dict(Benchmark=case,**times,Other=rt-sum(times.values()),**{'Total RT':rt},
                              **{f'Stage{i}占比':100*times[f'Stage{i}']/rt for i in (1,2,3)},
                              **{'最耗时阶段':max(times,key=times.get)}))
        for stage,s in ss.items():
            stat_rows.append(dict(Benchmark=case,Stage=stage,**{'处理线网数':s.get('nets_attempted'),'完成线网数':s.get('candidate_nets_completed'),
                '接受线网数':s.get('accepted_nets'),'恢复线网数':s.get('restored_nets'),'超时线网数':s.get('candidate_net_timeouts'),
                '候选数量':s.get('pool_size'),'RT':s.get('seconds')}))
        details=[];attempts=[]
        for run in runs:
            folder=Path(run['path']).parent.parent.name
            folder=chosen.get('detail_label',chosen['global_label'])+folder[len(chosen['global_label']):]
            attempt=detailed_attempt(ROOT/'update3Ddetail/final'/folder,case)
            attempt.update(global_run=run['path'],hbt=(run['stats'].get('metrics') or {}).get('used_hbt'))
            attempts.append(attempt)
            if attempt['report']:
                details.append(attempt)
        details.sort(key=lambda item:(item['report'].get('detail_wall_seconds',float('inf')),item['path']))
        picked=details[len(details)//2] if details else None
        d=picked['report'] if picked else None
        dr=dict(Benchmark=case,Status='NOT_RUN',Run=picked['path'] if picked else None)
        attempt_failed=any(item['status'] not in ('PASSED','NOT_RUN','RUNNING_OR_UNVERIFIED') for item in attempts)
        complete=len(attempts)==3 and all(item['status']=='PASSED' for item in attempts)
        if attempt_failed:
            dr['Status']='FAILED'
        elif any(item['status']!='NOT_RUN' for item in attempts):
            dr['Status']='PASSED' if complete else 'INCOMPLETE_OR_UNVERIFIED'
        if d:
            top=d.get('top',{});bottom=d.get('bottom',{})
            dr.update({'Top WL':top.get('wirelength_um'),'Bottom WL':bottom.get('wirelength_um'),
                       'Top Via':top.get('via_count'),'Bottom Via':bottom.get('via_count'),'HBT':picked['hbt'],
                       'Top DRC':top.get('drc'),'Bottom DRC':bottom.get('drc'),
                       'Top RT':top.get('wall_seconds'),'Bottom RT':bottom.get('wall_seconds'),
                       'Wall RT':d.get('detail_wall_seconds'),'布通率':100 if picked['status']=='PASSED' else None})
            if not d.get('passed'):
                dr['Status']='FAILED'
            for suffix in ('WL','Via','DRC','RT'):
                pair=[dr.get(side+' '+suffix) for side in ('Top','Bottom')]
                dr['Total '+suffix]=sum(pair) if None not in pair else None
        detail_rows.append(dr)
        archive[case]['selected_run']=o['path']
        archive[case]['selected_detail']=d
        archive[case]['detail_runs']=details
        archive[case]['detail_attempts']=attempts
        if details:
            values=[item['report']['detail_wall_seconds'] for item in details if item['report'].get('detail_wall_seconds') is not None]
            detail_repeats.append(dict(Benchmark=case,N=len(values),Median=statistics.median(values) if values else None,
                                       Min=min(values) if values else None,Max=max(values) if values else None,
                                       Representative=picked['path'],GlobalRun=picked['global_run'],
                                       Status='PASSED' if complete else 'FAILED' if attempt_failed else 'INCOMPLETE_OR_UNVERIFIED'))
        else:
            detail_repeats.append(dict(Benchmark=case,N=0,Status=dr['Status']))
        for family,pattern,base in [('baseline',chosen.get('baseline_pattern','baseline-t1-r*'),ROOT/'update3Dablation'),
                                    ('formal',chosen['global_label']+'-t1-r*',ROOT/'update3D/final')]:
            samples=series(pattern,base,case)
            if family=='baseline':
                archive[case]['baseline']=samples
            if samples:
                values=[s['process']['wall_seconds'] for s in samples]
                repeat_rows.append(dict(Benchmark=case,Family=family,N=len(values),Median=statistics.median(values),Min=min(values),Max=max(values),
                                        Representative=median_run(samples)['path']))
        for threads in (1,2,4,8,16):
            samples=runs if threads==1 else series(chosen['parallel_label']+f'*-t{threads}-r*',ROOT/'update3Dparallel',case)
            p=median_run(samples)
            pr=dict(Benchmark=case,Threads=threads,Status='NOT_RUN')
            if p:
                s=stages(p); pm=p['stats'].get('metrics') or {}
                rt=p['process']['wall_seconds'];base=statistics.median(x['process']['wall_seconds'] for x in runs)
                pr.update({**{f'Stage{i}':s.get(i,{}).get('seconds') for i in (1,2,3)},'Total RT':rt,'Speedup':base/rt,
                           'Efficiency':100*base/rt/threads,'WL':pm.get('wirelength_um'),'Via':pm.get('via_count'),'HBT':pm.get('used_hbt'),
                           'Overflow':pm.get('wire_overflow'),'Status':('PASSED' if len(samples)>=3 else 'PASSED_INCOMPLETE_REPEATS') if legal(p) else 'UNVERIFIED_OR_FAILED',
                           'Actual Workers':actual_threads(p),'N':len(samples),'Min':min(x['process']['wall_seconds'] for x in samples),
                           'Max':max(x['process']['wall_seconds'] for x in samples),'Run':p['path']})
            parallel_rows.append(pr)
            archive[case][f'threads-{threads}']=samples
    for case in CASES:
        for label,pattern in [('baseline','baseline-t1-r*'),('compact-reverted','compact-t1-r*'),
                              ('seed-reference','seed-reference-r*'),('incremental-seed','seed-sites-r*'),
                              ('blocked-prim','seed-prim-r*'),('seed-query-cache','seed-cache-r*'),
                              ('summary-only','summary-only-t1-r*'),('rank-only','rank-only-t1-r*'),
                              ('paired-reference','paired-seed-False-r*'),('paired-summary-reuse','paired-seed-True-r*'),
                              ('conflict-reference','paired-conflict-False-r*'),('conflict-index','paired-conflict-True-r*')]:
            samples=series(pattern,ROOT/'update3Dablation',case)
            o=median_run(samples)
            vr=dict(Benchmark=case,优化项=label,是否保留='PENDING',原因='NOT_RUN')
            if o:
                m=o['stats'].get('metrics') or {}
                vr.update(WL=m.get('wirelength_um'),Via=m.get('via_count'),HBT=m.get('used_hbt'),RT=o['process']['wall_seconds'],
                          峰值内存=o['process'].get('max_rss_kb'),正确性验证='PASSED' if legal(o) else 'UNVERIFIED_OR_FAILED',
                          N=len(samples),Min=min(s['process']['wall_seconds'] for s in samples),Max=max(s['process']['wall_seconds'] for s in samples),Run=o['path'],
                          原因='Measured; decision in summary.md')
                if label=='compact-reverted': vr.update(是否保留='NO',原因='Seven-design three-repeat total runtime regression')
                if label=='baseline': vr.update(是否保留='REFERENCE',原因='Current-branch pre-change Release binary')
                if label in ('seed-query-cache','rank-only'): vr.update(是否保留='NO',原因='No stable end-to-end gain; implementation reverted')
                if label in ('incremental-seed','blocked-prim'): vr.update(是否保留='OFF',原因='Not established as a uniformly positive default')
            validations.append(vr)
        for repeat in (1,2,3):
            ref=observations(ROOT/'update3Dablation'/f'paired-seed-False-r{repeat}',case)
            opt=observations(ROOT/'update3Dablation'/f'paired-seed-True-r{repeat}',case)
            if not ref or not opt:
                continue
            files=('route_edges.tsv','top.guide','bottom.guide','hbt_assignment.tsv','components.jsonl')
            hashes={name:(sha(Path(ref['path'])/'output'/name),sha(Path(opt['path'])/'output'/name)) for name in files}
            matches={name:matching_hashes(a,b) for name,(a,b) in hashes.items()}
            metrics=('wirelength_um','via_count','used_hbt','base_objective_connected_routes','pool_size','routed_nets')
            stage_match=all(stages(ref)[1].get(k) is not None and stages(opt)[1].get(k) is not None and
                            stages(ref)[1][k]==stages(opt)[1][k] for k in metrics)
            equivalence.append(dict(Benchmark=case,Repeat=repeat,Status='PASSED' if all(matches.values()) and stage_match and legal(ref) and legal(opt) else 'MISMATCH_OR_UNVERIFIED',
                                    OutputHashesMatch=matches,OutputHashes=hashes,StageMetricsMatch=stage_match,Reference=ref['path'],Optimized=opt['path'],
                                    ReferenceStage1=stages(ref)[1]['seconds'],OptimizedStage1=stages(opt)[1]['seconds']))
        refs=series('paired-seed-False-r*',ROOT/'update3Dablation',case)
        opts=series('paired-seed-True-r*',ROOT/'update3Dablation',case)
        if refs and opts:
            before=statistics.median(stages(s)[1]['seconds'] for s in refs)
            after=statistics.median(stages(s)[1]['seconds'] for s in opts)
            related=[r for r in equivalence if r['Benchmark']==case]
            outputs_equal=len(related)==3 and all(r['Status']=='PASSED' for r in related)
            evaluations_equal=all(summary_equal.get((case,reuse,r),False) for reuse in (False,True) for r in (1,2,3))
            checked=len(refs)==3 and len(opts)==3 and all(legal(s) for s in refs+opts) and evaluations_equal
            paired.append(dict(Benchmark=case,ReferenceStage1=before,OptimizedStage1=after,GainPercent=100*(before-after)/before,
                               ReferenceN=len(refs),OptimizedN=len(opts),ReferenceMin=min(stages(s)[1]['seconds'] for s in refs),
                               ReferenceMax=max(stages(s)[1]['seconds'] for s in refs),OptimizedMin=min(stages(s)[1]['seconds'] for s in opts),
                               OptimizedMax=max(stages(s)[1]['seconds'] for s in opts),
                               EvaluationIdentical=evaluations_equal,OutputIdentical=outputs_equal,
                               Status=('PASSED' if outputs_equal else 'PASSED_EVALUATION_OUTPUT_DIFFERS') if checked else 'INCOMPLETE_OR_FAILED'))
        refs=series('paired-conflict-False-r*',ROOT/'update3Dablation',case)
        opts=series('paired-conflict-True-r*',ROOT/'update3Dablation',case)
        cr=dict(Benchmark=case,Status='NOT_RUN')
        if refs and opts:
            for label,samples in [('Reference',refs),('Indexed',opts)]:
                cr[label+'Build']=statistics.median(stages(s)[2]['local_optimizer']['group_build_seconds'] for s in samples)
                cr[label+'Stage2']=statistics.median(stages(s)[2]['seconds'] for s in samples)
                cr[label+'Global']=statistics.median(s['process']['wall_seconds'] for s in samples)
                cr[label+'RSS']=statistics.median(float(s['process']['max_rss_kb']) for s in samples)
                cr[label+'N']=len(samples)
                cr[label+'Min']=min(s['process']['wall_seconds'] for s in samples)
                cr[label+'Max']=max(s['process']['wall_seconds'] for s in samples)
            cr['BuildGainPercent']=100*(cr['ReferenceBuild']-cr['IndexedBuild'])/cr['ReferenceBuild']
            cr['GlobalGainPercent']=100*(cr['ReferenceGlobal']-cr['IndexedGlobal'])/cr['ReferenceGlobal']
            cr['Status']='PASSED' if len(refs)==3 and len(opts)==3 and all(legal(s) for s in refs+opts) else 'INCOMPLETE_OR_FAILED'
        conflict_rows.append(cr)
        for variant,folder in [('baseline',ROOT/'update3Dprofile/baseline'/case),
                               ('final',ROOT/'update3Dprofile'/(chosen['profile_label']+'-t1-r1')/'runs'/case)]:
            profile=read(folder/'profile.json')
            if profile:
                total=profile['modules']['total']['inclusive_seconds']
                exclusive=sum(value['exclusive_seconds'] for value in profile['modules'].values())
                if total<=0 or abs(exclusive-total)>1e-7*total:
                    raise ValueError('Invalid exclusive profiling partition in '+str(folder))
                for module,value in profile['modules'].items():
                    profiles.append(dict(Benchmark=case,Module=module,调用次数=value['calls'],**{'Inclusive RT':value['inclusive_seconds'],
                        'Exclusive RT':value['exclusive_seconds'],'独占耗时占比':100*value['exclusive_seconds']/total},Variant=variant,Source=str(folder/'profile.json'),Status='RECORDED'))
            else:
                process=read(folder/'process.json')
                profiles.append(dict(Benchmark=case,Module='N/A',Variant=variant,Source=str(folder/'profile.json'),
                                     Status='PROCESS_ERROR' if process and process.get('exit_code') else 'NOT_RUN_OR_INCOMPLETE'))
    gkeys=['Top WL','Bottom WL','Total WL','Top Via','Bottom Via','Total Via','HBT','Overflow','Global RT']
    global_rows.append(total_row(global_rows,gkeys))
    thread_values={r.get('Threads') for r in global_rows[:-1]}
    if len(thread_values)==1:
        global_rows[-1]['Threads']=next(iter(thread_values))
    if all(r.get('布通率')==100 for r in global_rows[:-1]): global_rows[-1]['布通率']=100
    global_rows[-1]['Status']='PASSED' if all(r.get('Status')=='PASSED' for r in global_rows[:-1]) else 'INCOMPLETE_OR_FAILED'
    dkeys=['Top WL','Bottom WL','Total WL','Top Via','Bottom Via','Total Via','HBT','Top DRC','Bottom DRC','Total DRC','Top RT','Bottom RT','Total RT','Wall RT']
    detail_rows.append(total_row(detail_rows,dkeys))
    if all(r.get('布通率')==100 for r in detail_rows[:-1]): detail_rows[-1]['布通率']=100
    detail_rows[-1]['Status']='PASSED' if all(r.get('Status')=='PASSED' for r in detail_rows[:-1]) else 'INCOMPLETE_OR_FAILED'
    st=total_row(stage_rows,['Stage1','Stage2','Stage3','Other','Total RT'])
    if st.get('Total RT'):
        for i in (1,2,3): st[f'Stage{i}占比']=100*st[f'Stage{i}']/st['Total RT']
        st['最耗时阶段']=max(('Stage1','Stage2','Stage3'),key=lambda k:st[k])
    stage_rows.append(st)
    for stage in (1,2,3):
        subset=[r for r in stat_rows if r['Stage']==stage]
        total=total_row(subset,['处理线网数','完成线网数','接受线网数','恢复线网数','超时线网数','候选数量','RT'])
        total['Stage']=stage
        stat_rows.append(total)
    parallel_rows=parallel_totals(parallel_rows)
    if paired:
        total=total_row(paired,['ReferenceStage1','OptimizedStage1'])
        if total.get('ReferenceStage1'):
            total['GainPercent']=100*(total['ReferenceStage1']-total['OptimizedStage1'])/total['ReferenceStage1']
        total['EvaluationIdentical']=len(paired)==7 and all(r['EvaluationIdentical'] for r in paired)
        total['OutputIdentical']=len(paired)==7 and all(r['OutputIdentical'] for r in paired)
        total['Status']='PASSED' if len(paired)==7 and all(r['Status'].startswith('PASSED') for r in paired) else 'INCOMPLETE_OR_FAILED'
        paired.append(total)
    for variant in sorted({r['Variant'] for r in profiles}):
        profile_rows=[r for r in profiles if r['Variant']==variant and r['Benchmark']!='Total']
        totals=[r['Inclusive RT'] for r in profile_rows if r['Module']=='total']
        if len(totals)!=7:
            continue
        denominator=sum(totals)
        for module in sorted({r['Module'] for r in profile_rows}):
            subset=[r for r in profile_rows if r['Module']==module]
            if len(subset)!=7:
                continue
            exclusive=sum(r['Exclusive RT'] for r in subset)
            profiles.append(dict(Benchmark='Total',Module=module,调用次数=sum(r['调用次数'] for r in subset),
                                 **{'Inclusive RT':sum(r['Inclusive RT'] for r in subset),'Exclusive RT':exclusive,
                                    '独占耗时占比':100*exclusive/denominator},Variant=variant,Status='AGGREGATED'))
    batches=batch_records(chosen)
    table('batch_runtime_summary',['Family','Repeat','Stage1','Stage2','Stage3','Other','Total RT','WL','Via','HBT','Status','Run'],batches)
    comparisons=[]
    for case in CASES:
        before=median_run(archive[case].get('baseline',[]));after=selected.get(case)
        row=dict(Benchmark=case,Status='NOT_RUN')
        if before and after:
            for prefix,sample in [('Before',before),('After',after)]:
                m=sample['stats'].get('metrics') or {}
                row.update({prefix+' WL':m.get('wirelength_um'),prefix+' Via':m.get('via_count'),prefix+' HBT':m.get('used_hbt'),
                            prefix+' Objective':stages(sample).get(3,{}).get('best_feasible'),prefix+' RT':sample['process']['wall_seconds'],
                            prefix+' Run':sample['path']})
            row['Status']='RESOURCE_CHECKED' if legal(before) and legal(after) else 'UNVERIFIED_OR_FAILED'
        comparisons.append(row)
    quantities=['WL','Via','HBT','Objective','RT']
    totals=total_row(comparisons,[prefix+' '+q for prefix in ('Before','After') for q in quantities])
    totals['Status']='RESOURCE_CHECKED' if all(r['Status']=='RESOURCE_CHECKED' for r in comparisons) else 'INCOMPLETE_OR_FAILED'
    comparisons.append(totals)
    for row in comparisons:
        for q in quantities:
            before=row.get('Before '+q);after=row.get('After '+q)
            row[q+' Delta Percent']=100*(after-before)/before if before is not None and after is not None and before!=0 else None
    fields=['Benchmark']
    for q in quantities:
        fields.extend(['Before '+q,'After '+q,q+' Delta Percent'])
    table('within_branch_quality_comparison',fields+['Status','Before Run','After Run'],comparisons)
    seed_supported=bool(paired and paired[-1]['Benchmark']=='Total' and paired[-1].get('GainPercent',0)>0 and paired[-1]['Status']=='PASSED')
    index_decision=read(ROOT/'update3Dablation/conflict-index-decision.json') or {}
    for row in validations:
        label=row['优化项']
        if label in ('compact-reverted','seed-query-cache','rank-only'):
            reason={'compact-reverted':'Seven-design three-repeat total runtime regression; source reverted',
                    'seed-query-cache':'No stable integrated benefit from full-query prefix caching; source reverted',
                    'rank-only':'No repeatable end-to-end gain from cached HBT rank sorting; source reverted'}[label]
            row.update(是否保留='NO',原因=reason)
        elif label in ('incremental-seed','blocked-prim'):
            row.update(是否保留='OFF',原因='Existing optional mechanism; no stable uniform default benefit established')
        elif label in ('baseline','seed-reference','paired-reference','conflict-reference'):
            row.update(是否保留='REFERENCE',原因='Unchanged/control path for the corresponding experiment')
        elif label=='summary-only':
            row.update(是否保留='SUPERSEDED',原因='Local-only prototype; replaced by local/cross-die summary reuse')
        elif label=='paired-summary-reuse':
            row.update(是否保留='YES' if seed_supported else 'PENDING',原因='Seven-design Stage 1 paired medians; per-run output differences are recorded separately')
        elif label=='conflict-index':
            row.update(是否保留='YES' if index_decision.get('retained') else 'PENDING',原因='Exact group/price verification plus paired build-time and total-time measurements')
        if not row.get('N'):
            row['正确性验证']='NOT_RUN'
    for label in dict.fromkeys(row['优化项'] for row in validations):
        subset=[row for row in validations if row['优化项']==label and row['Benchmark']!='Total']
        total=total_row(subset,['WL','Via','HBT','RT'])
        total['优化项']=label
        total['峰值内存']=max(float(row['峰值内存']) for row in subset) if all(row.get('峰值内存') is not None for row in subset) else None
        total['正确性验证']='PASSED' if all(row.get('正确性验证')=='PASSED' for row in subset) else 'INCOMPLETE_OR_UNVERIFIED'
        decisions={row['是否保留'] for row in subset}
        total['是否保留']=next(iter(decisions)) if len(decisions)==1 else 'SEE_CASES'
        total['原因']='Sum of seven representative observations; peak RSS is their maximum; missing observations remain N/A'
        validations.append(total)
    table('global_routing_summary',['Benchmark',*gkeys,'布通率','Threads','Status'],global_rows)
    table('detailed_routing_summary',['Benchmark',*dkeys,'布通率','Status'],detail_rows)
    table('stage_runtime_summary',['Benchmark','Stage1','Stage2','Stage3','Other','Total RT','Stage1占比','Stage2占比','Stage3占比','最耗时阶段'],stage_rows)
    table('stage_statistics_summary',['Benchmark','Stage','处理线网数','完成线网数','接受线网数','恢复线网数','超时线网数','候选数量','RT'],stat_rows)
    table('profile_summary',['Benchmark','Module','调用次数','Inclusive RT','Exclusive RT','独占耗时占比','Variant','Status','Source'],profiles)
    table('optimization_validation',['Benchmark','优化项','WL','Via','HBT','RT','峰值内存','正确性验证','是否保留','原因'],validations)
    table('parallel_summary',['Benchmark','Threads','Stage1','Stage2','Stage3','Total RT','Speedup','Efficiency','WL','Via','HBT','Overflow','Actual Workers','N','Min','Max','Status'],parallel_rows)
    table('timing_repeats',['Benchmark','Family','N','Median','Min','Max','Representative'],repeat_rows)
    table('stage_runtime_repeats',['Benchmark','Stage','N','Median','Min','Max','Representative'],stage_repeats)
    table('detailed_routing_repeats',['Benchmark','N','Median','Min','Max','Representative','GlobalRun','Status'],detail_repeats)
    table('seed_equivalence',['Benchmark','Repeat','Status','StageMetricsMatch','ReferenceStage1','OptimizedStage1','Reference','Optimized'],equivalence)
    table('paired_seed_runtime',['Benchmark','ReferenceStage1','OptimizedStage1','GainPercent','ReferenceN','OptimizedN','ReferenceMin','ReferenceMax','OptimizedMin','OptimizedMax','EvaluationIdentical','OutputIdentical','Status'],paired)
    table('paired_conflict_runtime',['Benchmark','ReferenceBuild','IndexedBuild','BuildGainPercent','ReferenceStage2','IndexedStage2','ReferenceGlobal','IndexedGlobal','GlobalGainPercent','ReferenceRSS','IndexedRSS','ReferenceN','IndexedN','ReferenceMin','ReferenceMax','IndexedMin','IndexedMax','Status'],conflict_rows)
    objective_checks=read(ROOT/'update3Dablation/summary-evaluation-validation.json') or []
    objective_rows=[dict(Benchmark=r['benchmark'],Reuse=r['reuse'],Repeat=r['repeat'],
                         **{'Recorded Objective':r['recorded_objective'],'Replayed Objective':r['replayed_objective']},
                         Status='PASSED' if r['equal'] and r['resources_released'] else 'FAILED',Source=r['replay']) for r in objective_checks]
    table('summary_evaluation_validation',['Benchmark','Reuse','Repeat','Recorded Objective','Replayed Objective','Status','Source'],objective_rows)
    (OUT/'raw_observations.json').write_text(json.dumps(archive,indent=2)+'\n')
    inventory=[]
    for base in ('update3Dablation','update3D/final','update3Dparallel','update3Dprofile','update3Ddetail/final'):
        for folder in sorted((ROOT/base).glob('*')):
            if not (folder/'started.json').is_file():
                continue
            finished=read(folder/'experiment.json') or read(folder/'aborted.json')
            inventory.append(dict(path=str(folder),status=finished.get('status') if finished else 'UNFINISHED_NOT_ACCEPTED',
                                  experiment=finished or read(folder/'started.json'),
                                  cases={case:dict(process=read(folder/'runs'/case/'process.json'),
                                                   detailed=read(folder/'runs'/case/'report.json')) for case in CASES}))
    (OUT/'experiment_inventory.json').write_text(json.dumps(inventory,indent=2)+'\n')
    for name,keys,rows in [('global_routing_summary',['Benchmark',*gkeys,'布通率','Threads','Status'],global_rows),
                           ('detailed_routing_summary',['Benchmark',*dkeys,'布通率','Status'],detail_rows)]:
        directory=ROOT/('update3D/summary' if name.startswith('global') else 'update3Ddetail/summary')
        table(name,keys,rows,directory)
    write_report(archive,global_rows,detail_rows,parallel_rows,repeat_rows,paired,chosen,batches)
    print((OUT/'timing_repeats.md').read_text())


def write_report(archive,global_rows,detail_rows,parallel_rows,repeats,paired,chosen,batches):
    repository=ROOT.parent
    commit=subprocess.check_output(['git','rev-parse','HEAD'],cwd=repository,text=True).strip()
    baseline=[r for r in repeats if r['Family']=='baseline']
    current=[r for r in repeats if r['Family']=='formal']
    old=sum(r['Median'] for r in baseline) if len(baseline)==7 else None
    new=sum(r['Median'] for r in current) if len(current)==7 else None
    gain=100*(old-new)/old if old and new else None
    pair_results=[]
    for repeat in (1,2,3):
        before=next((b for b in batches if b['Family']=='baseline' and b['Repeat']==repeat),None)
        after=next((b for b in batches if b['Family']=='formal' and b['Repeat']==repeat),None)
        if before and after:
            pair_results.append(dict(repeat=repeat,baseline_seconds=before['Total RT'],optimized_seconds=after['Total RT'],
                                     gain_percent=100*(before['Total RT']-after['Total RT'])/before['Total RT']))
    cache_path=ROOT/'update3Dablation/build/CMakeCache.txt'
    build={}
    if cache_path.is_file():
        wanted={'CMAKE_BUILD_TYPE','CMAKE_CXX_FLAGS','CMAKE_CXX_FLAGS_RELEASE','CUGR_NATIVE_3D','CUGR_DP_MEMORY_PROFILE','CUGR_STATIC_ROUTE'}
        for line in cache_path.read_text().splitlines():
            if ':' in line and '=' in line and line.split(':',1)[0] in wanted:
                build[line.split(':',1)[0]]=line.split('=',1)[1]
    objective_checks=read(ROOT/'update3Dablation/summary-evaluation-validation.json') or []
    complete_batches=[]
    for threads in (1,2,4,8,16):
        cohorts={}
        for case in CASES:
            for sample in archive[case].get(f'threads-{threads}',[]):
                folder=str(Path(sample['path']).parent.parent)
                cohorts.setdefault(folder,{})[case]=sample
        for folder,samples in cohorts.items():
            if set(samples)==set(CASES) and all(legal(s) for s in samples.values()):
                complete_batches.append(dict(threads=threads,seconds=sum(samples[c]['process']['wall_seconds'] for c in CASES),run=folder))
    serial_batches=[b for b in complete_batches if b['threads']==1]
    best_serial=min(serial_batches,key=lambda b:b['seconds']) if serial_batches else None
    best_parallel=min(complete_batches,key=lambda b:b['seconds']) if complete_batches else None
    index_note=('Stage 2 保留优化：`ConflictOptimizer::buildGroups<true>()` 用局部哈希表完成候选冲突资源成员查询，另存排序资源 ID；后续累加、union-find 分组、HBT 邻居处理和价格插入严格沿用原顺序。`enable_conflict_resource_index=false` 回退有序树实现；独立 Profile 通过 `verify_conflict_resource_index=true` 对同一次输入逐项比较两种实现的分组、争用数和资源价格，正式计时关闭该诊断。\n\n'
                if chosen['binary']=='route-conflict-index' else '本表当前仍选择冻结的摘要复用候选；新增 Stage 2 资源索引代码的验证结果未混入该候选的正式指标。\n\n')
    detail_count=sum(len(archive[c].get('detail_runs',[])) for c in CASES)
    parallel_complete=all(r.get('Status')=='PASSED' for r in parallel_rows if r['Benchmark']=='Total')
    status=dict(commit=commit,branch=subprocess.check_output(['git','branch','--show-current'],cwd=repository,text=True).strip(),
                global_runs=sum(len(archive[c]['formal']) for c in CASES),detail_runs=detail_count,
                global_quality_passed=global_rows[-1]['Status']=='PASSED' and all(legal(o) for c in CASES for o in archive[c]['formal']),
                detail_quality_passed=detail_count==21 and all(item['status']=='PASSED' for c in CASES for item in archive[c].get('detail_attempts',[])),
                parallel_complete=parallel_complete,baseline_sum_of_medians_seconds=old,current_sum_of_medians_seconds=new,
                overall_gain_percent=gain,overall_runtime_gain_demonstrated=gain is not None and gain>0,
                paired_seed=paired[-1] if paired and paired[-1]['Benchmark']=='Total' else None,
                paired_batches=pair_results,all_three_batches_faster=len(pair_results)==3 and all(p['gain_percent']>0 for p in pair_results),
                independent_summary_objective_observations=len(objective_checks),
                independent_summary_objectives_equal=len(objective_checks)==42 and all(r['equal'] and r['resources_released'] for r in objective_checks),
                best_single_thread_batch=best_serial,best_all_threads_batch=best_parallel,
                validated_binary_sha256=sha(ROOT/'update3Dablation'/chosen['binary']),
                baseline_binary_sha256=sha(ROOT/'update3Dablation/route-baseline'),
                configuration=str(repository/chosen['configuration']),selection=chosen,build_cache=build,
                compiler=subprocess.check_output(['c++','--version'],cwd=repository,text=True).splitlines()[0])
    (OUT/'experiment_status.json').write_text(json.dumps(status,indent=2)+'\n')
    sources={str(path.relative_to(repository)):sha(path) for path in (repository/'src/native').glob('*') if path.is_file()}
    (OUT/'source_sha256.json').write_text(json.dumps(sources,indent=2)+'\n')
    text=f'''# 当前分支运行时间优化实验总结

本文件由 `scripts/update3d_summary.py` 读取本次真实实验输出自动生成。

## 当前状态

- 分支：`{status['branch']}`；起点 commit：`{commit}`；代码为未提交工作区修改，逐次运行的 diff 和二进制散列在 `experiment.json`。
- 最终配置正式单线程运行：{status['global_runs']}/21；资源/连通性回放：{status['global_quality_passed']}。
- 1/2/4/8/16 线程三次实验完整性：{parallel_complete}。
- 已产生详细布线报告：{detail_count}/21；完整详细布线质量验收：{status['detail_quality_passed']}。
- 全局与详细质量分别验收；详细质量状态要求全部 21 份实际报告及独立几何/联合导体验证通过。

## 自动生成表格

所有下列表格均在本目录提供同名 `.csv`、`.md` 和 `.json`：

| 文件名 | 内容 |
| --- | --- |
| [global_routing_summary](global_routing_summary.md) | 总体布线质量与单线程运行时间 |
| [detailed_routing_summary](detailed_routing_summary.md) | 详细布线质量、DRC、累计与墙钟时间 |
| [stage_runtime_summary](stage_runtime_summary.md) | 三阶段及其他时间 |
| [stage_statistics_summary](stage_statistics_summary.md) | 原生阶段处理、接受、恢复与超时计数 |
| [profile_summary](profile_summary.md) | 独立 Profile 的 inclusive/exclusive 热点 |
| [optimization_validation](optimization_validation.md) | 单项测量、内存与保留/回退决定 |
| [parallel_summary](parallel_summary.md) | 1/2/4/8/16 线程效率 |

重复样本和原始来源见 `raw_observations.json`、`experiment_inventory.json`、`timing_repeats.*`、`detailed_routing_repeats.*`、`stage_runtime_repeats.*`。各运行命令、配置散列、commit 和状态在对应实验目录的 `started.json` / `experiment.json`。

## 代码和算法

{index_note}
- `PatternSearch::localSeed(PreparedRoute*)`、`initialCandidates(..., PreparedRoute*)`、`routeIncrementally()`：在初解验证时创建不可变资源摘要，容量检查后交给同一网的提交使用，避免再次计算需求、代价和连通性。局部树和跨 Die 初解均保留原构造、候选及并列决策。跨 Die 候选使用已经计算的同一代价选择首选摘要。
- `enable_seed_summary_reuse=false` 恢复原验证/提交路径。摘要只在一次初解到提交之间复用；外部占用仍在提交时检查。无跨资源价格更新缓存。
- `native_replay` 可独立从导出的真实单位边重建每网资源与代价，再按固定网序汇总目标；42 次初解开关对照的摘要目标验证见 `summary_evaluation_validation.*`，该验证安排在正式计时结束后，不计入 Global RT。
- `routeIncrementally()`：迷宫工作线程数为 1 时直接执行串行路径；新增的回归断言检查没有 worker Profile 调用。既有多线程线程池、冲突分批和自适应策略继续使用。
- 新的实验驱动、汇总脚本和 `tests/native/update3d-options.json` 记录输入、配置、命令、二进制 SHA256、commit、工作区差异及运行状态。初解路径/资源摘要等价性在 `tests/native/pattern.cpp` 验证。

## 已回退和未启用的方案

- 紧凑资源数组：完整容量/代价等价检查通过，但三次七设计正式运行总时间增加，已回退。原始结果 `update3Dablation/compact-t1-r*`。
- 三路 DP 并集：固定工作量中没有稳定收益，已回退；原始诊断 `update3Dablation/dp-fixed-work.json`。
- HBT 查询顺序前缀缓存、HBT 排名缓存：独立和集成结果未证实稳定端到端收益，源码均已回退。旧试验 `update3Dablation/seed-cache-r*`、`rank-only-t1-r*` 和 `update3D/final/formal-t1-r*` 不是最终配置。
- `enable_incremental_dp`：已有实现保留新增边差集，但共享资源命中后为了规范浮点求和会回退完整需求计算，且每标签持有 Demand，增加存活内存。既有开发说明指出其收益不足；本次没有直接开启，也没有复制开发另一个 DP。
- `enable_adaptive_beam` 会改变束宽（包括缩小），不符合本次等价加速约束，保持关闭。
- `enable_progressive_hbt_search` 改变 fast 候选范围/渐进退出行为，无法据几何下界证明多子树共享目标最优，保持关闭。
- `enable_incremental_seed_sites`、`enable_blocked_prim` 已独立测量。分块 Prim 的严格更新和 pin-ID 并列逻辑保留；各设计收益不一致，未纳入当前统一配置。
- 选择性重布线已有未布通/压力/跨 Die 优先级。现有几何下界未能证明足够多的旧解达到当前完整目标下界，故没有添加不安全跳过、候选裁剪或新的 HBT 数量限制。

## 计量口径

- 所有 WL 为 µm、时间为 s；峰值内存列为 `/usr/bin/time` 的 KiB。
- Global RT = `process.json.wall_seconds`，包含输入、三阶段布线和输出，不含独立资源回放、Profile 或详细布线。
- 正式全局代表运行按每设计三次墙钟时间排序选中位数实例；同一行质量、阶段时间和总时间来自该实例，实例路径及全部原始观察保存在 JSON。
- 阶段时间来自 `routing_statistics.json.stages[].seconds`；Other = Global RT - Stage1 - Stage2 - Stage3。阶段占比用同一 Global RT 为分母，Total 占比为累计时间比。
- 表三各阶段采用同一全局中位运行实例，使阶段与总时间可以相加；每阶段独立的三次中位数和范围另见 `stage_runtime_repeats.*`，不把不同实例的阶段最小值拼成总时间。
- 表四保留原生 `stages[]` 计数口径；Stage 2 的冲突分组统计另在 `local_optimizer` JSON 中，不把组数当作网数或把重复处理相加伪装成唯一网数。阶段预算及单网搜索超时见原始状态和计数，不等同于整体未布通。
- 全局 Top/Bottom WL、Via 从 C++ 账本回放得到；HBT 按物理站点 ID 计一次。容量回放使用原有 1e-12 数值容差，原始浮点溢出残差不会改写为零。
- 详细布线按冻结的原流程运行：每侧 OpenROAD {chosen.get('detail_threads',8)} 线程，两颗 Die 并行、Benchmark 串行，使用原有导出、几何审计和联合导体验证。Top/Bottom RT 来自 `report.json` 各侧 wall_seconds，Total RT 是二者之和，Wall RT 独立取 detail_wall_seconds（包含额外验证开销）；详细线程设置不混作 CUGR 单线程计时。
- 最初的 1 线程串行 Die 试跑保留在 `update3Ddetail/final/index-t1-r1` 并以 `aborted.json` 标记协议偏差，没有混入三轮正式详细计时；正式详细来源和原始命令见 `detail_protocol.json`。
- 详细表独立选择三次详细墙钟中位数实例；所有详细质量、HBT、两侧时间均来自该实例及其明确对应的全局运行，未从全局表拼接。逐次结果和范围见 `detailed_routing_repeats.*`。
- Threads 是请求线程数（全局单线程表的实际搜索线程为 1）；Actual Workers 为路由器调度器报告的峰值实际搜索 worker 数。保留内存自适应时，两者可能不同。
- Parallel Speedup = 当前候选单线程中位数 / 对应 p 线程中位数；Efficiency = Speedup / p ×100%。Total 用七设计中位数之和的比值，不对加速比取算术平均。
- 各表 Total 为逐设计代表运行之和，不能冒充某一整批七设计的实际最快时间；实际完整批次最佳值可用 `python3 scripts/update3d_summary.py --best` 单独读取。
- `within_branch_quality_comparison.*` 只比较当前分支优化前后的对应运行；WL/Via/HBT 和 C++ 原始加权目标的变化逐项列出，Delta Percent 为 (After-Before)/Before ×100%，不把资源合法性通过等同于所有质量数值相同。
- `batch_runtime_summary.*` 逐轮保存同一次七设计的实际时间和质量之和；`experiment_status.json.paired_batches` 保存三轮基线/优化配对，不拼接不同轮次的最小值。
- Profile 含高开销诊断，不参与正式计时；资源索引 Profile 还含同输入的双实现精确验证，其耗时不能当作正式加速时间。单项冲突构建时钟与峰值内存见 `paired_conflict_runtime.*`。
- Inclusive RT 不可跨模块相加；Exclusive RT 按每次 Profile 的完整总时间分区，脚本核验分区之和。Profile 的 Total 仅汇总七设计中同一个模块，独占占比按累计独占时间/累计总时间计算。
- 缺失值为 N/A，未运行/失败/未完成状态明确列出；中断的 16 线程第三轮保留，补跑存入 `parallel-retry-t16-r3`，不混作第四次有效重复。

## 实测总体时间结论

'''
    if gain is not None:
        text+=f'七设计逐项中位数之和：修改前 {old:.3f} s，当前候选 {new:.3f} s；改善率 {gain:.3f}%。\n\n'
        text+='当前数据证明了总体时间降低。\n\n' if gain>0 else '**当前数据尚未证明总体时间降低，不能宣称达到可重复总体加速的验收目标。**\n\n'
    if best_serial and best_parallel:
        text+=f"同一次完整七设计批次的单线程最佳值为 {best_serial['seconds']:.3f} s，来自 `{best_serial['run']}`；所有请求线程数中的最佳值为 {best_parallel['seconds']:.3f} s（请求 {best_parallel['threads']} 线程），来自 `{best_parallel['run']}`。这两个值不是逐设计最小值之和。\n\n"
    text+='初解开关交错重复的独立结果见 `paired_seed_runtime.*`；逐次物理边、Guide、HBT 分配和资源回放对照见 `seed_equivalence.*`。输出散列不同的记录没有被标为等价性通过；原流程有时间限制的站点回退，整批限时输出不能冒充逐位一致。摘要评价本身另用导出边的独立 C++ 重建目标校验。Stage 2 大多触及原阶段预算，局部算子变快可能增加探索量而非缩短墙钟，须连同候选数、质量和预算状态解读。\n\n'
    text+='''## 可重复执行命令

在仓库根目录执行，实验目录必须是全新目录（既有实验不覆盖）。

```bash
cmake -S src -B result-3/update3Dablation/reproduce-build -DCMAKE_BUILD_TYPE=Release -DCUGR_NATIVE_3D=ON -DBUILD_TESTING=ON -DCUGR_DP_MEMORY_PROFILE=OFF
cmake --build result-3/update3Dablation/reproduce-build -j 8
ctest --test-dir result-3/update3Dablation/reproduce-build --output-on-failure -j 1
python3 tests/native/test_update3d_summary.py
python3 scripts/update3d_experiments.py formal --label reproduce --binary result-3/update3Dablation/reproduce-build/route --options tests/native/update3d-options.json --repeats 3 --detach
python3 scripts/update3d_experiments.py parallel --label reproduce-parallel --binary result-3/update3Dablation/reproduce-build/route --options tests/native/update3d-options.json --repeats 3 --detach
python3 scripts/update3d_experiments.py detail --label reproduce --repeats 3 --detach
python3 scripts/update3d_experiments.py status
python3 scripts/update3d_summary.py
```

计时批次需要串行执行，不应同时启动上面的总体、并行和详细命令；`--detach` 的驱动 PID 和日志写在 update3Dsummary/driver-*.json。统计脚本的正式来源由 `selection.json` 明确指定；本次全局标签为 `index`、详细标签为 `index-drt8`。重现实验通过新目录中的原始 JSON 单独核查，不覆盖本次表格的观察源。
'''
    text=text.replace('tests/native/update3d-options.json',chosen['configuration'])
    (OUT/'summary.md').write_text(text)


def inspect():
    for case in CASES:
        print(case)
        for label,pattern in [('baseline','baseline-t1-r*'),('compact','compact-t1-r*'),('seed-ref','seed-reference-r*'),
                              ('seed-sites','seed-sites-r*'),('seed-prim','seed-prim-r*'),('seed-cache','seed-cache-r*'),
                              ('summary-only','summary-only-t1-r*'),('rank-only','rank-only-t1-r*'),('formal','formal-t1-r*'),
                              ('paired-reference','paired-seed-False-r*'),('paired-summary','paired-seed-True-r*'),
                              ('matched-reference','baseline-current-t1-r*'),('matched-index','index-t1-r*')]:
            samples=series(pattern,ROOT/('update3D/final' if label in ('formal','matched-index') else 'update3Dablation'),case)
            if samples:
                print(label,'n=',len(samples),'wall=',statistics.median(s['process']['wall_seconds'] for s in samples),
                      'stage1=',statistics.median(stages(s)[1]['seconds'] for s in samples),
                      'stage2=',statistics.median(stages(s).get(2,{}).get('seconds',0) for s in samples),
                      'stage3=',statistics.median(stages(s).get(3,{}).get('seconds',0) for s in samples),
                      'legal=',all(legal(s) for s in samples))


def best_runtime():
    batches=[]
    for root in ('update3Dablation','update3D/final','update3Dparallel'):
        for folder in sorted((ROOT/root).glob('*')):
            samples=[observations(folder,case) for case in CASES]
            if not all(samples):
                continue
            if not all(set(stages(s))=={1,2,3} and s['process']['exit_code']==0 and legal(s) for s in samples):
                continue
            experiment=samples[0]['experiment']
            if not experiment or experiment.get('status')!='COMPLETED':
                continue
            # One native_bench invocation sets these options for all seven cases.
            # Do not repeatedly decode the large physical HBT arrays just to
            # obtain two process-level flags.
            command=experiment['command']
            if '--profile' in command:
                continue
            threads=int(command[command.index('--threads')+1])
            batches.append(dict(path=str(folder),seconds=sum(s['process']['wall_seconds'] for s in samples),
                                requested_threads=threads,
                                actual_workers=[actual_threads(s) for s in samples],
                                per_case={c:s['process']['wall_seconds'] for c,s in zip(CASES,samples)},
                                replay_passed=all(legal(s) for s in samples)))
    for label,choices in [('single_thread',[b for b in batches if b['requested_threads']==1]),('all_threads',batches)]:
        print(label,json.dumps(sorted(choices,key=lambda b:b['seconds'])[:3],ensure_ascii=False,indent=2))


def audit():
    status=read(OUT/'experiment_status.json')
    raw=read(OUT/'raw_observations.json')
    names=['global_routing_summary','detailed_routing_summary','stage_runtime_summary','stage_statistics_summary',
           'profile_summary','optimization_validation','parallel_summary']
    checks={'required_tables_present':all((OUT/(name+suffix)).is_file() for name in names for suffix in ('.csv','.md','.json')),
            'global_single_thread_runs_21':status['global_runs']==21 and status['global_quality_passed'],
            'detailed_runs_21_passed':status['detail_runs']==21 and status['detail_quality_passed'],
            'all_requested_thread_repeats_complete':status['parallel_complete'],
            'all_three_paired_batches_faster':status['all_three_batches_faster'],
            'independent_objectives_42_equal':status['independent_summary_objectives_equal'],
            'release_without_memory_diagnostics':status['build_cache'].get('CMAKE_BUILD_TYPE')=='Release' and status['build_cache'].get('CUGR_DP_MEMORY_PROFILE')=='OFF'}
    for name in ('global_routing_summary','detailed_routing_summary'):
        rows=read(OUT/(name+'.json'))
        checks[name+'_case_order']=[r['Benchmark'] for r in rows]==CASES+['Total']
        checks[name+'_quality']=all(r['Status']=='PASSED' and r['布通率']==100 and abs(r['Total WL']-r['Top WL']-r['Bottom WL'])<1e-6
                                                   and r['Total Via']==r['Top Via']+r['Bottom Via'] for r in rows)
    detail=read(OUT/'detailed_routing_summary.json')
    checks['detailed_drc_and_timing']=all(r['Top DRC']==r['Bottom DRC']==r['Total DRC']==0
        and abs(r['Total RT']-r['Top RT']-r['Bottom RT'])<1e-6 and r['Wall RT']>=max(r['Top RT'],r['Bottom RT']) for r in detail)
    checks['all_105_global_resource_replays']=all(len(raw[c][f'threads-{p}'])==3 and all(legal(o) for o in raw[c][f'threads-{p}'])
                                                for c in CASES for p in (1,2,4,8,16))
    checks['true_serial_search_in_primary_runs']=all('parallel_maze' not in stages(o)[3] for c in CASES for o in raw[c]['formal'])
    parallel=read(OUT/'parallel_summary.json')
    totals={r['Threads']:r for r in parallel if r['Benchmark']=='Total'}
    checks['aggregate_parallel_ratios']=all(abs(r['Speedup']-totals[1]['Total RT']/r['Total RT'])<1e-12
        and abs(r['Efficiency']-100*r['Speedup']/p)<1e-10 for p,r in totals.items())
    protocol=read(ROOT.parent/'tests/native/benchmark-array.json')
    inputs=(ROOT.parent/'tests/native'/protocol['benchmarks']).resolve()
    checks['original_input_fingerprints']=all(sha(inputs/name)==digest for name,digest in protocol['input_sha256'].items())
    base=read(ROOT.parent/'tests/native/new3d-options.json');final=read(Path(status['configuration']))
    checks['original_algorithm_parameters_preserved']=all(final.get(k)==v for k,v in base.items())
    checks['formal_verification_diagnostics_off']=final.get('verify_conflict_resource_index') is False
    checks['frozen_binary_unchanged']=sha(ROOT/'update3Dablation'/status['selection']['binary'])==status['validated_binary_sha256']
    records=[dict(Check=k,Status='PASSED' if v else 'FAILED') for k,v in checks.items()]
    table('verification_report',['Check','Status'],records)
    print(json.dumps(checks,indent=2))
    if not all(checks.values()):
        raise SystemExit(1)


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--inspect',action='store_true')
    p.add_argument('--best',action='store_true')
    p.add_argument('--audit',action='store_true')
    a=p.parse_args()
    audit() if a.audit else best_runtime() if a.best else inspect() if a.inspect else generate()
