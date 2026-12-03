"""Statistics integrity tests; synthetic fixtures stay in temporary directories."""
import json
import csv
import io
from contextlib import redirect_stdout
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

sys.path.insert(0,str(Path(__file__).resolve().parents[2]/'scripts'))
import update3d_summary as summary

TEMP_BASE=Path(__file__).resolve().parent


class StatisticsIntegrity(unittest.TestCase):
    def test_generation_uses_one_observed_median_instance(self):
        with TemporaryDirectory(dir=TEMP_BASE,prefix='update3d-statistics-test-') as temp:
            root=Path(temp)/'synthetic-results'
            output=root/'summary'
            for repeat,seconds in ((1,10),(2,12),(3,14)):
                folder=root/'update3D/final'/f'validated-t1-r{repeat}'
                folder.mkdir(parents=True)
                (folder/'experiment.json').write_text(json.dumps({'status':'COMPLETED','kind':'SYNTHETIC_UNIT_TEST'}))
                for case in summary.CASES:
                    job=folder/'runs'/case
                    (job/'output').mkdir(parents=True)
                    (job/'process.json').write_text(json.dumps({'wall_seconds':seconds,'exit_code':0,'max_rss_kb':100}))
                    (job/'output/routing_statistics.json').write_text(json.dumps({
                        'inventory':{'global_nets':1},
                        'metrics':{'wire_um_by_die':[1,2],'wirelength_um':3,'via_count':4,'used_hbt':1,'wire_overflow':0},
                        'stages':[{'stage':i,'seconds':i,'routed_nets':1} for i in (1,2,3)]}))
                    (job/'ledger-replay.json').write_text(json.dumps({'unconnected_nets':0,'via_capacity_violations':0,
                        'hbt_violations':0,'max_wire_overflow_by_die':[0,0],'wire_um_by_die':[1,2],'via_by_die':[2,2],'hbt_count':1}))
            with patch.object(summary,'ROOT',root),patch.object(summary,'OUT',output),patch.object(summary,'write_report'),redirect_stdout(io.StringIO()):
                summary.generate()
            rows=json.loads((output/'global_routing_summary.json').read_text())
            self.assertTrue(all(row['Global RT']==12 and '-r2/' in row['Run'] for row in rows[:-1]))
            self.assertEqual(rows[-1]['Global RT'],84)
            stages=json.loads((output/'stage_runtime_summary.json').read_text())
            self.assertTrue(all(row['Stage1']+row['Stage2']+row['Stage3']+row['Other']==row['Total RT'] for row in stages))
            parallel=json.loads((output/'parallel_summary.json').read_text())
            serial_total=next(row for row in parallel if row['Benchmark']=='Total' and row['Threads']==1)
            self.assertEqual(serial_total['Speedup'],1)
            self.assertEqual(serial_total['Total RT'],84)

    def test_complete_generation_with_absent_data_is_explicit(self):
        with TemporaryDirectory(dir=TEMP_BASE,prefix='update3d-statistics-test-') as temp:
            root=Path(temp)/'synthetic-results'
            output=root/'summary'
            with patch.object(summary,'ROOT',root),patch.object(summary,'OUT',output),patch.object(summary,'write_report'),redirect_stdout(io.StringIO()):
                summary.generate()
            with (output/'global_routing_summary.csv').open() as stream:
                rows=list(csv.DictReader(stream))
            self.assertEqual([row['Benchmark'] for row in rows[:-1]],summary.CASES)
            self.assertTrue(all(row['Global RT']=='N/A' for row in rows))
            self.assertTrue(all(row['Status']=='NOT_RUN' for row in rows[:-1]))
            with (output/'parallel_summary.csv').open() as stream:
                rows=list(csv.DictReader(stream))
            self.assertEqual(len(rows),40)
            self.assertTrue(all(row['Total RT']=='N/A' for row in rows))

    def test_aggregate_speedup_uses_time_ratio_and_no_double_count(self):
        rows=[]
        for threads in (1,2,4,8,16):
            times=[100,200,100,100,100,100,100] if threads==1 else [100,50,50,50,50,50,50]
            for case,seconds in zip(summary.CASES,times):
                rows.append(dict(Benchmark=case,Threads=threads,Stage1=10,Stage2=20,Stage3=seconds-30,
                                 **{'Total RT':seconds,'Actual Workers':threads},WL=1,Via=1,HBT=1,Overflow=0,N=3,Status='PASSED'))
        result=summary.parallel_totals(rows)
        totals={r['Threads']:r for r in result if r['Benchmark']=='Total'}
        self.assertEqual(totals[1]['Total RT'],800)
        self.assertEqual(totals[1]['Speedup'],1)
        self.assertEqual(totals[2]['Total RT'],400)
        self.assertEqual(totals[2]['Speedup'],2)
        self.assertEqual(totals[2]['Efficiency'],100)
        self.assertEqual(summary.parallel_totals(result),result)

    def test_missing_samples_are_not_zero_filled_totals(self):
        totals=summary.parallel_totals([])
        self.assertTrue(all(r['Total RT'] is None and r['Status']=='INCOMPLETE_OR_FAILED' for r in totals))
        self.assertIsNone(summary.total_row([{'WL':2},{'WL':None}],['WL'])['WL'])

    def test_missing_output_is_not_an_equivalence_certificate(self):
        self.assertFalse(summary.matching_hashes(None,None))
        self.assertFalse(summary.matching_hashes('digest',None))
        self.assertTrue(summary.matching_hashes('digest','digest'))

    def detail_fixture(self,folder,batch_status,verified=None):
        job=folder/'runs/aes'
        job.mkdir(parents=True)
        (folder/'started.json').write_text(json.dumps({'kind':'SYNTHETIC_UNIT_TEST'}))
        (job/'report.json').write_text(json.dumps({'passed':True}))
        (folder/'runs/summary.tsv').write_text('benchmark\tstatus\naes\t'+batch_status+'\n')
        if verified is not None:
            (job/'verified_report.json').write_text(json.dumps({'passed':verified}))

    def test_preliminary_drc_report_requires_independent_conductor_replay(self):
        with TemporaryDirectory(dir=TEMP_BASE,prefix='update3d-statistics-test-') as temp:
            folder=Path(temp)
            self.detail_fixture(folder,'PASSED')
            self.assertNotEqual(summary.detailed_attempt(folder,'aes')['status'],'PASSED')

    def test_failed_postcheck_is_preserved(self):
        with TemporaryDirectory(dir=TEMP_BASE,prefix='update3d-statistics-test-') as temp:
            folder=Path(temp)
            self.detail_fixture(folder,'FAILED',False)
            self.assertEqual(summary.detailed_attempt(folder,'aes')['status'],'FAILED')

    def test_fully_checked_detail_report_passes(self):
        with TemporaryDirectory(dir=TEMP_BASE,prefix='update3d-statistics-test-') as temp:
            folder=Path(temp)
            self.detail_fixture(folder,'PASSED',True)
            self.assertEqual(summary.detailed_attempt(folder,'aes')['status'],'PASSED')


if __name__=='__main__':
    unittest.main()
