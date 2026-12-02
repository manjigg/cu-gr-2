"""Compare complete DAG descriptions and raw DP traces across metadata implementations."""
import argparse
import gzip
import json
from pathlib import Path
import shutil
import statistics
import subprocess
import time
from jdag_experiments import ROOT, GLOBAL, sha, write


def identical(first, second):
    with first.open('rb') as a, second.open('rb') as b:
        while True:
            left, right = a.read(1024 * 1024), b.read(1024 * 1024)
            if left != right:
                return False
            if not left:
                return True


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--reference', type=Path, default=GLOBAL/'config/r12/native_jdag_dag_snapshot')
    parser.add_argument('--optimized', type=Path, default=ROOT/'build-jdag/native_jdag_dag_snapshot')
    parser.add_argument('--repeats', type=int, default=3)
    args = parser.parse_args()
    if args.repeats < 1:
        parser.error('Positive repeat count required')
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=False)
    binaries = dict(reference=args.reference.resolve(), optimized=args.optimized.resolve())
    cases = [('interleaved', ROOT/'tests/native/clusters/interleaved.json', 0, 4),
             ('aes-73pin', GLOBAL/'final/aes/manifest.json', 11, 4)]
    provenance = dict(binary_sha256={k:sha(v) for k,v in binaries.items()},
                      input_sha256={str(m):sha(m) for _,m,_,_ in cases},
                      scope='Whole frozen-problem process, including import, DAG build, DP and identical text export; not isolated DAG time',
                      comparisons=[], status='RUNNING')
    write(output/'report.json', provenance)
    for label, manifest, net, width in cases:
        for expansion in (0, 1):
            folder = output/f'{label}-expansion{expansion}'
            folder.mkdir()
            rows = []
            for repeat in range(1, args.repeats+1):
                snapshots = {}
                for variant in (('reference','optimized') if repeat%2 else ('optimized','reference')):
                    stem = folder/f'{variant}-{repeat}'
                    snapshot = stem.with_suffix('.txt')
                    command = ['/usr/bin/time','-f','%e %M','-o',str(stem.with_suffix('.time')),
                               str(binaries[variant]), str(manifest), str(net), str(width), str(expansion), str(snapshot)]
                    begin = time.monotonic()
                    with stem.with_suffix('.log').open('x') as log:
                        code = subprocess.run(command, cwd=ROOT/'flute', stdout=log, stderr=subprocess.STDOUT).returncode
                    row = dict(variant=variant, repeat=repeat, exit_code=code,
                               wall_seconds=time.monotonic()-begin, command=command)
                    if code == 0:
                        row['max_rss_kb'] = int(stem.with_suffix('.time').read_text().split()[-1])
                        row['snapshot_sha256'] = sha(snapshot)
                        snapshots[variant] = snapshot
                    rows.append(row)
                same = len(snapshots)==2 and identical(snapshots['reference'], snapshots['optimized'])
                provenance['comparisons'].append(dict(case=label, expansion=expansion, repeat=repeat,
                                                       complete_graph_proxy_and_trace_identical=same, processes=rows[-2:]))
                write(output/'report.json', provenance)
                if not same:
                    raise RuntimeError('DAG identity comparison failed: '+str(folder))
                # Preserve the complete descriptions, with lossless compression.
                for snapshot in snapshots.values():
                    with snapshot.open('rb') as source, gzip.open(str(snapshot)+'.gz','xb') as target:
                        shutil.copyfileobj(source,target)
                    snapshot.unlink()
                print(label, expansion, repeat, 'IDENTICAL', flush=True)
            medians = {v:statistics.median(r['wall_seconds'] for r in rows if r['variant']==v) for v in binaries}
            write(folder/'timing-summary.json', dict(median_process_seconds=medians,
                  speedup=medians['reference']/medians['optimized'], measurements=rows))
    provenance['status']='PASS'
    write(output/'report.json', provenance)


if __name__=='__main__':
    main()
