# Stage-3 maze runtime: where the time goes, and two exact cuts

Branch: `v4try` (continues `paperV4Teatry`; the validated fast mode is
untouched).  All numbers are measured on the single-thread quality
candidate `result-3/paper4/singlefast_cap10`; the only config change is
`jdag_maze_lazy_seed=true` where stated.

## 1. Profile of the bp maze (control)

A bp control run with low-overhead section timestamps per growth pass
(`maze_sections` in `routing_statistics.json`; four clock reads per pass,
no effect on any routing decision) gives:

| Section | Seconds | Share |
| --- | ---: | ---: |
| nearest-pin scan (R-tree nearest per unconnected pin, per pass) | 46.23 | 36% |
| A* search (including path validation) | 43.17 | 34% |
| re-seeding the whole connected tree into the heap, every pass | 35.87 | 28% |
| per-pass setup (bounds, layer table) | 0.19 | - |

Control totals: 142,345 passes, **341.2M** tree vertices pushed as
sources, 21.34M expansions, maze 128.3 s, Stage 3 141.1 s, router
169.3 s, WL 4,239,099.62 um, HBT 17,717, SUCCESS / 0 overflow / 0
unrouted.

The two exact cuts below remove the first and third rows without changing
a single routing decision.

## 2. Lazy source delivery (exact)

The A* seeds every connected tree vertex with `g=0` and
`f = remaining(v)` each pass.  Most of those sources are far from the
target box and are never popped, but they are still pushed into the heap.

Instead, sources are delivered in expanding L1 shells around the target
box.  Let `R` be the radius delivered so far.  Any undelivered tree
vertex has L1 distance `> R` to the box, so its `f` is strictly greater
than `R * distancePrice` (the heuristic adds a non-negative layer
bound).  The search therefore pops only while the heap minimum is at most
`R * distancePrice`, and widens `R` exactly when it is not.  This
preserves the pop sequence of the fully seeded search, including
tie-breaking: every popped node has `f <= R*price` and every undelivered
source has `f > R*price`.  The delivered shell is enumerated with an
R-tree box query (`intersects`) and filtered by the exact box L1 distance;
already-seeded vertices are skipped through their zero label.

bp, same binary, `jdag_maze_lazy_seed=1`:

| Metric | Control | Lazy | Change |
| --- | ---: | ---: | ---: |
| tree sources pushed | 341,188,526 | 5,100,325 | 67x fewer |
| seeding seconds | 35.87 | 1.42 | -34.5 s |
| maze seconds | 128.26 | 87.31 | -31.8% |
| Stage 3 seconds | 141.09 | 99.48 | -29.5% |
| router seconds | 169.30 | 127.40 | -24.7% |
| expansions | 21,338,725 | 21,339,108 | +0.002% |
| GR WL (um) | 4,239,099.62 | 4,239,105.92 | +0.00015% |
| HBT / vias | 17,717 / 1,215,920 | 17,717 / 1,215,920 | equal |

The 6.3 um WL difference is not a routing change: the 10 s Stage-1
search-limit lands on 278 versus 266 seeded nets because the seed pass is
faster, and Stage 3 starts from that slightly different coverage.

## 3. extendPath membership test (exact)

`RoutingGraph::extendPath` computed the path's new edges with
`std::set_difference(path, tree)`.  The second range is the net's whole
tree (hundreds of thousands of edges for a giant net), and the standard
algorithm walks both ranges, so every accepted pin paid O(tree).  Replacing
it with one `tree.count(edge)` per path edge keeps the identical sorted
`added` set in O(path log tree).  Validation time on bp dropped from
7.06 s (lazy, old binary) to 2.34 s.

## 4. Seven-case quality result (GR, all SUCCESS, 0 overflow, 0 unrouted)

| Benchmark | Old router (s) | New router (s) | Change | GR WL change | HBT |
| --- | ---: | ---: | ---: | ---: | ---: |
| aes | 3.93 | 4.09 | +3.9% | +0.0016% | equal |
| tinyRocket | 7.68 | 8.25 | +7.4% | 0 | equal |
| ethmac | 8.32 | 8.01 | -3.8% | 0 | equal |
| mor1kx | 26.42 | 24.83 | -6.0% | 0 | equal |
| jpegencode | 40.98 | 39.66 | -3.2% | +0.0005% | equal |
| ariane | 58.46 | 52.00 | -11.1% | 0 | equal |
| bp | 167.64 | 125.76 | -25.0% | -0.0000% | equal |
| **Total** | **313.44** | **262.59** | **-16.2%** | **+0.0001%** | equal |

Total GR WL 11,605,943.6 -> 11,605,956.2 um; HBT 61,908 in both.  The
small-case +4%/+7% rows are the lazy-shell fixed cost on nets with very
small trees; the three large cases where the giant nets live all improve.
The seven runs were launched in parallel on an otherwise idle 128-core
machine, so the per-case walls are comparable to each other but the small
differences are within run-to-run noise.

## 5. Pin-batch selection (trade-off, gated off by default)

The nearest-pin scan is O(all unconnected pins) per connection, i.e.
O(pins^2) per net.  A batch scans once and consumes the K smallest scores
(`jdag_maze_pin_batch`, min pin count `jdag_maze_pin_batch_min_pins`,
default 128).  A first version kept the scan-time scores; a second
version refreshes every queued pin's score with the vertices of each new
path and re-sorts, which is exact for the queued pins.  Neither version
is exact for the full greedy order: pins outside the queue that become
nearer while the batch runs are chosen at the next scan.

bp, all with lazy seeding and the extendPath fix:

| Mode | Router (s) | Select (s) | GR WL (um) | WL change | HBT |
| --- | ---: | ---: | ---: | ---: | ---: |
| greedy (K=1) | 125.76 | 45.21 | 4,239,105.9 | 0 | 17,717 |
| K=2, refreshed | 102.44 | 23.06 | 4,247,216.1 | +0.191% | 17,646 |
| K=4, scan-time scores | 94.67 | 12.56 | 4,260,687.6 | +0.508% | 17,653 |
| K=8, scan-time scores | 87.25 | 6.24 | 4,278,537.6 | +0.930% | 17,592 |
| K=8, refreshed | 84.63 | 6.15 | 4,271,823.9 | +0.772% | 17,490 |
| K=8, only >=512-pin nets | 92.05 | 10.81 | 4,274,079.3 | +0.825% | 17,613 |

The refresh recovers 0.16 points at K=8 but not the missed-pin window.
The exchange rate is roughly 0.1% WL per 10% router time; it is recorded
here as an optional aggressive point and is **not** enabled in the
quality candidate.  The default remains K=1, so the validated cap10
candidate and the fast multiportal mode are unchanged.

## 6. Detailed validation (completed, 7/7 PASSED)

The seven lazy-quality guides were validated with the same TritonRoute
flow (`result-3/paper4detail/lazy_quality`, OpenROAD
detailroute-3dchange, four cases in parallel, 8 threads per die):

| Benchmark | Detailed WL old (um) | Detailed WL new (um) | Change | Detailed vias new | HBT | DRC | joint |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| aes | 151,829 | 151,829 | 0 | 122,375 | 406 | 0 | passed |
| tinyRocket | 327,956 | 327,956 | 0 | 202,377 | 1,968 | 0 | passed |
| ethmac | 393,201 | 393,248 | +0.0120% | 210,237 | 3,824 | 0 | passed |
| mor1kx | 1,331,476 | 1,331,361 | -0.0086% | 521,458 | 4,707 | 0 | passed |
| jpegencode | 2,485,887 | 2,486,131 | +0.0098% | 1,387,136 | 17,444 | 0 | passed |
| ariane | 3,080,517 | 3,080,381 | -0.0044% | 1,331,088 | 15,842 | 0 | passed |
| bp | 4,398,455 | 4,398,637 | +0.0041% | 1,873,476 | 17,717 | 0 | passed |
| **Total** | **12,169,321** | **12,169,543** | **+0.0018%** | **5,648,147** | **61,908** | **0** | **7/7** |

All seven reports are `passed`, joint connectivity passed, geometry
passed, and `verify_final_provenance.py` reports `status: PASSED` with
zero errors (guide, component, assignment and manifest hashes all match).

Against the official H3D result files (`compare_h3d_files.py`):

| | WL ratio | vias ratio | HBT ratio | RT ratio | Q_norm |
| --- | ---: | ---: | ---: | ---: | ---: |
| quality mode, before runtime work | 0.9715 | 0.9539 | 0.7899 | 2.536 | 0.8807 |
| **quality mode, lazy seeds + membership check** | **0.971** | **0.959** | **0.790** | **2.365** | **0.8807** |
| fast multiportal mode | 0.9818 | 0.9539 | 0.7140 | 2.147 | 0.8479 |

The runtime ratio improves from 2.536 to 2.365 (router time -16.2%) while
the detailed wirelength and HBT ratios are unchanged.  Excluding the
H3D ariane detailed failure, the six-case means are WL 0.969, vias
0.959, HBT 0.785, RT 2.405, Q 0.877.

## 7. What this does not fix

After the exact cuts, bp's remaining maze time is roughly 45 s nearest-pin
scan + 36 s A* + 2 s validation.  The scan is the last large repeated
cost; making it O(n log n) requires either an approximate order (measured
above at 0.19-0.77% WL) or a genuinely incremental exact nearest-pin
structure.  The A* expansion count itself is unchanged and is the cost
model's optimum for the current heuristic.
