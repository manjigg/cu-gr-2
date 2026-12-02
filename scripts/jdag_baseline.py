"""Freeze and run V3 serial controls without modifying any historical branch."""
import hashlib
import json
from pathlib import Path
import subprocess
import sys
root=Path(__file__).resolve().parents[1]
out=root/'result-3/finalopt'
def sha(path):return hashlib.sha256(path.read_bytes()).hexdigest()
base=json.loads((root/'tests/native/new3d-options.json').read_text())
base.update(enable_parallel_maze=False,enable_adaptive_parallelism=False,enable_conflict_aware_batching=False)
binary=out/'baseline/build/route'
subprocess.run(['ctest','--test-dir',str(binary.parent),'--output-on-failure'],check=True)
for label,settings in [('legacy-v3',base),('legacy-v3-no-hbt-limit',dict(base,optimization_mode='joint',prefer_hbt_nonincrease=False))]:
    opts=out/'baseline'/(label+'.json')
    opts.write_text(json.dumps(settings,indent=2)+'\n')
    dest=out/'baseline'/label
    if dest.exists():
        raise RuntimeError('Preserve existing run '+str(dest))
    command=[sys.executable,str(root/'scripts/native_bench.py'),str(binary),str(root/'tests/native/benchmark-array.json'),
             str(dest),'--options',str(opts),'--threads','1','--jobs','1','--seed-seconds','1200','--stage-seconds','15','--master-seconds','15']
    with (out/'baseline'/(label+'.log')).open('w') as f:
        code=subprocess.run(command,stdout=f,stderr=subprocess.STDOUT).returncode
    (out/'baseline'/(label+'.process.json')).write_text(json.dumps(dict(command=command,exit_code=code,binary_sha256=sha(binary)),indent=2)+'\n')
