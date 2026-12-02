"""Summarize native JDAG experiments, including incomplete designs and validation failures."""
import argparse
import csv
import json
import math
import statistics
from collections import Counter
from datetime import datetime,timezone
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
from native_bench import CASES
from native_summary import detail_record
from native_check import check
from jdag_experiments import GLOBAL,DETAIL,ROOT,read,write,sha,verify_inputs

def tables(folder,name,rows,fields=None):
    folder.mkdir(parents=True,exist_ok=True)
    fields=fields or list(dict.fromkeys(k for row in rows for k in row))
    fixed=[{k:row.get(k) if row.get(k) is not None else 'N/A' for k in fields} for row in rows]
    for extension,delimiter in [('csv',','),('tsv','\t')]:
        with (folder/(name+'.'+extension)).open('w',newline='') as f:
            w=csv.DictWriter(f,fields,delimiter=delimiter,lineterminator='\n');w.writeheader();w.writerows(fixed)
    def line(values):return '| '+' | '.join(str(v).replace('|','\\|').replace('\n',' ') for v in values)+' |'
    (folder/(name+'.md')).write_text('\n'.join([line(fields),line(['---']*len(fields)),
                                   *(line(row[k] for k in fields) for row in fixed)])+'\n')
ERRORS=(OSError,ValueError,KeyError,TypeError,subprocess.CalledProcessError)
def global_row(base,case,replay,verify):
    job=base/case
    row=dict(benchmark=case,status='NOT_RUN',output_directory=str(job))
    process=job/'process.json'
    if not process.exists():
        if (job/'router.log').exists():row['status']='RUNNING'
        return row
    try:
        row.update(read(process))
        stats=read(job/'output/routing_statistics.json')
        metrics=stats.get('metrics') or {}
        row.update(stats);row.update(metrics)
        for key in ('inventory','metrics','algorithm','stages','fallback_reasons','layer_counts','paper_weight_units'):
            if isinstance(row.get(key),(dict,list)):row[key]=json.dumps(row[key],separators=(',',':'))
        row['router_seconds']=stats.get('routing_seconds')
        row['objective']=stats.get('total_objective')
        row['base_objective']=stats.get('base_objective')
        row['unrouted_nets']=stats.get('unrouted_nets',len(stats.get('unrouted_net_ids',[])))
        inventory=stats.get('inventory') or {}
        row['global_nets']=inventory.get('global_nets',row.get('global_nets'))
        row['real_pins']=inventory.get('real_pins',row.get('real_pins'))
        row['cross_die_nets']=inventory.get('cross_die_nets')
        if row['global_nets'] is not None and row['cross_die_nets'] is not None:
            row['local_nets']=row['global_nets']-row['cross_die_nets']
        row['input_sha256']='matched'
        if not metrics:return row
        config=read(job/'manifest.json')
        row.setdefault('thread_count',config.get('provenance',{}).get('requested_threads'))
        methods=job/'output/net_methods.tsv'
        if methods.exists():
            with methods.open() as stream:
                counts=Counter(r['method'] for r in csv.DictReader(stream,delimiter='\t'))
            if row['global_nets'] is not None and sum(counts.values())!=row['global_nets']:
                raise ValueError('Per-net methods do not cover the reported original inventory')
            row.update(joint_dp_stage1_nets=counts['joint_DP_stage1'],joint_dp_stage2_nets=counts['joint_DP_stage2'],
                       sparse_maze_nets=counts['sparse_maze'],unrouted_method_nets=counts['unrouted'],
                       local_edge_nets=counts['local_EDGE'],legacy_fallback_nets=counts['legacy_fallback'])
        weights=config['weights']
        row['paper_base_objective']=(weights['wire_um']*metrics['wirelength_um']+
            weights['via']*metrics['via_count']+weights['hbt']*metrics['used_hbt'])
        if 'overflow_penalty' in stats:
            row['paper_objective']=row['paper_base_objective']+stats['overflow_penalty']
        elif metrics.get('wire_overflow',0)<=1e-12 and metrics.get('via_capacity_overflow',0)<=1e-12:
            row['paper_objective']=row['paper_base_objective']
        else:row['paper_objective']=None
        ledger=job/'ledger-replay.json'
        if verify:
            material=['route_edges.tsv','hbt_assignment.tsv','components.jsonl','top.guide','bottom.guide','routing_statistics.json']
            if methods.exists():material.append('net_methods.tsv')
            fingerprints={name:sha(job/'output'/name) for name in material}
            proof=job/'verification-provenance.json'
            if proof.exists() and read(proof)['output_sha256']!=fingerprints:
                raise ValueError('Output fingerprints changed since the preserved independent proof')
            checked_at=datetime.now(timezone.utc).isoformat()
            with TemporaryDirectory(dir=job) as tmp:
                fresh=Path(tmp)/'ledger.json'
                cmd=[replay,job/'manifest.json',job/'output/route_edges.tsv',fresh]
                if stats['status'] in ('PARTIAL_ROUTE','ROUTED_WITH_OVERFLOW'):
                    cmd+=['--jdag-intermediate',job/'output/net_methods.tsv']
                log_path=job/'ledger-replay.log'
                if log_path.exists():log_path=job/('ledger-replay-check-'+datetime.now(timezone.utc).strftime('%Y%m%dT%H%M%S%f')+'.log')
                with log_path.open('x') as log:
                    subprocess.run(cmd,cwd=job,stdout=log,stderr=subprocess.STDOUT,check=True)
                if ledger.exists() and read(ledger)!=read(fresh):raise ValueError('Changed ledger replay')
                write(ledger,read(fresh))
            if row['unrouted_nets']==0:write(job/'tree-replay.json',check(job/'manifest.json',job/'output'))
            if not proof.exists():
                suite_receipt=base.with_name(base.name+'.process.json')
                write(proof,dict(checked_at=checked_at,manifest_sha256=sha(job/'manifest.json'),
                    output_sha256=fingerprints,replay_binary_sha256=sha(replay),
                    original_input_sha256=config.get('provenance',{}).get('input_sha256'),
                    suite_receipt=str(suite_receipt),suite_receipt_sha256=sha(suite_receipt) if suite_receipt.exists() else None,
                    ledger_sha256=sha(ledger),tree_sha256=sha(job/'tree-replay.json') if (job/'tree-replay.json').exists() else None))
        if ledger.exists():
            data=read(ledger)
            row.update(top_wirelength_um=data['wire_um_by_die'][0],bottom_wirelength_um=data['wire_um_by_die'][1],
                       top_vias=data['via_by_die'][0],bottom_vias=data['via_by_die'][1],
                       ledger_unconnected=data['unconnected_nets'],ledger_release_keys=data['resource_keys_after_release'],
                       via_capacity_violations=data['via_capacity_violations'],hbt_violations=data['hbt_violations'])
            physical=(data['unconnected_nets']==data['via_capacity_violations']==data['hbt_violations']==
                      data['resource_keys_after_release']==0 and max(data['max_wire_overflow_by_die'])<=1e-12)
            row['independent_check']='passed' if physical and (job/'tree-replay.json').exists() else 'partial_or_overflow'
            if stats['status']=='SUCCESS' and row['independent_check']!='passed':
                row.update(status='VERIFICATION_FAILED',reason='Claimed success failed independent resource/terminal replay')
        else:row['independent_check']='PENDING'
    except ERRORS as error:row.update(status='ERROR',reason=str(error))
    return row
METRICS=['wirelength_um','via_count','used_hbt','paper_objective','router_seconds']
GLOBAL_FIELDS=['benchmark','status','algorithm','git_commit','routing_mode','thread_count','global_nets','real_pins',
    'cross_die_nets','local_nets','routed_nets','unrouted_nets','legal_sites','top_wirelength_um','bottom_wirelength_um',
    'wirelength_um','via_count','used_hbt','wire_overflow','via_capacity_overflow','hbt_capacity_overflow',
    'max_overflow','illegal_edge_count','illegal_hbt_count','hbt_spacing_conflicts','base_objective',
    'overflow_penalty','total_objective','paper_base_objective','paper_objective','stage1_seconds','stage2_seconds','stage3_seconds','flute_seconds',
    'hbt_candidate_seconds','dag_build_seconds','joint_dp_seconds','backtrace_seconds','validation_seconds',
    'augmentation_seconds','maze_seconds','commit_seconds','router_seconds','wall_seconds','max_rss_kb',
    'dag_nodes','dag_edges','dag_streams','hbt_candidates_generated','hbt_candidates_expanded',
    'hbt_candidate_truncations','joint_dp_calls','joint_dp_success','joint_dp_failed','joint_dp_timeout',
    'joint_dp_committed','joint_dp_stage1_nets','joint_dp_stage2_nets','sparse_maze_nets','local_edge_nets',
    'legacy_fallback_nets','unrouted_method_nets',
    'joint_dp_states','joint_dp_interval_updates','joint_dp_proxy_cost','joint_dp_proxy_nets','physical_route_cost',
    'nonlocal_conflicts','conflict_resolve_attempts','stage2_iterations','stage3_maze_calls','fallback_net_count',
    'hbt_increased_net_count','hbt_decreased_net_count','hbt_unchanged_net_count','independent_check','output_directory','reason']
def comparison(folder,name,old,new,time_field='router_seconds'):
    output=[]
    metrics=METRICS[:-1]+[time_field]
    for a,b in zip(old,new):
        row=dict(benchmark=b['benchmark'],baseline_status=a['status'],new_status=b['status'])
        wire_good=all(isinstance(r.get('wire_overflow',0),(int,float)) and r.get('wire_overflow',0)<=1e-12 for r in (a,b))
        complete=(a.get('unrouted_nets')==b.get('unrouted_nets')==0 and wire_good and a.get('exit_code')==b.get('exit_code')==0
                  and a.get('status') in ('SUCCESS','FEASIBLE_FAST','FEASIBLE','PASSED')
                  and b.get('status') in ('SUCCESS','FEASIBLE_FAST','FEASIBLE','PASSED')
                  and a.get('independent_check','passed' if a.get('status')=='PASSED' else None)=='passed'
                  and b.get('independent_check','passed' if b.get('status')=='PASSED' else None)=='passed')
        for metric in metrics:
            x,y=a.get(metric),b.get(metric)
            row['old_'+metric]=x;row['new_'+metric]=y
            row[metric+'_change_pct']=(y-x)/x*100 if complete and x and y is not None else None
        for field in ['wire_overflow','via_capacity_overflow','hbt_capacity_overflow','unrouted_nets','max_rss_kb']:
            row[field]=b.get(field)
        row['status']='COMPARABLE_COMPLETE' if complete else 'INCOMPLETE_OR_DIFFERENT_COVERAGE'
        output.append(row)
    mean=dict(benchmark='ARITHMETIC_MEAN_COMPLETED_COMPARABLE')
    for metric in metrics:
        xs=[r[metric+'_change_pct'] for r in output if r[metric+'_change_pct'] is not None]
        mean[metric+'_change_pct']=sum(xs)/len(xs) if xs else None
    mean['status']='CASES='+str(sum(r['status']=='COMPARABLE_COMPLETE' for r in output))
    included=[r for r in output if r['status']=='COMPARABLE_COMPLETE']
    total=dict(benchmark='SUM_VERIFIED_COMPARABLE_CASES',status='CASES='+str(len(included)),
               included_cases=','.join(r['benchmark'] for r in included))
    ratios=[r['old_'+time_field]/r['new_'+time_field] for r in included
            if r.get('old_'+time_field) and r.get('new_'+time_field) and
            r['old_'+time_field]>0 and r['new_'+time_field]>0]
    total['geometric_mean_time_ratio_old_over_new']=math.exp(sum(map(math.log,ratios))/len(ratios)) if ratios else None
    for metric in metrics:
        if included and all(r['old_'+metric] is not None and r['new_'+metric] is not None for r in included):
            x=sum(r['old_'+metric] for r in included)
            y=sum(r['new_'+metric] for r in included)
            total['old_'+metric]=x;total['new_'+metric]=y
            total[metric+'_change_pct']=(y-x)/x*100 if x else None
    tables(folder,name,[*output,mean,total])
def main():
    p=argparse.ArgumentParser(description=__doc__)
    active=read(GLOBAL/'active-results.json') if (GLOBAL/'active-results.json').exists() else {}
    p.add_argument('--revision',default=active.get('revision','r2'))
    p.add_argument('--verify',action='store_true')
    p.add_argument('--global-dir',type=Path,default=Path(active.get('global_directory',GLOBAL/'final')))
    p.add_argument('--detail-dir',type=Path,default=Path(active.get('detail_directory',DETAIL/'final')))
    a=p.parse_args();a.global_dir=a.global_dir.resolve();a.detail_dir=a.detail_dir.resolve();verify_inputs()
    replay=(GLOBAL/'config'/a.revision/'native_replay').resolve()
    cases=[global_row(a.global_dir,c,replay,a.verify) for c in CASES]
    tables(GLOBAL/'summary','global_summary',cases,GLOBAL_FIELDS)
    versions={}
    for label in ['legacy-v3','legacy-v3-no-hbt-limit','h3d']:
        directory=GLOBAL/'baseline'/label
        if label=='h3d':
            h=[]
            for c in CASES:
                f=directory/c/'process.json'
                if f.exists():
                    r=read(f);r.update(benchmark=c)
                    if r.get('status') not in ('BLOCKED','ERROR'):
                        r.update(status='REFERENCE_METRIC_SCOPE',
                            reason='H3D normalized wire metric and HBT domain differ; physical WL comparison unavailable')
                    h.append(r)
                else:h.append(dict(benchmark=c,status='NOT_RUN'))
            versions[label]=h
        else:
            def needs_replay(case):
                job=directory/case;proofs=[job/'ledger-replay.json',job/'tree-replay.json']
                if not all(f.exists() for f in proofs):return a.verify
                last=min(f.stat().st_mtime for f in proofs)
                material=[job/'manifest.json',*(job/'output'/f for f in
                    ['route_edges.tsv','hbt_assignment.tsv','components.jsonl','top.guide','bottom.guide','routing_statistics.json'])]
                return a.verify and any(not f.exists() or f.stat().st_mtime>last for f in material)
            versions[label]=[global_row(directory,c,replay,needs_replay(c)) for c in CASES]
        tables(GLOBAL/'summary',label,versions[label],GLOBAL_FIELDS)
    for label,name in [('h3d','comparison_vs_h3d'),('legacy-v3','comparison_vs_v3'),
                       ('legacy-v3-no-hbt-limit','comparison_vs_v3_no_hbt_limit')]:
        comparison(GLOBAL/'summary',name,versions[label],cases)
        comparison(GLOBAL/'summary',name+'_wall',versions[label],cases,'wall_seconds')
    for label in ['legacy-v3','legacy-v3-no-hbt-limit']:
        matched=[global_row(GLOBAL/'baseline'/(label+'-budget240'),c,replay,a.verify) for c in CASES]
        comparison(GLOBAL/'summary','comparison_vs_'+label.replace('-','_')+'_budget240',matched,cases)
    detailed=[]
    detail_states={}
    state_table=a.detail_dir/'summary.tsv'
    if state_table.exists():
        with state_table.open() as stream:detail_states={r['benchmark']:r['status'] for r in csv.DictReader(stream,delimiter='\t')}
    for c in CASES:
        try:r=detail_record(a.detail_dir,c,a.global_dir,detail_states)
        except ERRORS as error:r=dict(benchmark=c,status='ERROR',reason=str(error))
        r.update(top_wirelength_um=r.get('top_wire_length_um'),bottom_wirelength_um=r.get('bottom_wire_length_um'),
                 total_wirelength_um=r.get('total_wire_length_um'),top_vias=r.get('top_via_count'),
                 bottom_vias=r.get('bottom_via_count'),total_vias=r.get('total_via_count'),
                 top_runtime_seconds=r.get('top_wall_seconds'),bottom_runtime_seconds=r.get('bottom_wall_seconds'),
                 sum_runtime_seconds=r.get('sum_wall_seconds'),wall_runtime_seconds=r.get('detail_wall_seconds'))
        detailed.append(r)
    tables(DETAIL/'summary','detail_summary',detailed)
    tables(DETAIL/'summary','detail_drc_summary',[{k:r.get(k) for k in ['benchmark','status','top_drc','bottom_drc',
            'total_drc','top_geometry','bottom_geometry','joint_connectivity']} for r in detailed])
    tables(DETAIL/'summary','detail_runtime_summary',[{k:r.get(k) for k in ['benchmark','status','top_wall_seconds',
            'bottom_wall_seconds','sum_wall_seconds','detail_wall_seconds','global_router_seconds']} for r in detailed])
    for label,name in [('h3d','comparison_vs_h3d'),('legacy-v3','comparison_vs_v3'),
                       ('legacy-v3-no-hbt-limit','comparison_vs_v3_no_hbt_limit')]:
        old=[];new=[]
        for c,newrow in zip(CASES,detailed):
            try:r=detail_record(DETAIL/'baseline'/label,c,GLOBAL/'baseline'/label,{})
            except ERRORS:r=dict(benchmark=c,status='NOT_RUN')
            for dest,source in [(old,r),(new,newrow)]:
                dest.append(dict(benchmark=c,status=source.get('status'),wirelength_um=source.get('total_wire_length_um'),
                     via_count=source.get('total_via_count'),used_hbt=source.get('hbt_count'),
                     router_seconds=source.get('detail_wall_seconds'),unrouted_nets=0 if source.get('status')=='PASSED' else None,
                     exit_code=0 if source.get('status')=='PASSED' else None))
        comparison(DETAIL/'summary',name,old,new)
    runs=[]
    for folder in sorted((GLOBAL/'ablation'/a.revision).glob('*')):
        if folder.is_dir():
            for c in CASES:runs.append(dict(variant=folder.name,**global_row(folder,c,replay,a.verify)))
    tables(GLOBAL/'summary','ablation_summary',runs or [dict(variant=None,benchmark=c,status='NOT_RUN') for c in CASES])
    profiles=[]
    files=[*(GLOBAL/'performance').glob('**/profile.json'),*(GLOBAL/'baseline').glob('**/profile.json')]
    for f in files:
        try:
            data=read(f)
            profiles.extend(dict(run=str(f.parent),module=k,**v) for k,v in data['modules'].items())
        except ERRORS as error:profiles.append(dict(run=str(f),status='PROFILE_READ_ERROR',reason=str(error)))
    for case in cases:
        for module in ['stage1_seconds','stage2_seconds','stage3_seconds','flute_seconds','dag_build_seconds',
                       'joint_dp_seconds','validation_seconds','maze_seconds','commit_seconds']:
            if case.get(module) is not None:
                profiles.append(dict(run=case['output_directory'],benchmark=case['benchmark'],module=module,
                                     wall_seconds=case[module],scope='inclusive; nested modules are not additive'))
    tables(GLOBAL/'summary','runtime_breakdown',profiles or [dict(status='NOT_RUN')])
    performance=[dict(benchmark=c,status='PENDING',reason='Controlled complete-run timing pending') for c in CASES]
    local=GLOBAL/'performance/local-dp-r3/summary.json'
    if local.exists():
        kernel=read(local)
        performance.append(dict(benchmark='LOCAL_RECURRENCE_ONLY',status='EQUIVALENCE_VERIFIED',**kernel,
             speedup=kernel['reference_median']/kernel['optimized_median']))
    sensitivities=[]
    for folder in sorted((GLOBAL/'sensitivity'/a.revision).glob('*')):
        if folder.is_dir():
            for c in CASES:sensitivities.append(dict(variant=folder.name,**global_row(folder,c,replay,a.verify)))
    tables(GLOBAL/'summary','sensitivity_summary',sensitivities or [dict(benchmark=c,status='NOT_RUN') for c in CASES])
    controlled=[]
    for case in CASES:
        folder=GLOBAL/'ablation'/('controlled-'+a.revision)/case
        for repeat in (1,2,3):
            file=folder/f'repeat-{repeat}.json'
            try:
                if not file.exists():
                    receipt=file.with_name(file.name+'.process.json')
                    state=read(receipt) if receipt.exists() else {}
                    controlled.append(dict(benchmark=case,repeat=repeat,
                        status='PROCESS_ERROR' if state.get('exit_code') else state.get('state','NOT_RUN'),
                        reason=state.get('reason'),source_file=str(file)))
                    continue
                data=read(file)
                for row in data['rows']:
                    controlled.append(dict(benchmark=case,repeat=data['repeat'],
                        source_connected_nets=data['source_connected_nets'],source_total_nets=data['source_total_nets'],
                        source_overflow_squared=data['source_overflow_squared'],source_file=str(file),**row))
            except ERRORS as error:
                controlled.append(dict(benchmark=case,repeat=repeat,status='REPORT_ERROR',reason=str(error),source_file=str(file)))
    tables(GLOBAL/'summary','controlled_dag_summary',controlled or [dict(benchmark=c,status='NOT_RUN') for c in CASES])
    paired={}
    for row in controlled:
        if row.get('status')=='PROXY_SOLVED':
            paired.setdefault((row['benchmark'],row.get('repeat'),row.get('net_id')),{})[row.get('variant')]=row
    for case in CASES:
        elapsed={}
        count=0
        for (benchmark,repeat,net),variants in paired.items():
            if benchmark!=case or not all(v in variants for v in ('reference','optimized')):continue
            ref,opt=variants['reference'],variants['optimized']
            if abs(ref['proxy']-opt['proxy'])>1e-9*(1+abs(ref['proxy'])):continue
            if not ref.get('physical_valid') or not opt.get('physical_valid'):continue
            count+=1
            values=elapsed.setdefault(repeat,[0.,0.]);values[0]+=ref['solve_seconds'];values[1]+=opt['solve_seconds']
        if elapsed:
            reference=statistics.median(t[0] for t in elapsed.values())
            optimized=statistics.median(t[1] for t in elapsed.values())
            performance[CASES.index(case)]=dict(benchmark=case,status='CONTROLLED_EQUAL_PROXY_COMPLETED_SUBSET',
                paired_problem_count=count,repeats=len(elapsed),reference_median_seconds=reference,
                optimized_median_seconds=optimized,speedup=reference/optimized if optimized else None,
                scope='sum of matched completed solver calls per repeat; graph build excluded; incomplete calls excluded')
    metadata=GLOBAL/'performance/immutable-coverage-r13'
    for file in sorted(metadata.glob('*/timing-summary.json')):
        performance.append(dict(benchmark=file.parent.name,status='FULL_DAG_PROXY_TRACE_IDENTICAL',**read(file),
            scope='whole frozen-problem process including import, DP and text export'))
    tables(GLOBAL/'summary','performance_regression',performance)
    tables(DETAIL/'summary','detail_ablation_summary',[dict(benchmark=c,status='NOT_RUN') for c in CASES])
    write(GLOBAL/'experiment_status.json',dict(cases={r['benchmark']:r['status'] for r in cases},
                 passed=sum(r.get('independent_check')=='passed' for r in cases)))
if __name__=='__main__':main()
