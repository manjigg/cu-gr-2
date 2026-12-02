"""Exercise native portal DAG, DP, backtrace, physical checks and reverse ledger replay."""
import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
base=Path(__file__).resolve().parent
sys.path.insert(0,str(base.parents[1]/'scripts'))
from native_check import check
router=Path(sys.argv[1]).resolve()
with TemporaryDirectory() as tmp:
    out=Path(tmp)
    cfg=json.loads((base/'dual.json').read_text())
    for die in cfg['dies']:
        for key in ('lef','def'):die[key]=str((base/die[key]).resolve())
        die['via_capacity']=100
    for site in cfg['bonding']['sites']:site['layers']=[['metal7','metal7']]
    cfg.update(routing_mode='f2f_jdag',seed_seconds=20,stage_seconds=5,jdag_net_seconds=5,
               jdag_portal_width=4,jdag_iterations=2)
    def run(label,options,code=0):
        config=out/(label+'.json'); config.write_text(json.dumps(options))
        result=subprocess.run([router,'-native',config,'-output',out/label,'-threads','1'],
                              stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True)
        if result.returncode!=code: raise AssertionError(result.stdout)
        return config,out/label
    config,output=run('route',cfg)
    stats=json.loads((output/'routing_statistics.json').read_text())
    assert stats['status']=='SUCCESS' and stats['joint_dp_success']==2
    assert stats['joint_dp_states']>0 and stats['dag_streams']>0
    assert stats['fallback_net_count']==0 and stats['stage3_maze_calls']==0
    assert check(config,output)['original_pins']==4
    subprocess.run([router.with_name('native_replay'),config,output/'route_edges.tsv',out/'ledger.json'],
                   check=True,stdout=subprocess.DEVNULL)
    assert json.loads((out/'ledger.json').read_text())['resource_keys_after_release']==0
    subprocess.run([router.with_name('native_jdag_controls'),config,output/'route_edges.tsv',output/'net_methods.tsv',
                    out/'controls.json','2'],check=True,stdout=subprocess.DEVNULL)
    controlled=json.loads((out/'controls.json').read_text())
    assert controlled['complete_proxy_comparisons']==2 and controlled['resource_keys_after_release']==0
    _,second=run('repeat',cfg)
    assert (output/'route_edges.tsv').read_bytes()==(second/'route_edges.tsv').read_bytes()
    fixed=json.loads(json.dumps(cfg));fixed['bonding']['sites'][0]['fixed_net']=0
    fixed_config,fixed_output=run('fixed',fixed)
    assert check(fixed_config,fixed_output)['original_pins']==4
    import csv
    assignments=list(csv.DictReader((fixed_output/'hbt_assignment.tsv').open(),delimiter='\t'))
    assert any(int(row['site_id'])==0 and int(row['net_id'])==0 for row in assignments)
    impossible=json.loads(json.dumps(cfg))
    for index,d in enumerate(impossible['dies']):
        d['via_capacity']=1
        text=Path(d['def']).read_text().replace('+ LAYER metal2 (','+ LAYER metal1 (')
        synthetic=out/('blocked-'+str(index)+'.def');synthetic.write_text(text);d['def']=str(synthetic)
    impossible['stage_seconds']=2;impossible['jdag_net_seconds']=0.25
    _,limited=run('mandatory-via-conflict',impossible,2)
    limited_stats=json.loads((limited/'routing_statistics.json').read_text())
    assert limited_stats['status']=='ROUTED_WITH_OVERFLOW' and limited_stats['unrouted_nets']==0
    assert limited_stats['maze_group_attempts']>0 and limited_stats['maze_group_accepted']==0
    assert limited_stats['via_capacity_overflow']>0
    assert check(out/'mandatory-via-conflict.json',limited)['original_pins']==4
    three=json.loads(json.dumps(cfg))
    for index,d in enumerate(three['dies']):
        d['via_capacity']=1
        text=Path(d['def']).read_text()
        pin=next(line for line in text.splitlines() if line.startswith('- A + NET'))
        text=text.replace('PINS 2 ;','PINS 3 ;').replace('END PINS',pin.replace('- A + NET A','- C + NET C')+'\nEND PINS')
        text=text.replace('NETS 2 ;','NETS 3 ;').replace('END NETS','- C ( PIN C ) + USE SIGNAL ;\nEND NETS')
        synthetic=out/('three-'+str(index)+'.def');synthetic.write_text(text);d['def']=str(synthetic)
    three['mapping'].append(dict(top=dict(net='C'),bottom=dict(net='C')))
    three['bonding']['keepouts']=[];three['bonding']['sites'][2]['xy']=[3500,1500]
    three['jdag_maze_group_repair']=False
    three_config,three_output=run('strict-retirement',three)
    assert check(three_config,three_output)['original_pins']==6
    for label,extra in [('nonincrease',dict(prefer_hbt_nonincrease=True)),('budget',dict(hbt_budget=100)),
                        ('budget-mode',dict(optimization_mode='budgeted')),
                        ('parallel',dict(enable_parallel_maze=True))]:
        run(label,dict(cfg,**extra),1)
