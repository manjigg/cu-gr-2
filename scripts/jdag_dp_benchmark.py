"""Measure the verified reference and optimized local recurrence in the same Release process."""
import json
from pathlib import Path
import re
import statistics
import subprocess
from jdag_experiments import GLOBAL,ROOT,write,sha
from jdag_summary import tables

def main():
    binary=ROOT/'build-jdag/native_joint_dp_test'
    output=GLOBAL/'performance/local-dp-r3';output.mkdir(parents=True,exist_ok=False)
    rows=[]
    for i in range(3):
        result=subprocess.run(['taskset','-c','4',binary],capture_output=True,text=True,check=True)
        (output/(str(i+1)+'.log')).write_text(result.stdout+result.stderr)
        values={k:float(v) for k,v in re.findall(r'(\w+)=(\d+(?:\.\d+)?)',result.stdout)}
        if '500 independent complete enumerations passed' not in result.stdout:raise ValueError('Enumeration not passed')
        values.update(repeat=i+1,correctness='PASS',binary_sha256=sha(binary))
        values['speedup']=values['reference_seconds']/values['optimized_seconds'];rows.append(values)
    tables(output,'results',rows)
    write(output/'summary.json',dict(repeats=3,scope='local scalar recurrence only, both implementations in the same Release process',
        reference_median=statistics.median(r['reference_seconds'] for r in rows),
        optimized_median=statistics.median(r['optimized_seconds'] for r in rows),
        reference_min=min(r['reference_seconds'] for r in rows),reference_max=max(r['reference_seconds'] for r in rows),
        optimized_min=min(r['optimized_seconds'] for r in rows),optimized_max=max(r['optimized_seconds'] for r in rows),
        correctness='500 fixed-seed independent exhaustive cases per repeat'))
if __name__=='__main__':main()
