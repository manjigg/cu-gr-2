"""Export static paper figures from saved, verified experiment tables."""
import argparse
import csv
import hashlib
import io
import json
import math
import os
from pathlib import Path
import subprocess
os.environ.setdefault('MPLCONFIGDIR','/tmp/jdag-mpl')
import matplotlib
matplotlib.use('Agg')
import matplotlib.pyplot as plt
import numpy as np
ROOT=Path(__file__).resolve().parents[1]
GLOBAL=ROOT/'result-3/finalopt'
DETAIL=ROOT/'result-3/finaloptdetail'
CASES=['aes','tinyRocket','ethmac','mor1kx','jpegencode','ariane','bp']

def number(value):
    try:
        x=float(value)
        return x if math.isfinite(x) else float('nan')
    except (ValueError,TypeError):return float('nan')

def save(fig,directory,name):
    for fmt in ('pdf','svg','png'):fig.savefig(directory/(name+'.'+fmt),bbox_inches='tight',dpi=200)
    plt.close(fig)

def main():
    parser=argparse.ArgumentParser(description=__doc__);parser.add_argument('--revision',default='r12')
    args=parser.parse_args()
    files={
        'global':GLOBAL/'summary/global_summary.csv',
        'baseline':GLOBAL/'summary/legacy-v3.csv',
        'detail':DETAIL/'summary/detail_summary.csv',
        'baseline_detail':DETAIL/'baseline/legacy-v3/summary.tsv',
        'controlled':GLOBAL/'summary/controlled_dag_summary.csv',
        'ablation':GLOBAL/'summary/ablation_summary.csv',
        'sensitivity':GLOBAL/'summary/sensitivity_summary.csv'}
    for case in CASES:
        path=DETAIL/'baseline/legacy-v3'/case/'report.json'
        if path.exists():files['baseline_detail_report_'+case]=path
    raw={name:path.read_bytes() for name,path in files.items() if path.exists()}
    script_sha=hashlib.sha256(Path(__file__).read_bytes()).hexdigest()
    digest=hashlib.sha256(script_sha.encode()+b''.join(k.encode()+v for k,v in sorted(raw.items()))).hexdigest()[:12]
    directory=GLOBAL/'figures'/(args.revision+'-'+digest)
    if (directory/'provenance.json').exists():return
    directory.mkdir(parents=True,exist_ok=True);(directory/'data').mkdir(exist_ok=True)
    tables={};fingerprints={}
    for name,data in raw.items():
        (directory/'data'/(name+files[name].suffix)).write_bytes(data)
        fingerprints[str(files[name])]=hashlib.sha256(data).hexdigest()
        if files[name].suffix=='.json':continue
        tables[name]={r['benchmark']:r for r in csv.DictReader(io.StringIO(data.decode()),delimiter='\t' if files[name].suffix=='.tsv' else ',')
                      if r.get('benchmark') in CASES} if name not in ('controlled','ablation','sensitivity') else list(csv.DictReader(io.StringIO(data.decode())))
    generated=[];skipped=[]
    plt.rcParams.update({'font.size':10,'axes.spines.top':False,'axes.spines.right':False,'svg.fonttype':'none'})
    for family,oldkey,newkey in [('global','baseline','global'),('detail','baseline_detail','detail')]:
        old=tables.get(oldkey,{});new=tables.get(newkey,{})
        good=[]
        for case in CASES:
            a,b=old.get(case,{}),new.get(case,{})
            valid=(a.get('independent_check')==b.get('independent_check')=='passed') if family=='global' else a.get('status')==b.get('status')=='PASSED'
            good.append(valid)
        if not any(good):skipped.append(family+': no verified comparable results');continue
        fields=([('wirelength_um','wirelength_um','Global WL (um)'),('via_count','via_count','Global vias'),
                 ('used_hbt','used_hbt','HBT sites'),('wall_seconds','wall_seconds','Program wall time (s)')]
                if family=='global' else [('total_wirelength_um','total_wirelength_um','Detailed WL (um)'),
                 ('total_via_count','total_vias','Detailed vias'),('hbt_count','hbt_count','HBT sites'),
                 ('detail_wall_seconds','detail_wall_seconds','Detail wall time (s)')])
        if family=='detail':
            for case,row in old.items():
                a=number(row.get('top_wall_seconds'));b=number(row.get('bottom_wall_seconds'))
                # Actual wall time is absent from the batch TSV. Read its real report.
                report=raw.get('baseline_detail_report_'+case)
                if report:row['detail_wall_seconds']=json.loads(report).get('detail_wall_seconds')
        fig,axes=plt.subplots(2,2,figsize=(13,8));x=np.arange(len(CASES))
        for ax,(of,nf,label) in zip(axes.flat,fields):
            a=[number(old.get(c,{}).get(of)) if good[i] else np.nan for i,c in enumerate(CASES)]
            b=[number(new.get(c,{}).get(nf)) if good[i] else np.nan for i,c in enumerate(CASES)]
            ax.bar(x-.19,a,.38,label='V3',color='#4777AA');ax.bar(x+.19,b,.38,label='F2F-JDAG',color='#DD8844')
            ax.set_ylabel(label);ax.set_xticks(x);ax.set_xticklabels(CASES,rotation=35,ha='right');ax.grid(axis='y',alpha=.2)
            for i,valid in enumerate(good):
                if not valid:ax.text(i,.03,'N/A',transform=ax.get_xaxis_transform(),ha='center',color='gray')
        axes[0,0].legend();fig.suptitle(f'{family.capitalize()} results: verified complete cases {sum(good)}/7')
        fig.text(.5,.005,'Runtime is descriptive; original and JDAG main search budgets differ. Missing cases are not zeros.',ha='center',fontsize=8)
        fig.tight_layout(rect=(0,.03,1,.96));save(fig,directory,family+'_comparison');generated.append(family+'_comparison')
    actual=tables.get('global',{})
    runtime=[c for c in CASES if number(actual.get(c,{}).get('wall_seconds'))>0]
    if runtime:
        fig,ax=plt.subplots(figsize=(11,4));x=np.arange(len(runtime));bottom=np.zeros(len(runtime))
        for field,label in [('stage1_seconds','Stage 1'),('stage2_seconds','Stage 2'),('stage3_seconds','Stage 3')]:
            values=np.array([number(actual[c].get(field)) for c in runtime])
            ax.bar(x,values,bottom=bottom,label=label);bottom+=values
        residual=np.array([number(actual[c].get('wall_seconds')) for c in runtime])-bottom
        residual[residual<0]=np.nan
        ax.bar(x,residual,bottom=bottom,label='Import, initialization, output and other elapsed time',color='#AAAAAA')
        ax.set_xticks(x);ax.set_xticklabels(runtime,rotation=25,ha='right');ax.set_ylabel('Program elapsed seconds')
        ax.set_title('Actual inclusive stages; child profile times are not added again');ax.legend(fontsize=8)
        save(fig,directory,'runtime_stages');generated.append('runtime_stages')
    memory=[c for c in CASES if actual.get(c,{}).get('independent_check')=='passed' and
            tables.get('baseline',{}).get(c,{}).get('independent_check')=='passed']
    if memory:
        fig,ax=plt.subplots(figsize=(10,4));x=np.arange(len(memory))
        ax.bar(x-.18,[number(tables['baseline'][c].get('max_rss_kb'))/1024 for c in memory],.36,label='V3')
        ax.bar(x+.18,[number(actual[c].get('max_rss_kb'))/1024 for c in memory],.36,label='F2F-JDAG')
        ax.set_xticks(x);ax.set_xticklabels(memory,rotation=25,ha='right');ax.set_ylabel('Peak RSS (MiB)')
        ax.set_title('Verified complete designs');ax.legend();save(fig,directory,'peak_memory');generated.append('peak_memory')
    ablation=tables.get('ablation',[])
    variants=sorted({r.get('variant') for r in ablation if r.get('variant') and
                     r.get('independent_check')=='passed' and r.get('status')=='SUCCESS'})
    if variants:
        fig,axes=plt.subplots(2,2,figsize=(13,8));x=np.arange(len(CASES))
        for ax,(field,label) in zip(axes.flat,[('wirelength_um','Global WL (um)'),('via_count','Vias'),
                       ('used_hbt','HBT sites'),('wall_seconds','Program wall seconds')]):
            for variant in variants:
                by={r['benchmark']:r for r in ablation if r.get('variant')==variant and
                    r.get('independent_check')=='passed' and r.get('status')=='SUCCESS'}
                ax.plot(x,[number(by.get(c,{}).get(field)) for c in CASES],marker='o',label=variant)
            ax.plot(x,[number(actual.get(c,{}).get(field)) if actual.get(c,{}).get('independent_check')=='passed'
                       else np.nan for c in CASES],color='black',marker='s',label='full',linestyle='--')
            ax.set_xticks(x);ax.set_xticklabels(CASES,rotation=30,ha='right');ax.set_ylabel(label);ax.grid(alpha=.2)
        axes[0,0].legend(fontsize=8);fig.suptitle('Ablations: only complete verified runs; missing cases are gaps')
        fig.tight_layout();save(fig,directory,'ablation_quality_runtime');generated.append('ablation_quality_runtime')
    else:skipped.append('ablations: no complete verified variants yet')
    sensitivity=tables.get('sensitivity',[])
    for parameter in ['hbt','via','pitch','portal','rounds']:
        selected=[]
        for row in sensitivity:
            variant=row.get('variant','')
            if variant.startswith(parameter+'-') and row.get('independent_check')=='passed' and row.get('status')=='SUCCESS':
                selected.append((number(variant.split('-',1)[1]),row))
        if not selected:skipped.append('sensitivity '+parameter+': no complete verified runs');continue
        fig,axes=plt.subplots(2,2,figsize=(11,7))
        for ax,(field,label) in zip(axes.flat,[('wirelength_um','Global WL (um)'),('via_count','Vias'),
                           ('used_hbt','HBT sites'),('wall_seconds','Program wall seconds')]):
            for case in CASES:
                points=sorted((v,number(r.get(field))) for v,r in selected if r['benchmark']==case)
                if points:ax.plot([p[0] for p in points],[p[1] for p in points],marker='o',label=case)
            ax.set_xlabel(parameter+' (um for pitch; explicit configured value otherwise)');ax.set_ylabel(label);ax.grid(alpha=.2)
        axes[0,0].legend(fontsize=8)
        fig.suptitle('Observed sensitivity samples; no optimal-frontier claim'+
                     ('; minimum spacing fixed at 3 um' if parameter=='pitch' else ''))
        fig.tight_layout();save(fig,directory,'sensitivity_'+parameter);generated.append('sensitivity_'+parameter)
    controlled=tables.get('controlled',[])
    paired={}
    for row in controlled:
        if row.get('status')!='PROXY_SOLVED':continue
        paired.setdefault((row['benchmark'],row.get('net_id'),row.get('repeat')),{})[row.get('variant')]=row
    fig,ax=plt.subplots(figsize=(6,5));count=0;better=0
    for i,case in enumerate(CASES):
        xs=[];ys=[]
        for (c,net,repeat),variants in paired.items():
            if c!=case or 'sequential' not in variants or 'optimized' not in variants:continue
            x=number(variants['sequential'].get('proxy'));y=number(variants['optimized'].get('proxy'))
            if x>0 and y>0:xs.append(x);ys.append(y);count+=1;better+=y<x-1e-9*(1+abs(x))
        if xs:ax.scatter(xs,ys,s=18,alpha=.6,label=case)
    if count:
        lo,hi=ax.get_xlim();low,hig=ax.get_ylim();a=max(min(lo,low),.001);b=max(hi,hig)
        ax.plot([a,b],[a,b],color='gray',linestyle='--',linewidth=1);ax.set_xscale('log');ax.set_yscale('log')
        ax.set_xlabel('Sequential proxy cost');ax.set_ylabel('Joint DP proxy cost')
        ax.set_title(f'Fixed snapshots: {better}/{count} comparisons improve proxy (including repeats)')
        ax.legend(fontsize=8);ax.grid(alpha=.2);save(fig,directory,'controlled_joint_proxy');generated.append('controlled_joint_proxy')
    else:plt.close(fig);skipped.append('controlled proxy: experiments not completed')
    ratios={c:[] for c in CASES}
    for (case,net,repeat),variants in paired.items():
        if 'reference' in variants and 'optimized' in variants:
            a=number(variants['reference'].get('solve_seconds'));b=number(variants['optimized'].get('solve_seconds'))
            if a>0 and b>0:ratios[case].append(a/b)
    if any(ratios.values()):
        fig,ax=plt.subplots(figsize=(10,4))
        nonempty=[c for c in CASES if ratios[c]]
        ax.boxplot([ratios[c] for c in nonempty],labels=nonempty,showfliers=False)
        ax.axhline(1,color='gray',linestyle='--');ax.set_ylabel('Reference / optimized DP time')
        ax.set_title('Identical fixed candidate problems; complete solver calls only')
        ax.grid(axis='y',alpha=.2);save(fig,directory,'controlled_dp_speed');generated.append('controlled_dp_speed')
    flow='''digraph F2F {
graph [rankdir=TB, label="F2F-JDAG implemented flow (schematic)", labelloc=t];
node [shape=box,style="rounded,filled",fillcolor="#EAF1F8",fontname="DejaVu Sans"];
input [label="MultiDieDesign + DieTransform\\nreal pins and mapping ports"];
resources [label="Unified Wire / Via / HBT resource graph"];
initial [label="Stage 1: FLUTE XY skeleton\\nportal-embedded DAG + joint DP\\nsingle-die nets use its layer-only degeneration",fillcolor="#DCEFD9"];
dp [label="Scalar F(v,q,d,l)\\nlayer intervals + Die Mask\\ncompact backtrace",fillcolor="#DCEFD9"];
augment [label="Stage 2: resource-price negotiation\\nL/Z detours, Steiner positions, more portals\\nappend DAG candidates + same joint DP",fillcolor="#FFF0D2"];
maze [label="Stage 3: existing 3D Sparse Maze\\nonly failed / congested nets\\nread views and atomic resource transactions"];
validate [label="Physical normalization + real terminal checks\\nstrict final capacity and HBT legality"];
output [label="Guides / actual HBT assignment / physical edges"];
detail [label="OpenROAD on both dies\\ngeometry audit + joint connectivity"];
input -> resources -> initial -> augment -> maze -> validate -> output -> detail;
initial -> dp [style=dashed];augment -> dp [style=dashed];
}'''
    dot=directory/'algorithm_flow.dot';dot.write_text(flow)
    for fmt in ('pdf','svg','png'):subprocess.run(['dot','-T'+fmt,dot,'-o',directory/('algorithm_flow.'+fmt)],check=True)
    generated.append('algorithm_flow')
    (directory/'provenance.json').write_text(json.dumps(dict(source_sha256=fingerprints,plot_script_sha256=script_sha,
        matplotlib_version=matplotlib.__version__,generated=generated,skipped=skipped,
        scope='Quantitative charts use saved real tables; algorithm_flow is a schematic, not experimental data.'),indent=2)+'\n')
    (GLOBAL/'figures/index.json').write_text(json.dumps(dict(directory=str(directory),generated=generated),indent=2)+'\n')
if __name__=='__main__':main()
