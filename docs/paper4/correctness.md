# Correctness evidence (paperV4)

## 1. Unified recurrence equivalence

`tests/paper4/dp_equivalence.cpp` solves the same finite additive local problem
with three independent implementations:

* `solveNaive`: enumerates every attachment-layer vector `(q1,...,qm)` and
  extends the vertical interval to every output layer.
* `solveInterval`: lower-endpoint expansion, interval minima, and suffix-minima
  projection.
* `solveBS`: forward/backward subset states with complementary-subset merge.

Executed with seed `20261204`:

```
{"status":"PASSED","interval_bs_cases":5000,"naive_cases":400,"failures":0,"seed":20261204}
```

The test also calls `evaluateChoice` on every finite output state, so numerical
cost and reconstructed attachment layers are checked independently.  It covers
random `K=1..14`, `m=0..6`, INF vertical edges, invalid output layers, zero
costs, legal/illegal bonding interfaces, and the deterministic K=12/K=14
6+6 and 7+7 boundary cases.

## 2. Adaptive single-Stream specialization

The 5000 random cases also compare `Adaptive` (which uses the `O(K)` closed form
for `m=1`) against the full Interval-DP.  Forced `interval` and `bs` modes are
not routed through the closed form, so ablation results still exercise the two
full recurrences.

A separate 5000-case `interval-vs-bs` comparison is part of the same run.  The
BS trace cost is checked against `evaluateChoice` for every output layer.

## 3. Resource-level fixtures

`tests/paper4/test_resources.py` builds small dual-die manifests from the
project fixtures and runs the real router.  The seven fixtures cover 16 named
resource scenarios; `report.json` records `scenario_count = 16` and all 16 are
`PASSED`:

| Case | What it verifies | Result |
| --- | --- | --- |
| `portal_choice` | one real pin per die, movable HBT landing | SUCCESS, 1 HBT |
| `interleaved_cut` | cut port `L` is a movable witness; real pins `R` are preserved | SUCCESS, 1 HBT |
| `interleaved_all` | four real terminals with coincident XY projections | SUCCESS, 2 HBTs |
| `single_die` | no mapping; each two-pin local net stays on one die | SUCCESS, 0 HBTs, no crossing edge |
| `two_nets_compete` | two cross-die nets, two sites in the same GCell, distinct physical IDs | SUCCESS, 2 distinct sites |
| `hbt_exhaustion` | one site for two nets; exclusive ownership and rollback | PARTIAL_ROUTE, 1 site, 1 unrouted, no double assignment |
| `high_fanout_fallback` | DAG forced to fail, Stage 3 disabled; per-die FLUTE/pattern + one portal candidate | SUCCESS, 1 HBT, fallback path recorded |

The 16 scenarios are `portal_success`, `portal_single_hbt`, `portal_hbt_edge`,
`cut_port_movable`, `coincident_xy_terminals`, `single_die_no_hbt`,
`single_die_no_crossing`, `competition_two_sites`, `competition_same_gcell`,
`competition_via`, `exhaustion_no_double`, `exhaustion_rollback`,
`high_fanout_method`, `terminal_coverage`, `no_duplicate_edges`, and
`hbt_endpoint_components`.

The test also checks:

* every emitted real terminal appears exactly once in `components.jsonl`,
* no duplicate physical edge is emitted for the same net,
* every HBT assignment names existing top and bottom components,
* single-die nets never use an HBT,
* cross-die nets always use at least one HBT,
* every emitted component appears in the correct guide file,
* `used_hbt` equals the number of unique assignment site IDs.

## 4. Real-benchmark structural validation

`scripts/paper4/validate_output.py` independently checks components,
assignments, guides, inventory counts, and overflow status.  The six completed
final candidates pass (the machine-readable outputs are in
`result-3/paper4/final_validation/`):

| Benchmark | Components | Global nets | Unique HBT sites | Result |
| --- | ---: | ---: | ---: | --- |
| aes | 13,566 | 13,158 | 408 | PASSED |
| tinyRocket | 28,055 | 26,084 | 1,971 | PASSED |
| ethmac | 27,735 | 23,900 | 3,835 | PASSED |
| mor1kx | 62,235 | 57,521 | 4,714 | PASSED |
| jpegencode | 223,397 | 205,921 | 17,476 | PASSED |
| ariane | 172,976 | 157,126 | 15,850 | PASSED |

`bp` is still in its long completeness run; it is not reported as passed here.

## 5. Detailed routing and joint connectivity

TritonRoute is run separately on the two derived DEFs, then an independent
OpenDB conductor audit rebuilds physical conductor components and joins them
only through the two endpoints of the same physical HBT site.  A case passes
only if both dies have zero DRC, the design is routed, both geometry audits
pass, and every global net is one connected conductor component.

The completed final detailed results are:

| Benchmark | Total WL (um) | Total vias | HBTs | Total DRC | Joint |
| --- | ---: | ---: | ---: | ---: | --- |
| aes | 151,806 | 125,207 | 408 | 0 | passed |
| tinyRocket | 328,884 | 207,489 | 1,971 | 0 | passed |
| ethmac | 395,738 | 217,541 | 3,835 | 0 | passed |
| mor1kx | 1,343,689 | 560,316 | 4,714 | 0 | passed |
| jpegencode | 2,499,790 | 1,427,779 | 17,476 | 0 | passed |
| ariane | 3,098,466 | 1,400,661 | 15,850 | 0 | passed |
| bp | 4,447,120 | 2,000,467 | 17,709 | 0 | passed |

Detailed routing uses TritonRoute `-or_seed 0` by default.  If a residual
DRC tail remains after the optimizer's iterations, the same final guides may be
retried with the next seed and the retry is recorded; the global routing version
and guides are not changed.

The small four use the final `roundD32` guides; jpegencode and ariane use
their `roundD16` guides; bp uses its `roundD16e` guides.  All seven published final global outputs independently pass
`validate_output.py` (`final_validation/*_published.json`), and all seven
detailed runs pass both-die DRC=0 plus the joint cross-die check.  Values are
reported as measured; missing or failed cases remain `MISSING`/`FAILED`, never
zero.

## 6. Legacy 2D regression

The original single-die flow was smoke-tested on
`benchmarks_old/ispd18_sample` with the same binary:

```
./route -lef .../ispd18_sample.input.lef -def .../ispd18_sample.input.def \
        -output /tmp/ispd18.guide -threads 1
```

Exit code 0 and a nonempty guide were produced; the log and guide SHA-256 are in
`result-3/paper4/correctness_tests/legacy_2d_regression.log` and
`legacy_2d_guide.sha256`.  The final binary was re-smoked in
`legacy_2d_regression_final.log` and reproduced the same guide SHA-256
`4e6238fc...1804`.  The F2F-JDAG path does not call the legacy single-die
topology optimizers.

## 7. Input integrity

`result-3/paper4/input_manifest.sha256` covers all 16 original LEF/DEF files.
`sha256sum -c` passes after every experiment.  The original benchmark files are
never written by the router or the detail scripts.
