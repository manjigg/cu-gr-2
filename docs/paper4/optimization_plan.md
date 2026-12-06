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
all five.  ariane also passes (detailed WL 3,101,586, +0.101%), and the bp
guide set from this parallel probe passes with detailed WL 4,446,095.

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

Metric note: the serial-fast column is the serial module sum (it omits the
ordering and any separately timed phase walls); the 8-thread column is wall
time.  On the router-wall metric the uniform total is 533.4 s versus 1,153.4 s
for the published final (-53.8%; the 1,096.4 s final figure in the profiling
table above is the serial module sum), with every case SUCCESS and zero
unrouted/overflow.  All seven cases have passed TritonRoute detailed
validation, including bp (DRC 0, joint connectivity passed, WL -0.023%).
The seven-case Q_norm is 0.8801 versus 0.8800 for the final, and the
provenance check passes.

The earlier serial-fast hybrid is superseded by the uniform candidate, but
its ariane guide set is legal: the seed-0 detail run completed with DRC 0,
joint connectivity passed and detailed WL 3,101,586 (+0.101% versus the final)
after 7,041 s of TritonRoute (286 top iterations).  An earlier status note
that called this run stalled referred to an intermediate 206-violation state
while the process was still optimizing.  The sequential single-thread
candidate reuses that report, and its bp_lp6 detail also passes (see the
single-thread section below).

### Parallel Stage 3: implemented but off by default

Strict-capacity batches are much more sensitive to stale HBT choices.  On bp
the serial retry of conflicting candidates consumed the budget and left both
unrouted nets and overflow.  `jdag_parallel_stage3` defaults to false.

## Single-thread tail analysis (bp)

The published bp run is 717 s: Stage 1 joint DP 400 s for 261k nets
(1.53 ms/net), Stage 2 80 s for 557 attempts, Stage 3 maze 250 s for 5,043
nets (49.5 ms/net).  The last ~5k nets are the largest fanout nets; the
wall-clock Stage 1 limit lands inside that tail, so those nets never receive
a DAG route and the strict maze must handle them at 40-50 ms each.  The same
physical tail is paid twice: once by the DP budget it exhausts, once by the
maze.

Module counters confirm the DP is allocation-heavy: 64.1M DP calls for 261k
nets (246 calls/net), with 146 s in DAG construction and 319 s in the local
DP.  The maze is cheap on easy nets (~0.2 ms on aes) and expensive only on
the tail.

Experiments (all single-thread).  The time column is `routing_wall_seconds`
(router entry through the final commit, excluding guide output and input
import), followed by `process_wall_seconds`:

| Experiment | Result | Routing wall / process (s) | WL vs final |
| --- | --- | ---: | ---: |
| pre-Stage-3 cross-die fallback, Stage 3 120 s | SUCCESS, 0 unrouted | 326.1 / 342.8 | +5.70% |
| same with single-die fallback enabled | SUCCESS, 0 unrouted | 310.7 / 327.2 | +5.69% |
| Stage 3 routes everything, 250 s | PARTIAL, 55 unrouted | 252.0 / 267.8 | n/a |
| local PatternRoute pass, then 20 s Stage 1 + 120 s Stage 3 | PARTIAL, 119 unrouted | 150.1 / 162.4 | n/a |
| local PatternRoute pass, then 60 s Stage 1 + 150 s Stage 3 | PARTIAL, 90 unrouted | 220.3 / 234.3 | n/a |
| local pass + 60 s Stage 1 + 250 s Stage 3 + 30 s fallback + 60 s repair | PARTIAL, 3 unrouted / 2 overflow | 382.2 / 399.7 | -1.13% (partial) |
| same, 16-pin fallback threshold and 90 s repair | PARTIAL, 2 unrouted | 389.1 / 404.0 | -0.92% (partial) |
| same, 2048-site fallback search (bp_lp6) | **SUCCESS, 0 unrouted / 0 overflow** | **330.6 / 346.5** | **-0.449%** |
| same + pre-Stage-3 fallback up to 40 pins (60 s) | PARTIAL, 8 unrouted | 386.6 / 401.9 | n/a (partial) |
| same, fallback window up to 100 pins (90 s) | SUCCESS, 0 unrouted | 397.3 / 412.4 | -0.206% |
| same, window up to 200 pins (120 s), Stage 3 200 s | PARTIAL, 10 unrouted | 392.9 / 407.8 | n/a |
| serial pin_hpwl 200 s + Stage 3 250 s (old) | PARTIAL, 12 unrouted | n/a / 485.6 | n/a |

The pre-Stage-3 fallback alone makes a complete run possible, but the 325
giant cross-die nets routed by the single-portal PatternRoute contribute
2.0M um (44% of total WL), which is the entire +5.7%.  The fallback is a
completeness guarantee, not a quality substitute for the joint DP on giant
nets.  The Stage 3-only run shows the maze can process 265k nets in 250 s
(0.94 ms/net) with only 55 failures, so a split that gives the joint DP only
the hardest few thousand nets and the maze the easy majority is the
promising direction.

The single-die PatternRoute fast path is much faster than either: 261,867
single-die nets in 7.3-8.5 s (about 0.03 ms/net).  The 3,615 cross-die nets
are the bottleneck: a 60 s Stage 1 reaches only 746 of them, and the
remaining cross-die nets cost ~53-85 ms each in Stage 3.  The selected
single-thread run (bp_lp6) uses the local pass for single-die nets, a 60 s
cross-die Stage 1, a 250 s strict Stage 3, a 16-pin post-fallback with a
2048-site search and strict repair.  It completes with zero unrouted and
zero overflow in **330.6 s router wall / 346.5 s process wall**; WL is
4.2406M versus the final 4.2597M (-0.449%) and HBT is 17,665 versus 17,709.
The two remaining nets in the previous run were rejected only by the
restricted fallback, not by the unified graph.

Single-thread bp is therefore under 400 s of router time with final-grade
WL/HBT.  The seven-case single-thread total is **575.9 s** (six serial-fast
routing walls, 245.3 s, plus bp 330.6 s), or **618.7 s** end-to-end process
wall, versus 1,153.4 s / 1,195.9 s for the published final (-50.1% /
-48.3% on the same metrics).

All seven single-thread cases have passed TritonRoute detailed validation
with DRC 0, joint connectivity passed and geometry passed; the provenance
check passes with 0 errors.  Detailed WL differs from the published final by
-0.238% to +0.284%, and HBT is below the final on every case (17,665 on bp).
The seven-case Q_norm is **0.8795** versus 0.8800 for the final.

### Timing-metric correction

`global_routing_seconds` on serial runs is a sum of flat module timers.  The
phases added later (local PatternRoute pass, pre-Stage-3 fallback) are timed
separately and are not part of that sum, so the serial module number
understates the true router wall.  For example bp_lp9 reports
`global_routing_seconds` 282.8 s while its router wall is 397.3 s: the 90 s
pre-pass and the 7.8 s local pass, plus ordering overhead, are outside the
module sum.  The router now also reports `routing_total_seconds` (wall from
router entry through the final commit, excluding guide output and input
import) and the tables above use it.  The earlier figures 307.2 / 296.4 /
282.8 s for the local/fallback variants were module sums and are superseded.

The previously recorded "40 pins, SUCCESS, 296.4 s GR, WL -0.29%, HBT
17,639" result has no preserved output artifact and is **UNVERIFIED**; the
preserved 40-pin run (bp_lp8) is PARTIAL with 8 unrouted nets.  The 100-pin
run (bp_lp9) is SUCCESS but at 397.3 s wall and WL -0.206%, both worse than
the no-pre-pass run bp_lp6, so the pre-pass is not used in the selected
single-thread candidate.

## Maze constant-factor optimization (v2 single-thread candidate)

The Stage 3 maze, not the search volume, was the remaining bottleneck: bp
expanded 21.5M nodes in 161.8 s (7.5 us per expansion), and jpeg / ariane /
mor1kx showed 4-6 us per expansion.  callgrind on aes attributed about 17%
of all instructions to `malloc`/`free`, plus red-black-tree inserts for the
per-net line sets and Boost R-tree node selection; the dense-label workspace
was already active only up to 400k nodes per design, so mor1kx (734k),
jpegencode (1.45M), ariane (2.25M) and bp (3.28M) fell back to an
`unordered_map` for every label access.

Four changes remove those constants without changing the search:

1. `jdag_maze_dense_nodes` (default 400000, candidate runs 4000000) lets the
   generation-stamped dense label array cover the large grids (about 150 MB
   per thread at bp).
2. `RoutingGraph` keeps a dense mirror of the `used` resource ledger,
   updated at every commit / replace / release, so `externalDemand` becomes
   an array read instead of a hash lookup.  `used_mirror_mismatches` reports
   0 on every measured run.
3. The maze's `connected` set uses generation flags, `targets` a small
   vector, `lines` sorted vectors, and `neighbors` a reused buffer, removing
   per-point/per-expansion allocations.  Membership semantics are unchanged.
4. The DP segment cache is an `unordered_map` instead of a red-black tree.

Sequential single-thread runs of the seven cases (`result-3/paper4/
singlefast_v2`, all `-threads 1`, Stage 1 budgets 2.0/3.5/3.0/9.0/30/22/45 s
and Stage 3 sized to finish):

| Benchmark | Router wall (s) | Process (s) | GR WL (um) | HBT | Stage 3 (s) |
| --- | ---: | ---: | ---: | ---: | ---: |
| aes | 3.87 | 4.41 | 132,892.2 | 406 | 1.6 |
| tinyRocket | 7.61 | 8.68 | 306,139.7 | 1,968 | 3.6 |
| ethmac | 7.86 | 9.11 | 373,127.0 | 3,824 | 4.1 |
| mor1kx | 26.37 | 30.01 | 1,269,260.3 | 4,707 | 15.4 |
| jpegencode | 58.61 | 66.92 | 2,372,724.8 | 17,446 | 24.4 |
| ariane | 67.50 | 76.34 | 2,912,603.4 | 15,842 | 40.5 |
| bp | 201.83 | 214.73 | 4,239,425.1 | 17,717 | 141.0 |
| **Total** | **373.7** | **410.2** | | | |

All runs are SUCCESS with zero unrouted nets, zero wire/via overflow and
zero ledger mismatches.  Versus the published final on the same metrics
(1,153.4 s router wall / 1,195.9 s process) the total is -67.6% / -65.7%.
bp alone drops from 330.6 s to 201.8 s, with Stage 3 250.2 -> 141.0 s and
maze 161.8 -> 129.6 s at 21.6M expansions (6.0 us per expansion).  Quality
is preserved: aes / tinyRocket / ethmac / mor1kx have the same GR WL and HBT
as the earlier fast runs; jpeg adds 23 um and ariane 36 um; bp has
4,239,425 um (-0.475% versus the final) and 17,717 HBT (+8 versus the final,
-27.1% versus H3D).

Detailed validation: all seven cases PASSED with DRC 0, joint connectivity
passed and geometry passed; the provenance check passes with 0 errors.
Detailed WL differs from the published final by -0.247% to +0.283% (bp
-0.247%, ariane +0.118%, jpegencode +0.125%, tinyRocket +0.283%).  The
seven-case Q_norm is **0.8796** versus 0.8800 for the final.  aes reuses the
validated fast report (identical guide/component hashes); the other six were
revalidated from the v2 guides in `result-3/paper4detail/singlefast_v2`.

## Stage 1 budget re-tune (bp, single thread)

The 45 s Stage 1 budget was inherited from the pre-optimization schedule,
when the strict maze cost 40-50 ms on the large nets and the joint DP had to
cover as many of them as possible.  After the maze constant-factor work the
crossover moved: 21.5M maze expansions now cost about 130 s, and the DP tail
processed by Stage 1 is comparatively expensive.  A budget sweep on bp
(`seed_seconds` only; all weights, portal widths and Stage 3 limits
unchanged) measures this directly:

| Stage 1 budget | Threads | Router wall (s) | Process (s) | Stage 3 (s) | nets to Stage 3 | GR WL (um) | HBT | Status |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| 45 s (validated) | 1 | 203.38 | 221.02 | 140.93 | 2,993 | 4,239,315.9 | 17,709 | SUCCESS |
| 25 s | 1 | 172.36 | 186.96 | 131.29 | 3,217 | 4,239,759.0 | 17,719 | SUCCESS |
| 15 s | 1 | 161.17 | 175.57 | 131.17 | 3,321 | 4,239,095.4 | 17,681 | SUCCESS |
| 10 s | 8 (batch 1) | 163.76 | 179.02 | 136.64 | 3,413 | 4,239,093.3 | 17,717 | SUCCESS |
| 10 s | 1 (clean) | 167.64 | 183.72 | 139.33 | 3,453 | 4,239,108.0 | 17,717 | SUCCESS |

Every run is SUCCESS with zero unrouted nets, zero wire/via overflow and
zero HBT violations.  GR WL and HBT are flat within 0.01% / 0.2% over the
whole sweep; the Stage 3 workload absorbs the nets the shorter budget leaves
unrouted at no measurable quality cost.  The 25 s and 15 s rows were measured
while two other bp runs were active; the two 10 s rows quantify that
contention (175.6 s under load, 167.6 s clean), so the 25/15 s walls are
conservative upper bounds.  The clean single-thread seed-10 run is **167.6 s
router wall / 183.7 s process**, 17.6% below the validated 45 s run.

Detailed validation status: both the 8-thread/batch-1 seed-10 guides and the
clean `--threads 1` seed-10 guides have passed TritonRoute on both dies (DRC
0, geometry passed, joint connectivity passed).  The clean single-thread
artifact (`result-3/paper4detail/seedtune_bp_s10c`) gives detailed WL
4,398,455 um, vias 1,873,580, HBT 17,717 versus 4,399,754 / 1,872,735 /
17,709 for the validated 45 s candidate (-0.030% WL, +0.045% vias, +8 HBT);
the batch-path guides are a separate set at 4,398,622 / 1,873,669 / 17,717.
The clean `--threads 1` run stops at a slightly different net inside the
10 s deadline (252-253 attempted nets versus 292 on the batch path, whose
commits are outside the search timer), so its bottom guide differs from the
batch-path run by that one net; both guide sets are validated.

Deadline-dependent net inclusion also means the seed-limited guides are not
bit-reproducible across runs: the published artifact must record the exact
guide hashes (the detail provenance does).  Quality statistics are stable
because the affected nets are cheap tail nets.

The same 10 s cap was measured on the two other designs whose validated
budgets exceed 10 s (jpegencode 30 s, ariane 22 s); the four smaller designs
(aes 2 s, tinyRocket 3.5 s, ethmac 3 s, mor1kx 9 s) are already below the cap
and keep their validated runs unchanged:

| Benchmark | Validated budget | Router wall (s) | WL (um) | HBT | 10 s cap: wall (s) | WL (um) | HBT | Status |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| jpegencode | 30 s | 58.65 | 2,372,724.8 | 17,446 | 40.98 | 2,372,783.6 | 17,444 | SUCCESS, 0 unrouted |
| ariane | 22 s | 68.75 | 2,912,603.4 | 15,842 | 58.46 | 2,912,632.8 | 15,842 | SUCCESS, 0 unrouted |

A uniform `min(validated budget, 10 s)` rule therefore lowers the seven-case
single-thread router-wall total from 377.1 s to 313.4 s (-17%), with the GR
WL and HBT unchanged to within 0.003% and 0.05% across the three designs.
The jpegencode / ariane 10 s rows were measured with concurrent
detailed-validation jobs active, so the walls are conservative upper bounds.

The assembled candidate `result-3/paper4/singlefast_cap10` has now passed
detailed validation on all seven cases: 7/7 PASSED with DRC 0, geometry
passed and joint connectivity passed, and `verify_final_provenance.py`
reports 0 errors.  Against the official H3D result files the mean ratios are
WL 0.9715, vias 0.9589, HBT 0.7899 and router time 2.536, with Q_norm
0.8807; excluding ariane, whose H3D detailed run is recorded as
`failed_or_requires_review`, the six-case means are WL 0.969, vias 0.959,
HBT 0.785, RT 2.561 and Q 0.877.

## 8-thread candidate (parallel Stage 1 + reduced budgets)

The multi-thread candidate combines a quartered Stage 1 budget with the
8-thread batch Stage 1 (`jdag_batch=32`, frozen read view per batch, serial
commit in net order) on the six smaller designs, and the 10 s budget on bp.
The bp manifest keeps `jdag_batch=1`, so its Stage 1 candidate evaluation is
serial even though the binary is invoked with `-threads 8`; the wall time is
therefore a serial time, not a parallel speedup.

| Benchmark | Router wall (s) | Process (s) | Stage 1 (s) | Batch | Detailed WL (um) | Vias | HBT | DRC | Joint |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| aes | 2.89 | 3.57 | 0.74 | 32 | 151,632 | 122,074 | 406 | 0 | passed |
| tinyRocket | 5.91 | 7.36 | 1.18 | 32 | 327,956 | 202,376 | 1,968 | 0 | passed |
| ethmac | 6.31 | 7.81 | 1.02 | 32 | 393,182 | 209,933 | 3,825 | 0 | passed |
| mor1kx | 21.67 | 25.89 | 3.25 | 32 | 1,331,331 | 521,618 | 4,707 | 0 | passed |
| jpegencode | 40.17 | 49.64 | 10.03 | 32 | 2,486,042 | 1,386,615 | 17,448 | 0 | passed |
| ariane | 56.41 | 66.40 | 7.55 | 32 | 3,080,480 | 1,330,871 | 15,836 | 0 | passed |
| bp | 163.76 | 179.02 | 10.00 | 1 | 4,398,622 | 1,873,669 | 17,717 | 0 | passed |
| **Total** | **297.1** | **339.7** | | | | | | | |

All seven cases PASSED TritonRoute (DRC 0, geometry passed, joint connectivity
passed) and `verify_final_provenance.py` passes with 0 errors: every
`top.guide` / `bottom.guide` / `components.jsonl` / `hbt_assignment.tsv` hash
matches the detailed-run provenance.  Against the official H3D result files
the mean ratios are WL 0.9713, vias 0.9584, HBT 0.7899 and router time 2.177,
with Q_norm 0.8806.  Excluding ariane, whose H3D detailed run is recorded as
`failed_or_requires_review` (bottom geometry failed, joint connectivity not
run), the six-case means are WL 0.969, vias 0.959, HBT 0.786, RT 2.157 and
Q 0.877.

The 8-thread candidate (297.1 s) and the 10 s cap single-thread candidate
(313.4 s) agree at the global-routing level to within 0.01% WL and 6 HBT
units; the remaining 16 s is the parallel Stage 1 on the six smaller
designs.  Both candidates have passed detailed validation on all seven
cases, and their detailed WL agrees within 0.13% (the largest difference is
aes: 151,632 versus 151,829).

## Remaining opportunities

### A. Throughput-matched budget rule

The current fast table is per-design search limits.  Expressing the Stage 1
budget as a work quota (nets attempted) instead of wall seconds would make the
parallel and serial configurations directly comparable, and would remove the
deadline-dependent net inclusion measured in the bp budget sweep above.  Until
then, a parallel budget must be chosen per design to match the serial work
volume.

### B. Quality-neutral scheduler cleanup

Maintain a `pressured` worklist from Stage 1 failures and commit overflow
deltas, instead of rescanning every net in Stages 2/3.  Stage 2 is already
disabled in the fast table.

### C. Optional knobs

* `sparse_stride` 4 -> 8 is not a win: on the fast schedule aes is unchanged
  (4.35 s), tinyRocket 9.49 vs 8.76 s, ethmac 9.08 vs 8.59 s, mor1kx 33.83 vs
  29.87 s, jpegencode 69.41 vs 71.83 s, ariane 93.31 vs 95.94 s, with WL/HBT
  unchanged.  On the single-thread bp local path stride 8 leaves 4 unrouted
  at 344.1 s versus 0 unrouted at 307.2 s with stride 4.  The maze cost is
  dominated by terminal/HBT handling rather than raw grid expansion.
* Portal width reduction: candidate-DAG cost scales with width; test only after
  A/B because it directly trades WL.
