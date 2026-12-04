# Performance optimization plan (post-final probe)

## Measured profile of the published final

| Benchmark | GR total | Stage1 | Stage2 (accepted) | Stage3 | DAG+DP | Maze | Guide |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| aes | 9.03 | 5.01 | 2.03 (0) | 2.23 | 6.93 | 1.72 | 0.65 |
| tinyRocket | 16.64 | 9.03 | 2.03 (0) | 6.17 | 10.85 | 4.97 | 1.30 |
| ethmac | 15.46 | 8.01 | 2.01 (10) | 6.12 | 9.71 | 4.72 | 1.48 |
| mor1kx | 53.29 | 25.04 | 6.04 (0) | 24.11 | 30.27 | 19.74 | 4.17 |
| jpegencode | 131.44 | 80.01 | 20.02 (15) | 38.20 | 94.87 | 29.09 | 9.90 |
| ariane | 153.42 | 70.01 | 20.05 (2) | 70.11 | 85.09 | 59.82 | 9.78 |
| bp | 717.16 | 400.04 | 80.08 (421) | 249.59 | 464.36 | 235.63 | 15.21 |

Key observations:

1. Stage 2 scans every net four times but accepts only 0-421 nets; it costs
   2-80 s. A worklist of unprepared/overflowed nets removes almost all of it.
2. Stage 1 is budget-limited and processes only 15-25% of nets on most designs;
   Stage 3's maze handles the rest. Halving Stage 1 and keeping Stage 3 budget
   preserves WL/HBT within 0.2% on the measured cases.
3. HPWL-ascending order can put a huge-fanout net first and consume the Stage 1
   budget. Pin-count-first order (`jdag_order=pin_hpwl`) lets cheap nets
   through; on bp it pushed the giant tail past the Stage 1 deadline, and
   Stage 3 could not recover those nets.  Parallel Stage 1 reaches the tail and
   fixes this without changing the candidate DAG.
4. Stage 3 on giant nets dominates ariane (70 s) and bp (250 s for ~5k nets).
   Parallelizing Stage 3 under strict capacity is counterproductive because
   stale HBT choices force serial retries; Stage 1 parallelism plus the
   original serial Stage 3 gave the best bp result.

## Measured fast-mode probe

Configuration: same weights (1/1/4/1/1) and portal widths (32/16), Stage 2
rounds 0, `jdag_order=pin_hpwl`, Stage 1 budgets about half, Stage 3 tuned.

| Benchmark | Final (s) | Fast (s) | Change | GR WL change | HBT change |
| --- | ---: | ---: | ---: | ---: | ---: |
| aes | 9.03 | 4.34 | -51.9% | +0.074% | -0.49% |
| tinyRocket | 16.64 | 8.76 | -47.4% | +0.165% | -0.15% |
| ethmac | 15.46 | 8.59 | -44.4% | +0.116% | -0.29% |
| mor1kx | 53.29 | 29.87 | -43.9% | +0.012% | -0.15% |
| jpegencode | 131.44 | 71.83 | -45.4% | +0.105% | -0.17% |
| ariane | 153.42 | 95.94 | -37.5% | +0.084% | -0.05% |
| bp (parallel Stage 1) | 717.16 | 355.97 | -50.4% | -0.010% | +0.06% |
| **Total** | **1,096.4** | **575.3** | **-47.5%** | | |

Detailed validation of the fast probes: aes, tinyRocket, ethmac, mor1kx and
jpegencode PASSED with DRC 0 and joint connectivity; detailed WL changed by
+0.072% / +0.284% / +0.096% / -0.006% / +0.137%, and HBT is below the final in
all five.  ariane and bp detailed runs are still in progress.

The bp result uses the implemented 8-thread parallel Stage 1 described below.
Serial Stage 1 at 200 s left ~5k expensive nets and Stage 3 could not finish
them; parallel Stage 1 processes 261k nets in 120 s against the same DAG/DP,
then the unchanged serial Stage 3 completes in 228 s with final-grade WL.

## Implemented: parallel batch Stage 1

`-threads N` now enables a batched Stage 1 (the `-threads 1` path is unchanged
and remains the reproducible formal path):

1. At a batch barrier, all workers read the same frozen resource view and
   compute the portal DAG, local Die-Layer-HBT DP, trace/normalize and
   `prepareRoute` for one net each.
2. The main thread commits the batch serially in net order under the existing
   transaction.  A candidate whose HBT site was taken by an earlier commit is
   recomputed against the live ledger.
3. Batch size defaults to `4 * threads` (`jdag_batch`).  Module timers are
   summed per worker; `global_routing_seconds` is wall time when threads > 1.

Measured effects:

* aes, 8 threads, Stage 1 budget scaled 4x down (0.625 s): WL +0.003% versus
  final, HBT identical, GR 3.12 s versus 9.03 s.
* aes, 8 threads, serial budget unchanged (2.5 s): Stage 1 routes 2.7x more
  nets under stale prices, WL +1.6%.  Budget scaling is mandatory.
* bp, 8 threads, 120 s Stage 1: 261k nets processed, Stage 3 serial 228 s,
  SUCCESS with WL -0.010% and HBT +0.06%; GR 356 s versus 717 s.

The same quarter-budget scaling was tested on the other serial-fast cases
(Stage 3 unchanged, `jdag_order=pin_hpwl`):

| Benchmark | Serial fast GR (s) | 8-thread GR (s) | WL vs final | HBT vs final |
| --- | ---: | ---: | ---: | --- |
| aes | 4.34 | 3.12 | +0.003% | 408 = 408 |
| tinyRocket | 8.76 | 7.23 | -0.001% | 1971 = 1971 |
| ethmac | 8.59 | 7.57 | +0.005% | 3834 vs 3835 |
| mor1kx | 29.87 | 28.20 | +0.0003% | 4714 = 4714 |
| jpegencode | 71.83 | 51.83 | -0.002% | 17476 = 17476 |
| ariane | 95.94 | 79.47 | +0.0004% | 15857 vs 15850 |
| bp | n/a (serial fast failed) | 355.97 | -0.010% | 17720 vs 17709 |

The uniform 8-thread total is 533.4 s versus 1,096.4 s (-51.3%), with every
case SUCCESS and zero unrouted/overflow.  The six newly routed cases are now
being validation-run through TritonRoute from
`result-3/paper4/uniform8`; the bp detailed run (same output) is already in
progress.

These are global-quality probes, not detailed-validated results.  They show
that the 8-thread policy can be made quality-neutral, but every new guide set
still needs its own TritonRoute validation.  The validated fast candidate
therefore keeps the six serial runs and uses parallel Stage 1 only for bp.

### Parallel Stage 3: implemented but off by default

Strict-capacity batches are much more sensitive to stale HBT choices.  On bp
the serial retry of conflicting candidates consumed the budget and left both
unrouted nets and overflow.  `jdag_parallel_stage3` defaults to false.

## Remaining opportunities

### A. Throughput-matched budget rule

The current fast table is per-design search limits.  Expressing the Stage 1
budget as a work quota (nets attempted) instead of wall seconds would make the
parallel and serial configurations directly comparable.  Until then, a
parallel budget must be chosen per design to match the serial work volume.

### B. Quality-neutral scheduler cleanup

Maintain a `pressured` worklist from Stage 1 failures and commit overflow
deltas, instead of rescanning every net in Stages 2/3.  Stage 2 is already
disabled in the fast table.

### C. Optional knobs

* `sparse_stride` 4 -> 8: faster maze; ariane probe at 55 s still had 21
  unrouted, so it is not sufficient alone.
* Portal width reduction: candidate-DAG cost scales with width; test only after
  A/B because it directly trades WL.
