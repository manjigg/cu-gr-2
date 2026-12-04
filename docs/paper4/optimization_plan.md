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
   budget. Pin-count-first order (`jdag_order=pin_hpwl`) lets cheap nets through
   and leaves giant nets to Stage 3.
4. Stage 3 on giant nets dominates ariane (70 s) and bp (250 s for ~5k nets).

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
| bp | 717.16 | pending (stage-3 bound) | - | - | - |

Detailed validation of the fast probes: aes and ethmac PASSED with DRC 0 and
joint connectivity; WL changed by +0.072% / +0.096%, HBT slightly lower.

## Next steps for a uniform 2x

### A. Parallel batch Stage 1 (highest impact)

For each batch of nets:

1. Take a resource snapshot; all workers read the same frozen prices.
2. In parallel, build the portal DAG, solve the local Die-Layer-HBT DP, trace
   and normalize a candidate route for each net (pure candidate generation).
3. Commit candidates serially in net order under the existing transaction;
   HBT-conflicting candidates are retried in the next batch/serial tail.
4. Fall back to the serial path if a batch exceeds its deadline.

DAG+DP is 46-72% of GR time; 8 workers should reduce it by roughly 4-6x,
giving an overall 1.5-2.5x speedup without changing the candidate DAG or the DP
objective. Batching controls stale-price error; commit remains deterministic
because order is fixed.

### B. Parallel Stage 3 for giant nets

ariane/bp spend 70-250 s in maze on a few thousand huge nets. Batch candidate
maze with serial strict-capacity commit/retry is the direct fix; expected 2-4x
on the tail and a uniform 2x overall.

### C. Quality-neutral scheduler cleanup

Maintain a `pressured` worklist from Stage 1 failures and commit overflow
deltas, instead of rescanning every net in Stages 2/3. This makes the Stage 2
saving permanent and removes repeated full-design scans.

### D. Optional knobs

* `sparse_stride` 4 -> 8: faster maze; ariane probe at 55 s still had 21
  unrouted, so it is not sufficient alone.
* Portal width reduction: candidate-DAG cost scales with width; test only after
  A/B because it directly trades WL.
