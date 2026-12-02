"""Follow experiment receipts and refresh reports; perform final verification only after all compute queues stop."""
import argparse
from datetime import datetime,timezone
from pathlib import Path
import subprocess
import sys
import time
from jdag_experiments import ROOT,GLOBAL,read,write,sha


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--revision',default='r13')
    p.add_argument('--watch',action='store_true')
    p.add_argument('--figure-python',type=Path,default=Path('/home/wanghh/miniconda3/envs/association/bin/python'))
    a=p.parse_args()
    last=None
    status=GLOBAL/'report-status.json'
    def run(arguments):subprocess.run(list(map(str,arguments)),check=True,cwd=ROOT)
    try:
        while True:
            campaign=read(GLOBAL/'campaign-status.json') if (GLOBAL/'campaign-status.json').exists() else {}
            studies=read(GLOBAL/'studies-status.json') if (GLOBAL/'studies-status.json').exists() else {}
            active=read(GLOBAL/'active-results.json') if (GLOBAL/'active-results.json').exists() else {}
            source=Path(active.get('global_directory',GLOBAL/'final'))
            completed=tuple((source/case/'process.json').stat().st_mtime_ns
                            if (source/case/'process.json').exists() else None
                            for case in ('aes','tinyRocket','ethmac','mor1kx','jpegencode','ariane','bp'))
            state=(campaign.get('revision'),campaign.get('phase'),studies.get('phase'),completed)
            done=(state[:2]==(a.revision,'COHORTS_FINISHED') and studies.get('phase')=='STUDIES_FINISHED'
                  and Path(studies.get('plan','')).name==a.revision+'-studies-plan.json')
            # Campaign owns summary writes while verifying and summarizing. Do not race it.
            stable=campaign.get('phase') not in ('FORMAL_GLOBAL_VERIFYING','SUMMARIZING')
            if state!=last and stable:
                run([sys.executable,ROOT/'scripts/jdag_summary.py','--revision',a.revision])
                run([sys.executable,ROOT/'scripts/jdag_report.py','--revision',a.revision])
                last=state
            write(status,dict(revision=a.revision,state='FINAL_VERIFYING' if done else 'WAITING_FOR_QUEUES',
                campaign=campaign,studies=studies,updated=datetime.now(timezone.utc).isoformat()))
            if done:
                if sha(ROOT/'build-jdag/route')!=read(GLOBAL/'config'/a.revision/'provenance.json')['binary_sha256']:
                    raise RuntimeError('Final tests would use a different main executable')
                test_log=GLOBAL/'unit-tests'/f'{a.revision}-final-ctest.log'
                if test_log.exists():
                    if '100% tests passed, 0 tests failed' not in test_log.read_text():
                        raise RuntimeError('Preserved incomplete or failed final CTest log')
                else:
                    with test_log.open('x') as log:
                        subprocess.run(['ctest','--test-dir',str(ROOT/'build-jdag'),'--output-on-failure'],
                                       check=True,cwd=ROOT,stdout=log,stderr=subprocess.STDOUT)
                run([sys.executable,ROOT/'scripts/jdag_summary.py','--revision',a.revision,'--verify'])
                run([sys.executable,ROOT/'scripts/jdag_report.py','--revision',a.revision])
                if not a.figure_python.exists():raise RuntimeError('Configured Matplotlib Python is unavailable')
                run([a.figure_python,ROOT/'scripts/jdag_figures.py','--revision',a.revision])
                write(status,dict(revision=a.revision,state='REPORTS_GENERATED',
                    note='Experiment outcomes remain individual PASS/FAIL/BLOCKED; not a blanket success declaration',
                    updated=datetime.now(timezone.utc).isoformat()))
                return
            for logfile in [GLOBAL/f'campaign-{a.revision}.log',GLOBAL/f'studies-{a.revision}-resumed.log']:
                if logfile.exists() and 'Traceback (most recent call last)' in logfile.read_text():
                    raise RuntimeError('Experiment queue stopped; inspect '+str(logfile))
            if not a.watch:return
            time.sleep(30)
    except BaseException as error:
        write(status,dict(revision=a.revision,state='REPORT_DRIVER_STOPPED',reason=repr(error),
              updated=datetime.now(timezone.utc).isoformat()))
        raise


if __name__=='__main__':main()
